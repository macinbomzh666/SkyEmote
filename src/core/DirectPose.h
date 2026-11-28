// SPDX-License-Identifier: MIT
#pragma once

namespace RE { class PlayerCharacter; }

namespace SkyEmote
{
    struct PoseClip;
    enum class PoseEditorState { Closed, Holding, EditingFace };

    PoseEditorState GetPoseEditorState();

    bool InstallDirectPoseHooks();
    bool DirectPoseAvailable();
    bool StartDirectPose(RE::PlayerCharacter& player, const PoseClip& clip);
    bool UpdateDirectPose(const PoseClip& clip, double elapsed, bool loop);
    void StopDirectPose();
    void DiscardDirectPose();
}
