// SPDX-License-Identifier: MIT
#include "PoseClip.h"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace
{
    void Check(bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    template <class T>
    void Write(std::ostream& stream, const T& value)
    {
        stream.write(reinterpret_cast<const char*>(&value), sizeof(T));
    }

    std::string Clip(float x = 20)
    {
        std::ostringstream stream;
        stream << "SEP1";
        Write(stream, std::uint32_t{2});
        Write(stream, std::uint32_t{2});
        Write(stream, 2.0F);
        Write(stream, std::uint8_t{3});
        Write(stream, std::uint32_t{2});
        stream << "COM";
        Write(stream, SkyEmote::PoseSample{{0, 0, 0}, {0, 0, 0, 1}});
        Write(stream, SkyEmote::PoseSample{{x, 0, 0}, {0, 0, 0, -1}});
        Write(stream, std::uint8_t{4});
        Write(stream, std::uint32_t{1});
        stream << "Hand";
        Write(stream, SkyEmote::PoseSample{{1, 2, 3}, {1, 0, 0, 0}});
        return stream.str();
    }
}

int main()
{
    try {
        std::istringstream valid(Clip());
        const auto pose = SkyEmote::ReadPoseClip(valid);
        Check(pose.has_value() && pose->tracks.size() == 2, "Valid clip rejected");
        std::array<SkyEmote::PoseSample, 2> samples;
        pose->Sample(1.0, false, samples);
        Check(samples[0].translation[0] == 10.0F && std::abs(samples[0].rotation[3]) == 1.0F,
            "Position or shortest-path rotation interpolation failed");
        Check(samples[1].translation[2] == 3.0F, "Static track changed");
        pose->Sample(3.0, true, samples);
        Check(samples[0].translation[0] == 10.0F, "Loop failed to wrap");
        pose->Sample(3.0, false, samples);
        Check(samples[0].translation[0] == 20.0F, "One-shot failed to clamp");
        // Moving back through zero wraps loops and holds one-shots at the first frame.
        pose->Sample(-4.5, true, samples);
        Check(samples[0].translation[0] == 15.0F, "Reverse loop failed to wrap");
        pose->Sample(-0.5, false, samples);
        Check(samples[0].translation[0] == 0.0F, "Reverse one-shot failed to clamp");
        for (const auto& bad : {Clip().substr(0, 20), Clip().substr(0, Clip().size() - 1),
            Clip() + 'x', Clip(std::numeric_limits<float>::quiet_NaN())}) {
            std::istringstream input(bad);
            Check(!SkyEmote::ReadPoseClip(input), "Corrupt clip accepted");
        }
        std::cout << "Pose clip checks passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
