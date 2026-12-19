// SPDX-License-Identifier: MIT
#pragma once
#include "InputPolicy.h"
#include <filesystem>
#include <memory>
#include <vector>

namespace SkyEmote
{
    void LoadMenuFavorites(const std::filesystem::path& file, const std::filesystem::path& legacy = {},
        const std::filesystem::path& original = {});
    void DrawMenu();
    // Called on the render thread for raw keyboard presses captured by the open menu.
    bool HandleFavoriteHotkey(unsigned scan_code);
    // Uses an immutable snapshot of bindings, without accessing ImGui or mutable favorites.
    bool PlayQuickFavoriteHotkey(unsigned scan_code);

    struct EmoteLocation;
    struct GestureWheelView
    {
        GestureWheel cursor;
        std::shared_ptr<const std::vector<EmoteLocation>> slots;
    };

    GestureWheelView BeginGestureWheel();
    void PlayWheelFavorite(const GestureWheelView& view);
}
