// SPDX-License-Identifier: MIT
#pragma once

#include "Pack.h"

namespace RE
{
    class BSFaceGenAnimationData;
    class NiAVObject;
    class Actor;
}

namespace SkyEmote
{
    class FacePlayback
    {
    public:
        void Start(RE::Actor& player, const FacePose& pose, float intensity);
        void Update(RE::Actor& player, float intensity);
        void Release(RE::Actor* player);
        bool Active() const { return face_ != nullptr; }
        float AppliedIntensity() const { return applied_intensity_; }

    private:
        struct BlinkState
        {
            std::uint32_t stage;
            float timer;
        };

        RE::BSFaceGenAnimationData* GetLiveFace(RE::Actor* player) const;
        void Apply(RE::BSFaceGenAnimationData& data, float intensity);

        const RE::NiAVObject* root_{};
        const RE::BSFaceGenAnimationData* face_{};
        FacePose pose_{};
        float applied_intensity_ = 0.0F;
        std::optional<BlinkState> blink_;
    };
}
