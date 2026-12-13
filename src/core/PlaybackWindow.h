// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <utility>

namespace SkyEmote
{
    // One optional PlayerHub hold spans setup, entry and the running animation.
    // A missing host or a refused hold must never prevent local playback.
    template <class Hub>
    class PlaybackWindow
    {
    public:
        void Open(Hub* hub)
        {
            if (!hub || hold) return;
            hold = hub->OpenPoseWindow("SkyEmote");
            if (hold) owner = hub;
        }

        void Close()
        {
            if (auto* hub = std::exchange(owner, nullptr)) {
                hub->ClosePoseWindow(std::exchange(hold, 0));
            }
        }

    private:
        Hub* owner{};
        std::uint32_t hold{};
    };
}
