// SPDX-License-Identifier: MIT
#pragma once

#include <filesystem>
#include <string>

namespace SkyEmote
{
    std::string LauncherKey();
    struct FaceOverrideSettings;

    struct InputSettings
    {
        unsigned menu_key;
        float mouse_sensitivity;
        bool capturing_key;
        std::string save_error;
        float sensitivity_min;
        float sensitivity_max;
        bool sensitivity_limits_available;
        unsigned stop_key;
        bool capturing_stop_key;
        bool binding_conflict;
        unsigned quick_emote_key;
        bool capturing_quick_emote_key;
        double quick_emote_timeout;
        unsigned gesture_wheel_key;
        bool capturing_gesture_wheel_key;
    };

    InputSettings GetInputSettings();
    inline constexpr unsigned MinMenuScalePercent = 75;
    inline constexpr unsigned DefaultMenuScalePercent = 100;
    inline constexpr unsigned MaxMenuScalePercent = 200;
    unsigned MenuScalePercent();
    void SetMenuScalePercent(unsigned percent);
    std::string MenuKeyLabel(unsigned scan_code);
    void SetMenuMouseSensitivity(float value);
    void SetMenuFacePlaybackIntensity(unsigned percent);
    void SetMenuFaceOverrideSettings(FaceOverrideSettings settings);
    void SetMenuPairInvitePopups(bool enabled);
    void SetMenuPairRoundTripMs(int milliseconds);
    void CaptureMenuKey(bool active);
    void CaptureStopKey(bool active);
    void ClearStopKey();
    void CaptureQuickEmoteKey(bool active);
    void ClearQuickEmoteKey();
    void CaptureGestureWheelKey(bool active);
    void ClearGestureWheelKey();
    void CaptureFavoriteKey(bool active);
    bool IsCapturingFavoriteKey();
    bool IsMenuOpen();
    bool IsGestureWheelOpen();
    struct GestureWheelView;
    GestureWheelView ReadGestureWheel();
    bool PairInviteShortcutsAvailable();
    void CloseMenu();
    void ResetInputSettings();
    void SaveInputSettings();

    void RegisterWithRisa(const std::filesystem::path& ini);
    struct SettingsFile;
    bool InstallInput(const SettingsFile& settings, const std::filesystem::path& plugins);
    void SetInputReady(bool ready);
    void QueueInputUpdate(bool renderer_ready);
    void FeedMenuInput();
    void SetMenuTextInput(bool active);
}
