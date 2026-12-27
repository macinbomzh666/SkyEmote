// SPDX-License-Identifier: MIT
#pragma once

#include "ActorTarget.h"
#include <algorithm>
#include <string_view>

namespace RE { class Actor; }

namespace SkyEmote
{
    inline bool MatchesGraphClip(std::string_view event, std::string_view generator, std::string_view animation)
    {
        if (event.empty()) return false;
        if (generator == event) return true;
        if (const auto slash = animation.find_last_of("/\\"); slash != std::string_view::npos) {
            animation.remove_prefix(slash + 1);
        }
        if (animation.size() != event.size() + 4) return false;
        const auto fold = [](char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
        const auto equal = [&](char a, char b) { return fold(a) == fold(b); };
        return std::equal(event.begin(), event.end(), animation.begin(), equal) &&
            std::equal(animation.end() - 4, animation.end(), ".hkx", equal);
    }

    struct GraphRate
    {
        float multiplier = 1.0F;
        bool matched = false;
        bool can_reverse = false;
        bool reversed = false;
        bool finished = false;
    };

    // Called with playback_state_mutex held.
    GraphRate UpdateGraphRate(ActorTarget target, RE::Actor& actor, std::string_view event,
        float rate, bool allow_reverse, bool start_reversed);
    void ResetGraphRate(ActorTarget target);
}
