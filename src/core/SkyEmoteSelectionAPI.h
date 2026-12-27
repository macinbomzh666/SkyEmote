// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

namespace SkyEmoteSelectionAPI
{
    inline constexpr std::uint32_t version = 2;
    inline constexpr char exportName[] = "SkyEmote_GetSelectionAPI";

    // Store the stable IDs as null-terminated UTF-8 strings.
    struct Key
    {
        char pack[256]{};
        char emote[256]{};
    };

    struct Label
    {
        char name[256]{};
        char pack[256]{};
    };

    struct Entry
    {
        Key key;
        Label label;
    };

    struct InterfaceV2
    {
        std::uint32_t size;
        bool (*ready)() noexcept;
        // Returns total visible entries. Pass nullptr and zero for a count.
        std::uint32_t (*list)(Entry* out, std::uint32_t capacity) noexcept;
        bool (*describe)(const Key* key, Label* out) noexcept;
        // Call on the game thread. Success means the player request was queued.
        bool (*queuePlay)(const Key* key) noexcept;
    };

    using GetInterface = const InterfaceV2* (*)(std::uint32_t requestedVersion) noexcept;
}
