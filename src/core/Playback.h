// SPDX-License-Identifier: MIT
#pragma once

#include "Pack.h"
#include "PairedClips.h"
#include "ActorTarget.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace RE { class Actor; class PlayerCharacter; }

namespace SkyEmote
{
    // Input dispatch and SKSE tasks can run on different game jobs. Hold this
    // lock across playback and pairing operations, including teardown on load.
    // Calls between those operations reuse the caller's lock.
    // Animation workers use DirectPose's separate lock and never take this one.
    extern std::mutex playback_state_mutex;

    struct PoseClip;
    struct CommandResult
    {
        std::string message;
        bool error = false;
    };

    enum class AnimationRateSupport { Available, Paired, ForwardOnly, NoMatchingClip };

    struct PlaybackStatus
    {
        std::string state;
        bool transitioning = false;
        // Pack owning the held state. Empty when inactive, so another pack cannot select its exits.
        std::string state_scope;
        AnimationRateSupport rate_support = AnimationRateSupport::Available;
    };

    inline constexpr int NormalAnimationRate = 10;
    inline constexpr int MinAnimationRate = 1;
    inline constexpr int MaxAnimationRate = 100;

    struct ActorPlaybackView
    {
        ActorTarget target = PlayerTarget;
        std::string name;
        bool playing = false;
        int animation_rate = NormalAnimationRate;
        PlaybackStatus status;
        CommandResult result;
    };

    struct PlaybackView
    {
        std::uint64_t session{};
        ActorPlaybackView player;
        std::vector<ActorPlaybackView> npcs;
    };

    void QueuePlay(std::string event, std::string name = {}, PlaybackOptions options = {},
        ActorTarget target = PlayerTarget);
    bool QueueExternalSoloEmote(const Emote& emote);
    bool PairedStanceReady(RE::PlayerCharacter& player, bool draw);
    bool StartPairedPlayback(std::string name, PlaybackOptions options, PoseClip clip,
        std::chrono::steady_clock::time_point start, double uplink_seconds,
        RE::Actor& partner, std::shared_ptr<const PoseClip> partner_clip,
        Pairing::Part part, bool draw, std::optional<float> plane_z);
    void QueueStop(ActorTarget target = PlayerTarget);
    void QueueStopAll(ActorTarget selected = PlayerTarget);
    void QueueUnstuck();
    void SetAnimationRate(ActorTarget target, int tenths);
    inline constexpr unsigned DefaultFacePlaybackIntensity = 85;
    inline constexpr unsigned MaxFacePlaybackIntensity = 150;
    unsigned FacePlaybackIntensity();
    void SetFacePlaybackIntensity(unsigned percent);
    void QueueFacePreview(FacePose pose);
    bool FacePreviewActive();
    bool PlaybackOwnsPose();
    bool PlayerMovementRequested();
    // The caller holds playback_state_mutex. Input stops playback before
    // Skyrim processes the movement, jump or attack.
    void InterruptPlayback();
    void QueuePlaybackUpdate();
    // Called from SKSE's game-thread pre-load message while the old model is live.
    void ReleasePlaybackBeforeLoad();
    // Called under playback_state_mutex before Skyrim writes an ESS.
    void ReleaseNpcPackagesBeforeSave();
    void SetPlaybackReady(bool ready);
    std::shared_ptr<const PlaybackView> GetPlaybackView();
}
