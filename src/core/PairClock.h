// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>

namespace SkyEmote::PairClock
{
    using Micros = std::chrono::microseconds;
    using Packet = std::array<std::uint8_t, 48>;

    struct Reading
    {
        Micros utc;
        std::chrono::steady_clock::time_point steady;
    };

    struct Sample
    {
        Reading received;
        Micros offset;
        Micros delay;
    };

    Packet Request(Micros utc);
    std::optional<Sample> Decode(std::span<const std::uint8_t> reply, Reading sent, Reading received);

    using Replies = std::array<std::optional<Sample>, 3>;

    class Correction
    {
    public:
        void Observe(const Replies& replies);
        std::optional<Micros> Offset(Reading now) const;

    private:
        std::array<Replies, 2> previous{};
        std::optional<Sample> confirmed;
    };

    // Returns the currently usable correction, including between polls.
    std::optional<Micros> Poll();
    std::chrono::milliseconds UtcMilliseconds();
}
