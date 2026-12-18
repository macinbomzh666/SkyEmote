// SPDX-License-Identifier: MIT
#include "PairSignal.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

namespace SkyEmote::Pairing
{
    namespace
    {
        std::uint16_t Checksum(std::span<const std::uint8_t> bytes)
        {
            std::uint16_t result = 0xFFFF;
            for (const auto byte : bytes) {
                result ^= static_cast<std::uint16_t>(byte << 8U);
                for (unsigned bit = 0; bit < 8; ++bit) {
                    const auto feedback = (result & 0x8000U) ? 0x1021U : 0;
                    result = static_cast<std::uint16_t>((result << 1U) ^ feedback);
                }
            }
            return result;
        }

        constexpr unsigned rotation_levels = 26;
        using PairBytes = std::array<std::uint8_t, 13>;
        constexpr unsigned pair_signature = 0x80U;
        // Keep the original framing only for the deprecated 1.5.2 built-ins.
        constexpr unsigned pack_checksum_version = 0xC276U;
        constexpr unsigned pair_checksum_version = 0x916BU;
        std::uint8_t EncodeRotation(unsigned digit)
        {
            // Every payload rotation differs from the calibration pose.
            return static_cast<std::uint8_t>(digit + (digit >= NeutralRotation ? 1U : 0U));
        }

        std::optional<unsigned> DecodeRotation(unsigned code)
        {
            if (code > rotation_levels || code == NeutralRotation) return {};
            return code > NeutralRotation ? code - 1 : code;
        }

        std::optional<unsigned> ReadLevel(float weight, float first, float step, unsigned levels, float tolerance)
        {
            if (!std::isfinite(weight) || weight < first - tolerance ||
                weight > first + step * (levels - 1) + tolerance) return {};
            const auto level = std::round((weight - first) / step);
            if (std::abs(weight - (first + step * level)) > tolerance) return {};
            return static_cast<unsigned>(level);
        }

        // Skip the optional twist bones. Two copies fit across the main joints and fingers.
        constexpr std::size_t ControlBone(std::size_t index)
        {
            return index < 23 ? index : index + 8;
        }

        static_assert(ControlBone(PairBytes{}.size() * 4 - 1) < LoadBoneCount);

        std::optional<std::uint8_t> ReadControlByte(const LoadPose& pose, std::size_t slot)
        {
            const auto low = DecodeRotation(pose.rotations[ControlBone(slot * 2)]);
            const auto high = DecodeRotation(pose.rotations[ControlBone(slot * 2 + 1)]);
            if (!low || !high) return {};
            const auto word = *low + rotation_levels * *high;
            if (word >= 512 || std::popcount(word) % 2) return {};
            return static_cast<std::uint8_t>(word);
        }

        std::optional<PairMessage> ReadPairBytes(const PairBytes& bytes, std::uint8_t translation)
        {
            const bool packed = (bytes[0] & pair_signature) == 0;
            const auto crc = (static_cast<unsigned>(bytes[11]) << 8U) | bytes[12];
            if (translation != Unreadable && translation != (crc & 7U)) return {};
            const auto version = Checksum(std::span(bytes).first<11>()) ^ crc;
            if (version != (packed ? pack_checksum_version : pair_checksum_version)) return {};
            const bool alternate = (bytes[0] & 0x40U) != 0;
            std::uint32_t invite = 0;
            std::uint32_t accept = 0;
            for (unsigned i = 0; i < 4; ++i) {
                invite = (invite << 8U) | bytes[1 + i];
                accept = (accept << 8U) | bytes[5 + i];
            }
            // The pack header carries four ID bits. Each token contributes
            // twelve more, leaving two independent 20-bit exchange fields.
            unsigned id = bytes[0] & 15U;
            if (packed) {
                id |= PackBit | ((invite >> 20U) << 4U) | ((accept >> 20U) << 16U);
                invite &= 0xFFFFFU;
                accept &= 0xFFFFFU;
            }
            const auto clip = static_cast<Clip>(id);
            if (alternate && clip < Clip::Flamenco) return {};
            const auto kind = static_cast<PairKind>((bytes[0] >> 4U) & 3U);
            const auto tick = static_cast<std::uint16_t>((bytes[9] << 8U) | bytes[10]);
            // The tick field carries a reason only on a declined acceptance.
            if (!invite || (kind != PairKind::Accept && !accept)) return {};
            if (kind == PairKind::Invite && tick != 0) return {};
            if (kind == PairKind::Accept &&
                (accept ? tick != 0 : tick > static_cast<std::uint16_t>(PairDecline::MissingClip))) return {};
            return PairMessage{kind, clip, invite, accept, tick, alternate};
        }
    }

    std::uint32_t PairRecipientTag(std::string_view name, std::uint32_t invitation, Clip clip)
    {
        if (name.empty() || !invitation) return 0;
        auto hash = 2166136261U ^ invitation;
        for (auto c : name) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            hash = (hash ^ static_cast<unsigned char>(c)) * 16777619U;
        }
        hash &= TokenMask(clip);
        return hash ? hash : 1U;
    }

    static PairBytes WritePairBytes(const PairMessage& message)
    {
        PairBytes bytes{};
        const auto clip = static_cast<unsigned>(message.clip);
        const auto kind = static_cast<unsigned>(message.kind);
        const bool packed = IsPackClip(message.clip);
        if ((!packed && clip >= candidates.size()) || kind > 3U ||
            ((message.invitation | message.acceptance) & ~TokenMask(message.clip)) ||
            (message.alternate_role && message.clip < Clip::Flamenco)) return {};
        const auto selector = (clip & 15U) | (message.alternate_role ? 0x40U : 0U);
        bytes[0] = static_cast<std::uint8_t>((packed ? 0U : pair_signature) | (kind << 4U) | selector);
        auto invite = message.invitation;
        auto accept = message.acceptance;
        if (packed) {
            invite |= ((clip >> 4U) & 0xFFFU) << 20U;
            accept |= ((clip >> 16U) & 0xFFFU) << 20U;
        }
        for (unsigned i = 0; i < 4; ++i) {
            bytes[1 + i] = static_cast<std::uint8_t>(invite >> (24U - i * 8U));
            bytes[5 + i] = static_cast<std::uint8_t>(accept >> (24U - i * 8U));
        }
        bytes[9] = static_cast<std::uint8_t>(message.start_tick >> 8U);
        bytes[10] = static_cast<std::uint8_t>(message.start_tick);
        const auto version = packed ? pack_checksum_version : pair_checksum_version;
        const auto crc = Checksum(std::span(bytes).first<11>()) ^ version;
        bytes[11] = static_cast<std::uint8_t>(crc >> 8U);
        bytes[12] = static_cast<std::uint8_t>(crc);

        return bytes;
    }

    LoadPose EncodePairMessage(const PairMessage& message)
    {
        const auto bytes = WritePairBytes(message);
        const auto crc = bytes[12];
        LoadPose pose;
        pose.rotations.fill(NeutralRotation);
        pose.translation = static_cast<std::uint8_t>(crc & 7U);
        for (std::size_t i = 0; i < 2 * bytes.size(); ++i) {
            const unsigned byte = bytes[i % bytes.size()];
            const auto word = byte | (static_cast<unsigned>(std::popcount(byte) % 2) << 8U);
            pose.rotations[ControlBone(i * 2)] = EncodeRotation(word % rotation_levels);
            pose.rotations[ControlBone(i * 2 + 1)] = EncodeRotation(word / rotation_levels);
        }
        return pose;
    }

    std::optional<PairMessage> DecodePairMessage(const LoadPose& pose)
    {
        const auto whole = [&pose](std::size_t offset) -> std::optional<PairMessage> {
            PairBytes bytes{};
            for (std::size_t i = 0; i < bytes.size(); ++i) {
                const auto byte = ReadControlByte(pose, i + offset);
                if (!byte) return {};
                bytes[i] = *byte;
            }
            return ReadPairBytes(bytes, pose.translation);
        };
        const auto front = whole(0);
        const auto back = whole(PairBytes{}.size());
        if (front && back && front != back) return {};
        if (front || back) return front ? front : back;

        PairBytes bytes{};
        std::array<std::pair<std::size_t, std::uint8_t>, 4> conflicts{};
        unsigned conflict_count = 0;
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            const auto first = ReadControlByte(pose, i);
            const auto second = ReadControlByte(pose, i + bytes.size());
            if (!first && !second) return {};
            bytes[i] = first ? *first : *second;
            if (first && second && *first != *second) {
                if (conflict_count == conflicts.size()) return {};
                conflicts[conflict_count++] = {i, *second};
            }
        }
        std::optional<PairMessage> result;
        for (unsigned mask = 0; mask < (1U << conflict_count); ++mask) {
            auto candidate = bytes;
            for (unsigned i = 0; i < conflict_count; ++i) {
                if (mask & (1U << i)) candidate[conflicts[i].first] = conflicts[i].second;
            }
            if (auto matched = ReadPairBytes(candidate, pose.translation)) {
                if (result) return {};
                result = matched;
            }
        }
        return result;
    }

    std::uint16_t PairStartTick(std::chrono::milliseconds utc)
    {
        using namespace std::chrono_literals;
        return static_cast<std::uint16_t>(utc / 10ms);
    }

    std::chrono::milliseconds PairStartDelay(std::uint16_t start_tick, std::chrono::milliseconds utc)
    {
        using namespace std::chrono_literals;
        const auto ticks = static_cast<std::int16_t>(start_tick - PairStartTick(utc));
        return 10ms * ticks - utc % 10ms;
    }

    StartPlan PlanStart(std::uint16_t tick, std::chrono::milliseconds utc, std::chrono::milliseconds since_accept)
    {
        using namespace std::chrono_literals;
        const auto raw = PairStartDelay(tick, utc);
        // A proposal cannot predate our acceptance. Allow a small clock difference
        // and keep the common start even if a retransmission arrived late.
        if (raw >= 2 * PairBurstTime + 650ms && raw <= PairStartLead &&
            raw + since_accept >= PairStartLead - 250ms) return {raw, raw, false};

        // Both legs include calibration. Bound the estimate so a missed first
        // packet or a long weapon transition cannot consume the entire countdown.
        const auto transit = std::clamp(since_accept / 2, PairCalibrationTime, PairBurstTime);
        return {raw, PairStartLead - transit, true};
    }

    std::optional<LoadTranslation> CalibrateLoadTranslation(LoadTranslation baseline)
    {
        for (auto& axis : baseline) {
            const auto cell = std::round(axis / LoadTranslationStep);
            if (!(cell >= -32767.0F && cell <= 32766.0F)) return {};
            axis = cell * LoadTranslationStep;
        }
        return baseline;
    }

    LoadQuaternion CalibrateLoadRotation(LoadQuaternion rotation, std::size_t group)
    {
        // Snap the reference to the PlayerHub grid so the sender and receiver start
        // from the same basis. Its smallest-three quaternions use 9, 8, or 7 bits.
        unsigned largest = 0;
        float squared_length = 0.0F;
        for (unsigned i = 0; i < rotation.size(); ++i) {
            const auto value = rotation[i];
            squared_length += value * value;
            if (std::abs(value) > std::abs(rotation[largest])) largest = i;
        }
        if (!std::isfinite(squared_length) || squared_length < 1e-12F) return {0.0F, 0.0F, 0.0F, 1.0F};
        constexpr auto bound = std::numbers::sqrt2_v<float> * 0.5F;
        const auto max_cell = static_cast<float>((1U << (9 - group)) - 1);
        const auto norm = std::copysign(std::sqrt(squared_length), rotation[largest]);
        float stored_length = 0.0F;
        for (unsigned i = 0; i < rotation.size(); ++i) {
            if (i == largest) continue;
            const auto scaled = std::clamp((rotation[i] / norm / bound + 1.0F) * 0.5F, 0.0F, 1.0F);
            const auto cell = std::round(scaled * max_cell);
            rotation[i] = (cell / max_cell * 2.0F - 1.0F) * bound;
            stored_length += rotation[i] * rotation[i];
        }
        rotation[largest] = std::sqrt(std::max(0.0F, 1.0F - stored_length));
        return rotation;
    }

    LoadTranslation EncodeLoadTranslation(const LoadTranslation& baseline, std::uint8_t word)
    {
        if (word >= NeutralTranslation) return baseline;
        // The eight surrounding cells carry three bits. Reserve the center for calibration.
        const auto cell = word + (word >= 4 ? 1 : 0);
        return {baseline[0] + (cell % 3 - 1) * LoadTranslationStep,
            baseline[1] + (cell / 3 - 1) * LoadTranslationStep};
    }

    std::uint8_t DecodeLoadTranslation(const LoadTranslation& baseline, const LoadTranslation& sample)
    {
        const auto y = ReadLevel(sample[0] - baseline[0], -LoadTranslationStep, LoadTranslationStep, 3, LoadTranslationStep / 4);
        const auto z = ReadLevel(sample[1] - baseline[1], -LoadTranslationStep, LoadTranslationStep, 3, LoadTranslationStep / 4);
        if (!y || !z) return Unreadable;
        const auto cell = *y + 3 * *z;
        if (cell == 4) return Unreadable;
        return static_cast<std::uint8_t>(cell > 4 ? cell - 1 : cell);
    }
}
