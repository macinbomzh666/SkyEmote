// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <filesystem>

namespace SkyEmote
{
    inline constexpr int AutomaticPairRoundTripMs = -1;
    inline constexpr int MaxPairRoundTripMs = 400;

    inline constexpr int DefaultPairRoundTripMs = 70;

    enum class PingSource { Pending, PlayerHub, Gateway, Offline, Failed };

    struct PairPing
    {
        int milliseconds = DefaultPairRoundTripMs;
        PingSource source = PingSource::Pending;

        int Setting(int configured) const
        {
            if (configured == AutomaticPairRoundTripMs && source == PingSource::Failed)
                return DefaultPairRoundTripMs;
            return configured;
        }

        int CompensationMs() const { return std::min(milliseconds, MaxPairRoundTripMs); }
    };

    // Sample on the game thread. Rendering and playback only read the published value.
    void UpdatePlayerHubPing(const std::filesystem::path& ini, bool need_estimate);
    void ResetPlayerHubPing();
    void RetryPlayerHubPing();
    PairPing AutomaticPing();
}
