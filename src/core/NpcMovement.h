// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <unordered_map>

namespace RE { class Actor; class NiAVObject; class TESPackage; }

namespace SkyEmote
{
    // Caller serializes access. A hold belongs to one loaded actor and model.
    class NpcMovementHolds
    {
    public:
        void Add(const RE::Actor* actor, std::uint32_t form, const RE::NiAVObject* model)
        {
            holds_.insert_or_assign(actor, Identity{form, model});
        }

        bool Contains(const RE::Actor* actor, std::uint32_t form, const RE::NiAVObject* model) const
        {
            const auto found = holds_.find(actor);
            return found != holds_.end() && found->second.form == form && found->second.model == model;
        }

        void Remove(const RE::Actor* actor) { holds_.erase(actor); }
        void Clear() { holds_.clear(); }
        bool Empty() const { return holds_.empty(); }

    private:
        struct Identity
        {
            std::uint32_t form;
            const RE::NiAVObject* model;
        };
        std::unordered_map<const RE::Actor*, Identity> holds_;
    };

    // Skyrim checks these countdowns separately from package interrupt flags.
    // Only extend a timer about to expire. A longer engine cooldown takes precedence.
    struct NpcTalkDelay
    {
        static constexpr float minimum = 0.5F;
        float added{};

        void Hold(float& timer)
        {
            if (timer > minimum) {
                added = 0.0F;
            } else if (timer < minimum) {
                added = std::min(minimum, added + minimum - timer);
                timer = minimum;
            }
        }

        void Release(float& timer)
        {
            if (added > 0.0F && timer > 0.0F && timer <= minimum) {
                timer = std::max(0.0F, timer - added);
            }
            added = 0.0F;
        }
    };

    inline bool WithinPairMark(float dx, float dy, float apart_x, float apart_y)
    {
        constexpr float tolerance = 24.01F;
        const auto distance2 = dx * dx + dy * dy;
        if (distance2 <= tolerance * tolerance) return true;
        // Close dances can put two controllers inside each other. Allow outward
        // separation up to a 64-unit span, but keep the usual lateral limit.
        const auto spacing = std::sqrt(apart_x * apart_x + apart_y * apart_y);
        const auto allowance = 64.0F - spacing;
        if (allowance <= 0.0F || distance2 > allowance * allowance) return false;
        if (spacing == 0.0F) return true;
        return dx * apart_x + dy * apart_y > 0.0F &&
            std::abs(dx * apart_y - dy * apart_x) <= tolerance * spacing;
    }

    struct NpcStance
    {
        enum class Result { Ready, Wait, Request, Timeout };

        // Use unpaused frame time, independent of either animation clock.
        Result Update(bool ready, bool stable, double delta)
        {
            if (ready) {
                elapsed = retry = 0.0;
                return Result::Ready;
            }
            elapsed += delta;
            if (elapsed >= 4.0) return Result::Timeout;
            retry -= delta;
            if (!stable || retry > 0.0) return Result::Wait;
            retry = 0.5;
            return Result::Request;
        }

        double elapsed{};
        double retry{};
    };

    // A native idle may draw its own prop. Only direct clips prescribe a fixed stance.
    struct NpcActionHold
    {
        std::uint32_t form;
        const RE::NiAVObject* model;
        const RE::TESPackage* package;
        std::optional<bool> drawn;

        bool Blocks(std::uint32_t id, const RE::NiAVObject* root, const RE::TESPackage* current,
            std::optional<bool> weapon_request) const
        {
            return form == id && model == root && package && package == current &&
                (!weapon_request || (drawn && *drawn != *weapon_request));
        }
    };

    bool InstallNpcMovementHook();
    void HoldNpcActions(const RE::Actor* actor, NpcActionHold hold);
    void ReleaseNpcActions(const RE::Actor* actor, const RE::TESPackage* package);
    bool HoldNpcMovement(RE::Actor& actor, const RE::NiAVObject* model);
    void ReleaseNpcMovement(const RE::Actor* actor);
    void ClearNpcMovement();
}
