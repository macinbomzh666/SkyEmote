// SPDX-License-Identifier: MIT
#include "NpcMovement.h"

#include <RE/A/Actor.h>
#include <RE/B/BGSBodyPartDefs.h>
#include <RE/C/Character.h>
#include <RE/M/MiddleHighProcessData.h>
#include <REL/Relocation.h>
#include <SKSE/SKSE.h>
#include <Windows.h>

#include <atomic>
#include <cstring>
#include <mutex>

namespace SkyEmote
{
    namespace
    {
        using ModifyMovement = void(RE::Actor*, float, RE::NiPoint3&, RE::NiPoint3&);
        using DrawWeapon = void(RE::Actor*, bool);
        using ActivateFurniture = bool(RE::TESFurniture*, RE::TESObjectREFR*, RE::TESObjectREFR*,
            std::uint8_t, RE::TESBoundObject*, std::int32_t);
        using Dialogue = void(RE::Actor*, RE::Actor*, RE::PackageLocation*, RE::PackageLocation*);
        std::atomic<ModifyMovement*> previous{};
        std::atomic<DrawWeapon*> previous_draw{};
        std::atomic<Dialogue*> previous_dialogue{};
        std::atomic<ActivateFurniture*> previous_furniture{};
        std::atomic<bool> has_actions{false};
        struct ActionFilter
        {
            NpcActionHold hold;
            bool logged_weapon{};
            bool logged_dialogue{};
            bool logged_furniture{};
        };
        std::unordered_map<const RE::Actor*, ActionFilter> actions;
        std::uintptr_t character_vtable{};
        std::atomic<bool> has_holds{false};
        std::mutex hold_mutex;
        NpcMovementHolds holds;

        void ModifyNpcMovement(RE::Actor* actor, float dt, RE::NiPoint3& translation, RE::NiPoint3& rotation)
        {
            previous.load()(actor, dt, translation, rotation);
            if (!has_holds.load()) return;
            const auto form = actor->GetFormID();
            const auto* model = actor->Get3D(false);
            const std::lock_guard lock(hold_mutex);
            if (holds.Contains(actor, form, model)) {
                // Leave vertical motion to the engine. Only filter the current motion update.
                translation.x = translation.y = 0.0F;
                rotation = {};
            }
        }

        bool BlockAction(RE::Actor* actor, bool ActionFilter::*notice, const char* name, std::optional<bool> draw = {})
        {
            if (!actor || !has_actions.load()) return false;
            {
                const std::lock_guard lock(hold_mutex);
                if (!actions.contains(actor)) return false;
            }
            const auto* process = actor->GetMiddleHighProcess();
            if (!process || !process->runOncePackage.package) return false;
            const auto* model = actor->Get3D(false);
            if (actor->IsInCombat() || actor->GetCurrentScene() || actor->IsDead()) return false;
            bool report;
            {
                const std::lock_guard lock(hold_mutex);
                const auto found = actions.find(actor);
                if (found == actions.end() || !found->second.hold.Blocks(actor->GetFormID(), model,
                        process->runOncePackage.package, draw)) return false;
                auto& logged = found->second.*notice;
                report = !logged;
                logged = true;
            }
            if (report) {
                SKSE::log::debug("NPC emote filtered {}: actor={:08X}", name, actor->GetFormID());
            }
            return true;
        }

        void DrawNpcWeapon(RE::Actor* actor, bool draw)
        {
            if (!BlockAction(actor, &ActionFilter::logged_weapon, draw ? "draw" : "sheathe", draw)) {
                previous_draw.load()(actor, draw);
            }
        }

        void InitiateNpcDialogue(RE::Actor* actor, RE::Actor* target, RE::PackageLocation* from, RE::PackageLocation* to)
        {
            if (BlockAction(actor, &ActionFilter::logged_dialogue, "dialogue") ||
                BlockAction(target, &ActionFilter::logged_dialogue, "dialogue target")) return;
            previous_dialogue.load()(actor, target, from, to);
        }

        bool ActivateNpcFurniture(RE::TESFurniture* furniture, RE::TESObjectREFR* target, RE::TESObjectREFR* user,
            std::uint8_t flags, RE::TESBoundObject* object, std::int32_t count)
        {
            // Refuse entry before the engine reserves a marker. Never alter furniture records.
            if (user && user->Is(RE::FormType::ActorCharacter) &&
                BlockAction(static_cast<RE::Actor*>(user), &ActionFilter::logged_furniture, "furniture")) return false;
            return previous_furniture.load()(furniture, target, user, flags, object, count);
        }

        template <class Function>
        bool ExecutableAddress(Function* function)
        {
            MEMORY_BASIC_INFORMATION region{};
            if (!VirtualQuery(reinterpret_cast<const void*>(function), &region, sizeof(region)) ||
                region.State != MEM_COMMIT || (region.Protect & PAGE_GUARD)) return false;
            switch (region.Protect & 0xFF) {
            case PAGE_EXECUTE:
            case PAGE_EXECUTE_READ:
            case PAGE_EXECUTE_READWRITE:
            case PAGE_EXECUTE_WRITECOPY:
                return true;
            default:
                return false;
            }
        }

        template <class Function>
        bool InstallHook(std::uintptr_t table, unsigned slot, Function* replacement, std::atomic<Function*>& chain)
        {
            const auto entry = table + slot * sizeof(Function*);
            const auto rdata = REL::Module::get().segment(REL::Segment::rdata);
            if (rdata.size() < sizeof(Function*) || entry < rdata.address() ||
                entry - rdata.address() > rdata.size() - sizeof(Function*)) return false;
            const auto original = *reinterpret_cast<Function* const*>(entry);
            if (!ExecutableAddress(original)) return false;
            chain.store(original);
            return REL::safe_write(entry, &replacement, sizeof(replacement), &original, sizeof(original));
        }
    }

    bool InstallNpcMovementHook()
    {
        if (character_vtable) return true;
        const auto& module = REL::Module::get();
        const auto version = module.version();
        if (version != SKSE::RUNTIME_SSE_1_5_97 && version != SKSE::RUNTIME_SSE_1_6_640 &&
            version != SKSE::RUNTIME_SSE_1_6_1170 && version != SKSE::RUNTIME_SSE_1_6_1179 &&
            version != SKSE::RUNTIME_SSE_1_7_104) return false;

        // CommonLib SE/AE Character slots. The player uses a separate table.
        const REL::Relocation<std::uintptr_t> table{RE::VTABLE_Character[0]};
        if (!InstallHook(table.address(), 0x11A, ModifyNpcMovement, previous)) return false;
        if (!InstallHook(table.address(), 0xA6, DrawNpcWeapon, previous_draw)) {
            SKSE::log::warn("NPC weapon filtering is unavailable");
        }
        if (!InstallHook(table.address(), 0xD8, InitiateNpcDialogue, previous_dialogue)) {
            SKSE::log::warn("NPC dialogue filtering is unavailable");
        }
        const REL::Relocation<std::uintptr_t> furniture{RE::VTABLE_TESFurniture[0]};
        if (!InstallHook(furniture.address(), 0x37, ActivateNpcFurniture, previous_furniture)) {
            SKSE::log::warn("NPC furniture filtering is unavailable");
        }
        character_vtable = table.address();
        return true;
    }

    void HoldNpcActions(const RE::Actor* actor, NpcActionHold hold)
    {
        const std::lock_guard lock(hold_mutex);
        actions.insert_or_assign(actor, ActionFilter{hold});
        has_actions.store(true);
    }

    void ReleaseNpcActions(const RE::Actor* actor, const RE::TESPackage* package)
    {
        const std::lock_guard lock(hold_mutex);
        const auto found = actions.find(actor);
        if (found != actions.end() && found->second.hold.package == package) actions.erase(found);
        has_actions.store(!actions.empty());
    }

    bool HoldNpcMovement(RE::Actor& actor, const RE::NiAVObject* model)
    {
        if (!character_vtable || !model) return false;
        std::uintptr_t table{};
        std::memcpy(&table, static_cast<const void*>(&actor), sizeof(table));
        if (table != character_vtable) return false;
        const std::lock_guard lock(hold_mutex);
        holds.Add(&actor, actor.GetFormID(), model);
        has_holds.store(true);
        return true;
    }

    void ReleaseNpcMovement(const RE::Actor* actor)
    {
        if (!actor) return;
        const std::lock_guard lock(hold_mutex);
        holds.Remove(actor);
        has_holds.store(!holds.Empty());
    }

    void ClearNpcMovement()
    {
        const std::lock_guard lock(hold_mutex);
        actions.clear();
        has_actions.store(false);
        holds.Clear();
        has_holds.store(false);
    }
}
