// SPDX-License-Identifier: MIT
#include "PoseClip.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <istream>
#include <numeric>
#include <unordered_set>

namespace SkyEmote
{
    namespace
    {
        static_assert(std::endian::native == std::endian::little);
        static_assert(sizeof(float) == 4 && sizeof(PoseSample) == 7 * sizeof(float));

        template <class Value>
        bool Read(std::istream& input, Value& value)
        {
            return bool(input.read(reinterpret_cast<char*>(&value), sizeof(value)));
        }

        bool Normalize(std::array<float, 4>& rotation)
        {
            const auto squared = std::inner_product(rotation.begin(), rotation.end(), rotation.begin(), 0.0);
            if (!std::isfinite(squared) || squared < 1e-12) return false;
            const auto length = std::sqrt(squared);
            for (auto& value : rotation) value = static_cast<float>(value / length);
            return true;
        }

        PoseSample Interpolate(const PoseSample& a, const PoseSample& b, float t)
        {
            PoseSample pose;
            for (std::size_t i = 0; i < pose.translation.size(); ++i)
                pose.translation[i] = std::lerp(a.translation[i], b.translation[i], t);
            const auto dot = std::inner_product(a.rotation.begin(), a.rotation.end(), b.rotation.begin(), 0.0F);
            const auto sign = dot < 0.0F ? -1.0F : 1.0F;
            for (std::size_t i = 0; i < pose.rotation.size(); ++i)
                pose.rotation[i] = std::lerp(a.rotation[i], sign * b.rotation[i], t);
            Normalize(pose.rotation);
            return pose;
        }
    }

    void PoseClip::Sample(double elapsed, bool loop, std::span<PoseSample> output) const
    {
        const auto time = loop ? std::fmod(elapsed, seconds) : std::min<double>(elapsed, seconds);
        const auto frame = time / seconds * (frames - 1);
        const auto first = static_cast<unsigned>(frame);
        const auto next = std::min(first + 1, frames - 1);
        for (std::size_t i = 0; i < tracks.size(); ++i) {
            const auto& samples = tracks[i].samples;
            output[i] = samples.size() == 1 ? samples.front() :
                Interpolate(samples[first], samples[next], static_cast<float>(frame - first));
        }
    }

    std::expected<PoseClip, std::string> ReadPoseClip(std::istream& input)
    {
        input.seekg(0, std::ios::end);
        const auto end = input.tellg();
        input.seekg(0);
        std::array<char, 4> signature;
        std::uint32_t track_count, frame_count;
        float seconds;
        if (!Read(input, signature) || signature != std::array{'S', 'E', 'P', '1'} ||
            !Read(input, track_count) || !Read(input, frame_count) || !Read(input, seconds) ||
            !track_count || frame_count < 2 || !std::isfinite(seconds) || seconds <= 0) {
            return std::unexpected("Invalid SEP1 header");
        }
        constexpr auto minimum_track_bytes = 1 + 4 + 1 + sizeof(PoseSample);
        if (static_cast<std::uint64_t>(end - input.tellg()) / minimum_track_bytes < track_count)
            return std::unexpected("Truncated clip track table");

        PoseClip clip{frame_count, seconds, {}};
        clip.tracks.reserve(track_count);
        std::unordered_set<std::string> names;
        for (std::uint32_t track = 0; track < track_count; ++track) {
            std::uint8_t name_length;
            std::uint32_t count;
            if (!Read(input, name_length) || !Read(input, count) || !name_length ||
                (count != 1 && count != frame_count)) return std::unexpected("Invalid clip track header");

            std::string bone(name_length, '\0');
            if (!input.read(bone.data(), name_length) ||
                std::ranges::any_of(bone, [](unsigned char c) { return c < 0x20 || c == 0x7F; }) ||
                !names.insert(bone).second) return std::unexpected("Invalid or duplicate clip bone name");

            const auto bytes = static_cast<std::uint64_t>(count) * sizeof(PoseSample);
            if (static_cast<std::uint64_t>(end - input.tellg()) < bytes)
                return std::unexpected("Truncated clip samples for " + bone);
            PoseTrack data{std::move(bone), std::vector<PoseSample>(count)};
            if (!input.read(reinterpret_cast<char*>(data.samples.data()), static_cast<std::streamsize>(bytes)))
                return std::unexpected("Cannot read clip samples for " + data.bone);
            for (auto& sample : data.samples) {
                if (!std::ranges::all_of(sample.translation, [](float x) { return std::isfinite(x); }) ||
                    !Normalize(sample.rotation)) return std::unexpected("Invalid clip sample for " + data.bone);
            }
            clip.tracks.push_back(std::move(data));
        }
        if (input.tellg() != end) return std::unexpected("Unexpected data after clip tracks");
        return clip;
    }
}
