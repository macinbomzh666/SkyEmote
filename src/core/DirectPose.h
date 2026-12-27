// SPDX-License-Identifier: MIT
#pragma once

#include "PairSignal.h"
#include <RE/N/NiMatrix3.h>
#include <memory>
#include <optional>

namespace RE { class Actor; class NiAVObject; class PlayerCharacter; }

namespace SkyEmote
{
    struct PoseClip;
    enum class PoseEditorState { Closed, Holding, EditingFace };

    PoseEditorState GetPoseEditorState();

    bool InstallDirectPoseHooks();
    bool DirectPoseAvailable();
    bool StartDirectPose(RE::Actor& actor, const PoseClip& clip, double sample = 0.0, bool prime_pair = false);
    bool UpdateDirectPose(RE::Actor& actor, const PoseClip& clip, double elapsed, bool loop, std::optional<float> plane_z = {});
    bool UpdateLocalPairPoses(RE::Actor& first, const PoseClip& first_clip, RE::Actor& second,
        const PoseClip& second_clip, double elapsed, bool loop, const RE::NiPoint3& first_mark, const RE::NiPoint3& second_mark);
    bool StartPairedPartnerPose(RE::Actor& actor, std::shared_ptr<const PoseClip> clip, Pairing::Clock::time_point start,
        bool loop, bool track_phase);
    bool PairedPartnerHasProgress(const RE::Actor& actor, Pairing::Clock::time_point since, double minimum_phase = 0.0);
    bool UpdatePairedPartnerPose(RE::Actor& actor, double elapsed, std::optional<float> plane_z);
    void StopPairedPartnerPose();
    void StopDirectPose(const RE::NiAVObject* root, bool discard = false);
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
