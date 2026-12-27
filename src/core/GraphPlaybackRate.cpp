// SPDX-License-Identifier: MIT
#include "GraphPlaybackRate.h"

#include <RE/B/BSAnimationGraphManager.h>
#include <RE/B/BSFadeNode.h>
#include <RE/B/BShkbAnimationGraph.h>
#include <RE/H/hkbBehaviorGraph.h>
#include <RE/H/hkbClipGenerator.h>
#include <RE/A/Actor.h>
#include <RE/RTTI.h>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace SkyEmote
{
    namespace
    {
        using Clip = RE::hkbClipGenerator;

        struct RateOverride
        {
            RE::BSAnimationGraphManagerPtr manager;
            RE::hkRefPtr<Clip> clip;
            RE::hkRefPtr<RE::hkaDefaultAnimationControl> control;
            float clip_speed{};
            float control_speed{};
            float written{};
            bool applied = false;
            bool reversed = false;

            void Restore() const
            {
                // Respect a rate written by another animation mod or a graph binding.
                if (!applied) return;
                if (clip->playbackSpeed == written) clip->playbackSpeed = clip_speed;
                if (control->playbackSpeed == written) control->playbackSpeed = control_speed;
            }
        };

        std::unordered_map<ActorTarget, RateOverride> overrides;

        std::string_view Name(const RE::hkStringPtr& value)
        {
            // Preserve all pointer bits while removing Havok's managed-string flag.
            std::uintptr_t bits{};
            static_assert(sizeof(bits) == sizeof(value));
            std::memcpy(&bits, &value, sizeof(bits));
            const auto* name = reinterpret_cast<const char*>(bits & ~std::uintptr_t{1});
            return name ? std::string_view(name) : std::string_view{};
        }

        Clip* FindClip(RE::BSAnimationGraphManager& manager, RE::Actor& actor, std::string_view event)
        {
            const auto* root = actor.Get3D(false);
            Clip* match = nullptr;
            for (const auto& graph : manager.graphs) {
                if (!root || !graph || graph->rootNode != root || graph->holder != &actor) continue;
                const auto* behavior = graph->behaviorGraph;
                if (!behavior || !behavior->activeNodes) continue;
                for (const auto& node : *behavior->activeNodes) {
                    auto* clone = node.nodeClone;
                    if (!clone || clone == node.nodeTemplate || clone->cloneState != RE::hkbNode::CloneState::kClone) continue;
                    auto* clip = skyrim_cast<Clip*>(clone);
                    if (!clip || !clip->animationControl ||
                        !MatchesGraphClip(event, Name(clip->name), Name(clip->animationName))) continue;
                    if (match && match != clip) return nullptr;
                    match = clip;
                }
            }
            return match;
        }

        bool HasForwardOnlyTriggers(const RE::hkRefPtr<RE::hkbClipTriggerArray>& triggers, bool loop)
        {
            if (!triggers) return false;
            // Retain authored graph transitions. Looping clip annotations can run
            // through Havok's regular update, which supports backwards wrap.
            return std::ranges::any_of(triggers->triggers, [loop](const auto& trigger) {
                return !loop || !trigger.isAnnotation;
            });
        }
    }

    void ResetGraphRate(ActorTarget target)
    {
        const auto found = overrides.find(target);
        if (found == overrides.end()) return;
        const auto manager = found->second.manager;
        if (manager) {
            const RE::BSSpinLockGuard lock{manager->GetRuntimeData().updateLock};
            found->second.Restore();
        }
        overrides.erase(found);
    }

    GraphRate UpdateGraphRate(ActorTarget actor_target, RE::Actor& actor, std::string_view event,
        float rate, bool allow_reverse, bool start_reversed)
    {
        const auto previous = overrides.find(actor_target);
        if (rate == 1.0F && (previous == overrides.end() || !previous->second.reversed)) {
            ResetGraphRate(actor_target);
            return {};
        }
        RE::BSAnimationGraphManagerPtr manager;
        actor.GetAnimationGraphManager(manager);
        if (previous != overrides.end() && manager.get() != previous->second.manager.get()) {
            ResetGraphRate(actor_target);
        }
        if (!manager) return {};
        auto& owned = overrides[actor_target];
        const RE::BSSpinLockGuard lock{manager->GetRuntimeData().updateLock};
        auto* clip = FindClip(*manager, actor, event);
        auto* control = clip ? clip->animationControl.get() : nullptr;
        if (clip != owned.clip.get() || control != owned.control.get()) {
            owned.Restore();
            owned = {};
        }
        if (!clip) return {};
        const bool loop = clip->mode == Clip::kModeLooping;
        if (clip->enforcedDuration > 0.0F || (!loop && clip->mode != Clip::kModeSinglePlay)) {
            owned.Restore();
            owned = {};
            return {};
        }
        const auto* animation = control->binding && control->binding->animation ?
            control->binding->animation.get() : nullptr;
        const auto end = animation ? animation->duration - control->cropEndAmountLocalTime : 0.0F;
        const auto begin = control->cropStartAmountLocalTime;
        const bool can_reverse = allow_reverse && std::isfinite(end) && end > begin &&
            !HasForwardOnlyTriggers(clip->triggers, loop) && !HasForwardOnlyTriggers(clip->originalTriggers, loop);
        if (!can_reverse) rate = std::abs(rate);
        const bool fresh = !owned.clip;
        const auto clip_speed = !owned.applied || clip->playbackSpeed != owned.written ?
            clip->playbackSpeed : owned.clip_speed;
        const auto control_speed = !owned.applied || control->playbackSpeed != owned.written ?
            control->playbackSpeed : owned.control_speed;
        const auto target = clip_speed * rate;
        if (!std::isfinite(target) || clip_speed == 0.0F) {
            owned.Restore();
            owned = {};
            return {};
        }

        if (fresh && start_reversed && rate < 0.0F && !loop) {
            clip->localTime = control->localTime = target < 0.0F ? end : begin;
            clip->atEnd = false;
        }
        const bool reversed = !loop && (owned.reversed || rate < 0.0F);
        const bool finished = reversed && !loop && clip->atEnd &&
            (target < 0.0F ? clip->localTime <= begin : clip->localTime >= end);
        if (fresh) {
            owned.manager = manager;
            owned.clip.reset(clip);
            owned.control.reset(control);
        }
        owned.reversed = reversed;
        owned.clip_speed = clip_speed;
        owned.control_speed = control_speed;
        if (rate == 1.0F) {
            owned.Restore();
            owned.applied = false;
        } else {
            owned.written = target;
            clip->playbackSpeed = control->playbackSpeed = owned.written;
            owned.applied = true;
        }
        return {std::abs(rate), true, can_reverse, reversed, finished};
    }
}
