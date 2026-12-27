// SPDX-License-Identifier: MIT
#include "SelectionCatalogue.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace
{
    using namespace SkyEmote;
    using namespace SkyEmoteSelectionAPI;

    unsigned requests = 0;
    bool eligible = true;

    void Check(bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    bool Play(const Emote& emote)
    {
        ++requests;
        Check(emote.id == "loop" && emote.event == "LoopEvent", "Queued the wrong emote");
        Check(emote.playback.mode == PlaybackMode::Loop && emote.playback.setup.size() == 1,
            "Queued request lost the original playback options");
        return eligible;
    }
}

int main()
{
    try {
        const auto* api = GetSelectionAPI(2);
        Check(api && api->size == sizeof(InterfaceV2) && !GetSelectionAPI(1) && !GetSelectionAPI(3),
            "Wrong ABI version negotiation");
        const Key loop{"pack", "loop"};
        Label label;
        Check(!api->ready() && api->list(nullptr, 0) == 0 && !api->describe(&loop, &label) && !api->queuePlay(&loop),
            "Catalogue accessible before startup");

        // A loop variant and a one-shot are listed. Hidden entries remain usable by saved key.
        Emote once{"once", "Wave", "OnceEvent"};
        Emote variant{"loop", std::string(254, 'x') + "\xF0\x9F\x92\xAB", "LoopEvent"};
        variant.variant_of = once.id;
        variant.playback.mode = PlaybackMode::Loop;
        variant.playback.setup.push_back({"EntryEvent", 0.5, "ready"});
        Emote hidden{"hidden", "Hidden", "HiddenEvent"};
        hidden.hidden = true;
        Emote stop{"stop", "Stop", {}};
        stop.action = EmoteAction::Stop;
        Emote missing{"clip", "Missing clip", {}};
        missing.playback.state_scope = "pack";
        missing.playback.clip = "missing";
        Emote too_long{std::string(256, 'a'), "Overlong ID", "OnceEvent"};
        Pack pack{"pack", std::string(251, 'p') + "\xF0\x9F\x92\xAB",
            {{"category", "Category", {{"section", "Section", {once, variant, hidden, stop, missing, too_long}}}}}};
        pack.aliases.emplace("old-loop", "loop");
        PackCatalogue source{{pack}, {}};
        PublishSelectionCatalogue(source, {}, false, Play);
        source.packs.clear();
        Check(api->ready() && api->list(nullptr, 0) == 2, "Wrong total after publishing catalogue");
        std::array<Entry, 3> entries{};
        std::ranges::copy("sentinel", entries[1].label.name);
        Check(api->list(entries.data(), 1) == 2 && std::strcmp(entries[1].label.name, "sentinel") == 0,
            "List failed to respect capacity");
        Check(api->list(entries.data(), 3) == 2 && !entries[2].key.emote[0], "List wrote an extra row");
        Check(std::strcmp(entries[0].key.emote, "once") == 0 &&
              std::strcmp(entries[1].key.emote, "loop") == 0, "Wrong catalogue keys");
        Check(std::string_view(entries[1].label.name) == std::string(254, 'x') &&
              std::string_view(entries[1].label.pack) == pack.name, "Display labels split a UTF-8 code point");
        const Key saved{"pack", "old-loop"};
        const Key saved_hidden{"pack", "hidden"};
        const Key saved_stop{"pack", "stop"};
        const Key saved_missing{"pack", "clip"};
        Check(api->describe(&saved, &label) && std::strcmp(label.name, entries[1].label.name) == 0,
            "Saved alias no longer resolves");
        Check(api->describe(&saved_hidden, &label) && std::strcmp(label.name, "Hidden") == 0,
            "Saved hidden emote no longer resolves");
        Check(!api->describe(&saved_stop, &label) && !api->describe(&saved_missing, &label) &&
              !api->describe(nullptr, &label) && !api->describe(&loop, nullptr), "Invalid describe request accepted");
        Key unterminated{"pack", {}};
        std::ranges::fill(unterminated.emote, 'x');
        Check(!api->queuePlay(nullptr) && !api->queuePlay(&unterminated) && !api->queuePlay(&saved_stop) &&
              !api->queuePlay(&saved_missing) && requests == 0, "Read or invalid request started playback");
        Check(api->queuePlay(&saved) && requests == 1, "Eligible request did not queue");
        eligible = false;
        Check(!api->queuePlay(&loop) && requests == 2, "Provider swallowed the playback refusal");

        // Refreshing the installed catalogue invalidates saved keys from a removed pack.
        PublishSelectionCatalogue(source, {}, true, Play);
        Check(api->ready() && api->list(nullptr, 0) == 0 && !api->describe(&loop, &label) &&
              !api->queuePlay(&loop) && requests == 2, "Removed pack remained available");
        std::cout << "Selection catalogue ABI checks passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
