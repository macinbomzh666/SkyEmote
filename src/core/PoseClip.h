// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <iosfwd>
#include <span>
#include <string>
#include <vector>

namespace SkyEmote
{
    struct PoseSample
    {
        std::array<float, 3> translation;
        std::array<float, 4> rotation;  // XYZW
    };

    struct PoseTrack
    {
        std::string bone;
        std::vector<PoseSample> samples;
    };

    struct PoseClip
    {
        unsigned frames;
        float seconds;
        std::vector<PoseTrack> tracks;

        void Sample(double elapsed, bool loop, std::span<PoseSample> output) const;
    };

    std::expected<PoseClip, std::string> ReadPoseClip(std::istream& input);
}
