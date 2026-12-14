// SPDX-License-Identifier: MIT
#pragma once

#include "Pack.h"
#include "PairedClips.h"

#include <chrono>
#include <memory>
#include <string>

namespace RE { class Actor; class PlayerCharacter; }

namespace SkyEmote
{
    struct PoseClip;
    struct CommandResult
    {
        std::string message;
        bool error = false;
    };

    struct PlaybackStatus
    {
        std::string state;
        bool transitioning = false;
        // Pack owning the held state. Empty when inactive, so another pack cannot select its exits.
        std::string state_scope;
    };

    void QueuePlay(std::string event, std::string name = {}, PlaybackOptions options = {});
    bool PairedStanceReady(RE::PlayerCharacter& player, bool draw);
    bool StartPairedPlayback(std::string name, PlaybackOptions options, PoseClip clip,
        std::chrono::steady_clock::time_point start, double uplink_seconds,
        RE::Actor& partner, std::shared_ptr<const PoseClip> partner_clip,
        Pairing::Part part, bool draw);
    void QueueStop();
    inline constexpr unsigned DefaultFacePlaybackIntensity = 85;
    inline constexpr unsigned MaxFacePlaybackIntensity = 150;
    unsigned FacePlaybackIntensity();
    void SetFacePlaybackIntensity(unsigned percent);
    void QueueFacePreview(FacePose pose);
    bool FacePreviewActive();
    bool PlaybackOwnsPose();
    bool PlayerMovementRequested();
    // Input calls this on the main thread before Skyrim processes movement/jump/attack.
    void InterruptPlayback();
    void QueuePlaybackUpdate();
    // Called from SKSE's game-thread pre-load message while the old model is live.
    void ReleasePlaybackBeforeLoad();
    void SetPlaybackReady(bool ready);
    std::shared_ptr<const CommandResult> GetCommandResult();
    std::shared_ptr<const PlaybackStatus> GetPlaybackStatus();
}
