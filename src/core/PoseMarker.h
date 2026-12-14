// SPDX-License-Identifier: MIT
#pragma once

#include <chrono>
#include <cmath>
#include <optional>

namespace PlayerMods
{
    // PlayerHub rounds NPC COM X to sixteenths. Keep each plugin's reference
    // and data pulses together so interpolation never crosses another channel.
    enum class PoseChannel { SkyEmote = 1, KombatMode = 6, Synchrony = 11 };

    template <PoseChannel Channel>
    struct PoseMarker
    {
        using Time = std::chrono::steady_clock::time_point;
        enum class Phase { Idle, Reference, Data };
        static constexpr int firstCell = static_cast<int>(Channel);
        static constexpr auto calibrationTime = std::chrono::milliseconds{650};
        static constexpr auto pulseTime = std::chrono::milliseconds{50};

        static bool CanMark(float x) { return std::isfinite(x) && std::abs(x) < 2047.0F; }

        static float Encode(float initial, bool reference, bool pulse)
        {
            // Use the same block for the whole burst, even if the idle animation moves.
            const auto block = std::round(initial - (firstCell + 2) / 16.0F);
            return block + (firstCell + (reference ? 0 : 3) + int(pulse)) / 16.0F;
        }

        static Phase Read(float x)
        {
            if (!std::isfinite(x) || std::abs(x) >= 2048.0F) return Phase::Idle;
            const float cell = (x - std::floor(x)) * 16.0F - firstCell;
            if (cell >= -0.05F && cell <= 1.05F) return Phase::Reference;
            if (cell >= 2.95F && cell <= 4.05F) return Phase::Data;
            return Phase::Idle;
        }

        // A marker only identifies a phase. The caller must still validate the
        // payload checksum and its own invitation or session before acting on it.
        class Receiver
        {
        public:
            Phase Observe(Phase phase, Time now)
            {
                using namespace std::chrono_literals;
                if (phase == Phase::Reference) {
                    if (!since || now - previous > 200ms) {
                        since = now;
                        validUntil = {};
                    }
                    previous = now;
                    // Wait out PlayerHub's 200 ms blend before sampling joint rotations.
                    if (validUntil == Time{} && now - *since >= 210ms) return Phase::Reference;
                    return Phase::Idle;
                }
                since.reset();
                return phase == Phase::Data && now < validUntil ? Phase::Data : Phase::Idle;
            }

            void Captured(Time until) { validUntil = until; }

            bool Calibrating(Time now) const
            {
                // A normal idle pose can also occupy a reference cell. Never let
                // it suppress retries after the sender's reference window.
                return since && now - *since <= calibrationTime;
            }

        private:
            std::optional<Time> since;
            Time previous{};
            Time validUntil{};
        };
    };
}
