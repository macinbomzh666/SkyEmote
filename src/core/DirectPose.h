// SPDX-License-Identifier: MIT
#pragma once

#include "PairSignal.h"
#include <RE/N/NiMatrix3.h>
#include <memory>
#include <optional>

namespace RE { class Actor; class PlayerCharacter; }

namespace SkyEmote
{
    struct PoseClip;
    enum class PoseEditorState { Closed, Holding, EditingFace };

    PoseEditorState GetPoseEditorState();

    bool InstallDirectPoseHooks();
    bool DirectPoseAvailable();
    bool StartDirectPose(RE::PlayerCharacter& player, const PoseClip& clip);
    bool UpdateDirectPose(const PoseClip& clip, double elapsed, bool loop, std::optional<float> plane_z = {});
    bool StartPairedPartnerPose(RE::Actor& actor, std::shared_ptr<const PoseClip> clip, Pairing::Clock::time_point start,
        bool loop, bool track_phase);
    bool PairedPartnerHasProgress(const RE::Actor& actor, Pairing::Clock::time_point since, double minimum_phase = 0.0);
    bool UpdatePairedPartnerPose(RE::Actor& actor, double elapsed, std::optional<float> plane_z);
    void StopPairedPartnerPose();
    void StopDirectPose();
    void DiscardDirectPose();

    bool StartPairSignal(RE::PlayerCharacter& player);
    bool SetSignalPayload(const Pairing::LoadPose& pose, bool mark, bool calibrating);
    PoseMarker::Phase ReadPairMarker(RE::Actor& actor);
    void StopPairSignal(RE::PlayerCharacter* player);

    struct SignalPose
    {
        const void* graph{};
        const void* skeleton{};
        std::optional<Pairing::LoadTranslation> translation;
        std::array<std::optional<RE::NiMatrix3>, Pairing::LoadBoneCount> rotations{};
    };

    bool ReadSignalPose(RE::Actor& actor, SignalPose& pose);
    Pairing::LoadPose DecodeSignalPose(const SignalPose& base, const SignalPose& sample);
}
