// SPDX-License-Identifier: MIT
#pragma once

#include "PairedClips.h"
#include "PoseMarker.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <limits>
#include <string_view>

namespace SkyEmote
{
    using PoseMarker = PlayerMods::PoseMarker<PlayerMods::PoseChannel::SkyEmote>;
}

namespace SkyEmote::Pairing
{
    using Clock = std::chrono::steady_clock;

    inline bool MayShowPartnerPose(bool showing, bool matched,
        std::optional<Clock::time_point> last_progress, Clock::time_point now)
    {
        return last_progress && now - *last_progress <= std::chrono::milliseconds{800} && (matched || showing);
    }

    // Prime the skeleton stream before either role reaches the first frame.
    inline constexpr auto Preroll = std::chrono::milliseconds{650};

    struct PairTime
    {
        double elapsed;
        double sample;
    };

    // PlayerHub samples the current pose at send time. Advance it to the
    // expected arrival time, assuming roughly symmetric network travel.
    inline double PoseLeadSeconds(int round_trip_ms)
    {
        return 0.0005 * round_trip_ms;
    }

    inline PairTime PlaybackTime(double elapsed, double uplink)
    {
        // Pose sampling can lead the clock. One-shots finish at the agreed time.
        return {std::max(0.0, elapsed), std::max(0.0, elapsed + uplink)};
    }

    inline double AdjustLead(double previous, double target, double delta)
    {
        // Limit drift corrections to 20 ms per second so ping spikes cannot rewind the motion.
        const auto limit = .02 * std::max(0.0, delta);
        return previous + std::clamp(target - previous, -limit, limit);
    }

    inline constexpr std::size_t LoadBoneCount = 61;
    inline constexpr std::uint8_t NeutralRotation = 13;
    inline constexpr unsigned LoadTranslationBits = 3;
    inline constexpr std::uint8_t NeutralTranslation = 1U << LoadTranslationBits;
    inline constexpr std::uint8_t Unreadable = std::numeric_limits<std::uint8_t>::max();
    inline constexpr float LoadTranslationStep = 1.0F / 16.0F;
    inline constexpr std::array LoadRotationDegrees{1.0F, 1.5F, 2.5F};
    // Main joints, twist bones, and finger joints in PlayerHub's layout order.
    constexpr std::size_t LoadRotationGroup(std::size_t bone)
    {
        if (bone < 23) return 0;
        return bone < 31 ? 1 : 2;
    }

    using LoadRotations = std::array<std::uint8_t, LoadBoneCount>;
    using LoadTranslation = std::array<float, 2>;
    using LoadQuaternion = std::array<float, 4>; // XYZW

    struct LoadPose
    {
        LoadRotations rotations;
        std::uint8_t translation = Unreadable;
    };

    LoadQuaternion CalibrateLoadRotation(LoadQuaternion rotation, std::size_t group);
    std::optional<LoadTranslation> CalibrateLoadTranslation(LoadTranslation baseline);
    LoadTranslation EncodeLoadTranslation(const LoadTranslation& baseline, std::uint8_t word);
    std::uint8_t DecodeLoadTranslation(const LoadTranslation& baseline, const LoadTranslation& sample);

    enum class PairKind { Invite, Accept, Start, Receipt };
    enum class PairDecline : std::uint16_t { Declined, Unavailable, InviterMoved, MissingClip };
    struct PairMessage
    {
        PairKind kind;
        Clip clip;
        std::uint32_t invitation;
        std::uint32_t acceptance;
        std::uint16_t start_tick;
        bool alternate_role{};

        Part LocalPart(bool is_inviter) const
        {
            return PlaybackPart(clip, PlaysAlternatePart(alternate_role, is_inviter));
        }

        bool operator==(const PairMessage&) const = default;
    };

    inline constexpr auto PairCalibrationTime = PoseMarker::calibrationTime;
    inline constexpr auto PairPayloadTime = std::chrono::milliseconds{420};
    inline constexpr auto PairBurstTime = PairCalibrationTime + PairPayloadTime;
    constexpr std::uint32_t TokenMask(Clip clip)
    {
        return IsPackClip(clip) ? 0xFFFFFU : 0xFFFFFFFFU;
    }

    std::uint32_t PairRecipientTag(std::string_view name, std::uint32_t invitation, Clip clip = Clip::Hug);
    LoadPose EncodePairMessage(const PairMessage& message);
    std::optional<PairMessage> DecodePairMessage(const LoadPose& pose);
    constexpr std::uint16_t PairCommitTick(std::uint16_t start_tick)
    {
        return static_cast<std::uint16_t>(start_tick ^ 0x8000U);
    }

    // A repeated packet from an earlier stage must not suppress a retry.
    constexpr bool ExpectedReply(const PairMessage& sent, const PairMessage& reply)
    {
        if (reply.clip != sent.clip || reply.invitation != sent.invitation ||
            reply.alternate_role != sent.alternate_role) return false;
        if (sent.kind == PairKind::Invite) return reply.kind == PairKind::Accept;
        if (reply.acceptance != sent.acceptance) return false;
        if (sent.kind == PairKind::Accept) return reply.kind == PairKind::Start;
        if (sent.kind == PairKind::Start)
            return reply.kind == PairKind::Receipt && reply.start_tick == sent.start_tick;
        return reply.kind == PairKind::Start && reply.start_tick == PairCommitTick(sent.start_tick);
    }

    inline constexpr auto PairStartLead = std::chrono::milliseconds{6500};
    struct StartPlan
    {
        std::chrono::milliseconds raw;
        std::chrono::milliseconds delay;
        bool estimated;
    };
    StartPlan PlanStart(std::uint16_t tick, std::chrono::milliseconds utc, std::chrono::milliseconds since_accept);
    std::uint16_t PairStartTick(std::chrono::milliseconds utc);
    std::chrono::milliseconds PairStartDelay(std::uint16_t start_tick, std::chrono::milliseconds utc);
}
