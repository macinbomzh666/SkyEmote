// SPDX-License-Identifier: MIT
#include "Playback.h"
#include "PlaybackWindow.h"
#include "PlayerHubAPI.h"
#include "DirectPose.h"
#include "PoseClip.h"
#include "FacePlayback.h"
#include "FacePresets.h"
#include "GraphPlaybackRate.h"
#include "Input.h"
#include "NpcMovement.h"
#include "PairedEmotes.h"
#include "StateSequence.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include <RE/A/AIProcess.h>
#include <RE/B/BSAnimationGraphEvent.h>
#include <RE/B/BSAnimationGraphManager.h>
#include <RE/B/BSFadeNode.h>
#include <RE/B/BShkbAnimationGraph.h>
#include <RE/B/bhkCharacterController.h>
#include <RE/I/INISettingCollection.h>
// Typed TESForm lookups need FormTraits for the As<T> template definition.
#include <RE/F/FormTraits.h>
#include <RE/H/HighProcessData.h>
#include <RE/M/MiddleHighProcessData.h>
#include <RE/N/NiAVObject.h>
#include <RE/T/TES.h>
#include <RE/T/TESNPC.h>
#include <RE/P/PlayerCharacter.h>
#include <RE/P/PlayerCamera.h>
#include <RE/M/Main.h>
#include <RE/M/MenuTopicManager.h>
#include <RE/P/PlayerControls.h>
#include <RE/T/TESDataHandler.h>
#include <RE/T/TESForm.h>
#include <RE/T/TESIdleForm.h>
#include <RE/T/TESPackage.h>
#include <RE/U/UI.h>
#include <SKSE/SKSE.h>

namespace SkyEmote
{
    std::mutex playback_state_mutex;

    namespace
    {
        using Clock = std::chrono::steady_clock;
        constexpr float npc_range = 1200.0F;

        // The menu can request commands and read results on a different thread from the game.
        // Therefore, we need the following atomics to share loading state and results safely,
        // and to discard queued commands when the player loads another character or a save
        // from a different point in time. A Wave queued before loading must not run in the new save.
        // Incremented at load start/completion/new game. Tasks retain the ID of their save session.
        std::atomic<std::uint64_t> session_id{0};
        // False before/during loading, true only after a successful load or new game.
        std::atomic<bool> ready{false};
        std::atomic<unsigned> face_playback_intensity{DefaultFacePlaybackIntensity};
        std::atomic<bool> face_preview_active{false};
        std::atomic<bool> deferred_face_active{false};
        std::atomic<bool> player_active{false};
        std::atomic<bool> any_active{false};
        std::atomic<std::shared_ptr<const PlaybackView>> published_view{std::make_shared<const PlaybackView>()};
        std::mutex request_mutex;
        ActorRequests requests;
        // Render/load notifications set this when scheduling work. The main-thread task clears
        // it after updating, so a slow frame cannot accumulate duplicate playback updates.
        std::atomic<bool> update_pending{false};

        enum class Phase { PreparingNpc, WaitingForWeapon, Preparing, Sequence, Playing };
        enum class Feedback { Menu, LogOnly };

        struct StagedPair
        {
            RE::NiPoint3 player_origin;
            Pairing::Part kind;
        };

        struct LocalPair
        {
            ActorTarget first, second;
            LocalPairPlacement placement;
            Clock::time_point previous_tick = Clock::now();
            double elapsed{};
        };

        struct NpcConversation
        {
            RE::HighProcessData* owner{};
            NpcTalkDelay greeting, conversation;

            void Hold(RE::Actor& actor)
            {
                auto* high = actor.GetHighProcess();
                if (high != owner) *this = NpcConversation{high};
                if (!high) return;
                greeting.Hold(high->greetingTimer);
                conversation.Hold(high->checkToTalkTimer);
            }

            void Release(RE::Actor& actor)
            {
                if (auto* high = actor.GetHighProcess(); high && high == owner) {
                    greeting.Release(high->greetingTimer);
                    conversation.Release(high->checkToTalkTimer);
                }
                *this = {};
            }
        };

        // Keep world collision for floor support. Track the exact controller that
        // we changed, as placement or a model rebuild can replace it.
        struct PairCollision
        {
            RE::NiPointer<RE::bhkCharacterController> controller;
            RE::Setting* player_collision{};
            bool changed_controller{};
            bool changed_player{};

            void ReleaseController()
            {
                if (controller && changed_controller) {
                    controller->flags.reset(RE::CHARACTER_FLAGS::kNoCharacterCollisions);
                }
                controller = {};
                changed_controller = false;
            }

            void Hold(RE::Actor& actor, bool player)
            {
                constexpr auto flag = RE::CHARACTER_FLAGS::kNoCharacterCollisions;
                auto* current = actor.GetCharController();
                if (current != controller.get()) {
                    ReleaseController();
                    controller = RE::NiPointer<RE::bhkCharacterController>(current);
                    changed_controller = current && !current->flags.any(flag);
                }
                if (current && !current->flags.any(flag)) current->flags.set(flag);
                if (!player) return;
                if (!player_collision) {
                    // Same in-memory Havok setting used by Ballroom Dancing.
                    auto* ini = RE::INISettingCollection::GetSingleton();
                    auto* setting = ini ? ini->GetSetting("bDisablePlayerCollision:HAVOK") : nullptr;
                    if (!setting || setting->GetType() != RE::Setting::Type::kBool) return;
                    player_collision = setting;
                    changed_player = !setting->GetBool();
                }
                if (!player_collision->GetBool()) player_collision->SetBool(true);
            }

            void Release()
            {
                ReleaseController();
                if (player_collision && changed_player) player_collision->SetBool(false);
                player_collision = nullptr;
                changed_player = false;
            }
        };

        struct Playback
        {
            std::string event, name;
            PlaybackOptions options;
            // Session identifies the save. Request identifies this selection's completion notices.
            std::uint64_t session, request;
            // Retain the third-person model that performs the emote, even in first person.
            // A rebuilt model invalidates ownership, but switching camera views must not.
            RE::NiPointer<RE::NiAVObject> root;
            // Independent emotes prepare after reset. Related state actions use Sequence directly.
            Phase phase = Phase::WaitingForWeapon;
            // Request the target stance once an in-progress weapon transition finishes.
            bool stance_requested = false;
            // Set only after PlayIdle succeeds. Stop must release the engine's special-idle action too.
            bool native_idle_started = false;
            // The plan contains setup first and the requested main event last.
            std::vector<PlaybackStep> steps;
            std::size_t step_index = 0;
            bool step_started = false;
            std::string state;
            // While a step is rejected, elapsed is its bounded wait and retry_wait throttles attempts.
            // Once accepted, elapsed starts at zero and measures that step's actual entry.
            double retry_wait = 0.0;
            // Seconds in the current preparation, entry, retry wait or repeat period. Excludes pauses.
            double elapsed = 0.0;
            // Last observed camera/clock state, used to log transitions without per-frame messages.
            bool free_camera = false;
            bool clock_paused = false;
            Clock::time_point previous_tick = Clock::now();
            // Start acknowledgement time filters out late completion notices from the previous idle.
            Clock::time_point started{};
            FacePlayback face;
            std::vector<PoseClip> direct_clips;
            std::optional<PoseClip> direct_loop;
            double clip_elapsed = 0.0;
            bool graph_start_reversed = false;
            AnimationRateSupport rate_support = AnimationRateSupport::Available;
            std::optional<Clock::time_point> paired_start;
            std::optional<float> paired_plane_z;
            double paired_uplink_seconds = 0.0;
            bool paired_drawn = false;
            RE::ActorHandle paired_partner;
            RE::NiPoint3 paired_partner_origin{};
            std::optional<StagedPair> staged_pair;
            Feedback feedback = Feedback::Menu;
            RE::FormID owner{};
            bool graph_started = false;
            std::shared_ptr<LocalPair> local_pair;
            RE::NiPoint3 anchor{};
            const RE::Actor* movement_owner{};
            RE::NiPointer<RE::Actor> npc_package_actor;
            RE::TESPackage* npc_package{};
            bool requested_furniture_exit = false;
            NpcStance npc_stance;
            NpcConversation npc_conversation;
            PairCollision pair_collision;
            double ambient_wait{};
            double package_retry{};

            bool Direct() const { return !options.clip.empty(); }
            bool ReverseAllowed() const
            {
                return phase == Phase::Playing && (options.mode == PlaybackMode::Loop ||
                    (options.state.empty() && options.requires_state.empty()));
            }
        };

        struct ActorPlayback
        {
            ActorPlaybackView view;
            RE::ActorHandle actor;
            std::optional<Playback> playing;
            bool nearby = false;

            bool IsPlayer() const { return view.target == PlayerTarget; }
            RE::NiPointer<RE::Actor> Resolve() const
            {
                return IsPlayer() ? RE::NiPointer<RE::Actor>(RE::PlayerCharacter::GetSingleton()) : actor.get();
            }
        };

        double DirectDuration(const Playback& playing, const PoseClip& clip)
        {
            return playing.options.duration_seconds > 0.0 ? playing.options.duration_seconds : clip.seconds;
        }

        // Only game tasks and input holding playback_state_mutex access live slots.
        ActorPlayback player_slot;
        std::map<ActorTarget, ActorPlayback> npc_slots;
        bool view_dirty = true;
        Clock::time_point next_actor_scan{};
        Clock::time_point next_unstuck{};
        PlaybackWindow<PlayerHubAPI::IVPlayerHub1> playback_window;
        struct FacePreview
        {
            FacePlayback face;
            Clock::time_point ends;
            std::uint64_t session;
        };
        std::optional<FacePreview> face_preview;
        FacePlayback deferred_face;
        std::uint64_t deferred_face_session{};

        ActorPlayback* FindSlot(ActorTarget target)
        {
            if (target == PlayerTarget) return &player_slot;
            const auto found = npc_slots.find(target);
            return found == npc_slots.end() ? nullptr : &found->second;
        }

        std::uint64_t IssueRequest(ActorTarget target)
        {
            const std::lock_guard lock(request_mutex);
            return requests.Issue(target);
        }

        bool CurrentRequest(ActorTarget target, std::uint64_t request, std::optional<ActorTarget> partner = {})
        {
            const std::lock_guard lock(request_mutex);
            return requests.Current(target, request, partner);
        }

        void PublishView()
        {
            if (!std::exchange(view_dirty, false)) return;
            auto view = std::make_shared<PlaybackView>();
            view->session = session_id.load();
            view->player = player_slot.view;
            bool active = player_slot.playing.has_value();
            for (const auto& [target, slot] : npc_slots) {
                active |= slot.playing.has_value();
                if (slot.nearby) view->npcs.push_back(slot.view);
            }
            std::ranges::sort(view->npcs, [](const ActorPlaybackView& a, const ActorPlaybackView& b) {
                return a.name == b.name ? a.target < b.target : a.name < b.name;
            });
            player_active.store(player_slot.playing.has_value());
            any_active.store(active);
            published_view.store(std::move(view));
        }

        float AnimationRate(const ActorPlayback& slot)
        {
            return static_cast<float>(slot.view.animation_rate) / NormalAnimationRate;
        }

        void ReleaseFace(FacePlayback& face, RE::Actor* actor, bool is_player = true)
        {
            if (is_player && face.AppliedIntensity() > 0.0F && GetPoseEditorState() != PoseEditorState::Closed) {
                // Body playback can end while the editor is still displaying its captured pose.
                deferred_face = std::exchange(face, {});
                deferred_face_session = session_id.load();
                deferred_face_active.store(true);
            } else {
                face.Release(actor);
            }
        }

        void ReleaseDeferredFace(RE::PlayerCharacter* player)
        {
            if (deferred_face_session == session_id.load()) deferred_face.Release(player);
            deferred_face = {};
            deferred_face_active.store(false);
        }

        struct Completion
        {
            std::uint64_t request;
            Clock::time_point when{};
            const RE::BSTEventSource<RE::BSAnimationGraphEvent>* source{};
        };
        std::mutex completion_mutex;
        std::map<RE::FormID, Completion> completions;

        void LogPlaybackResult(const std::string& message, bool error)
        {
            if (!message.empty()) {
                if (error) SKSE::log::warn("Playback: {}", message);
                else SKSE::log::info("Playback: {}", message);
            }
        }

        void PublishCommandResult(ActorPlayback& slot, std::string message, bool error = false,
            Feedback feedback = Feedback::Menu)
        {
            LogPlaybackResult(message, error);
            if (feedback == Feedback::Menu) {
                slot.view.result = {std::move(message), error};
                view_dirty = true;
            }
        }

        void ReportPlayback(ActorPlayback& slot, std::string message, bool error = false)
        {
            PublishCommandResult(slot, std::move(message), error, slot.playing->feedback);
        }

        void PublishStatus(ActorPlayback& slot)
        {
            const auto& playback = slot.playing;
            std::string state;
            bool transitioning = false;
            if (playback) {
                state = playback->state;
                transitioning = playback->phase != Phase::Playing ||
                    (!playback->options.requires_state.empty() && playback->options.state.empty());
                if (state.empty() && !transitioning && playback->options.mode == PlaybackMode::Loop) {
                    state = playback->name;
                }
            }
            slot.view.status = {std::move(state), transitioning,
                playback ? playback->options.state_scope : "",
                playback ? playback->rate_support : AnimationRateSupport::Available};
            slot.view.playing = playback && playback->step_started;
            view_dirty = true;
        }

        void ReleaseNpcPackage(Playback& playback)
        {
            auto actor = std::move(playback.npc_package_actor);
            auto* package = std::exchange(playback.npc_package, nullptr);
            if (!actor || !package) return;
            ReleaseNpcActions(actor.get(), package);
            playback.npc_conversation.Release(*actor);
            auto* process = actor->GetActorRuntimeData().currentProcess;
            // Clearing the interrupt slot can resume another system's package. Only clear ours.
            if (process && process->middleHigh && process->middleHigh->runOncePackage.package == package) {
                process->SetRunOncePackage(nullptr, actor.get());
                SKSE::log::debug("NPC emote AI released: actor={:08X}", actor->GetFormID());
            }
        }

        void ForgetPlayback(ActorPlayback& slot, bool publish_status = true, bool reuse_pose = false)
        {
            auto& playback = slot.playing;
            if (playback) ReleaseNpcMovement(playback->movement_owner);
            ResetGraphRate(slot.view.target);
            const auto actor = slot.Resolve();
            if (!reuse_pose) {
                if (playback && playback->Direct()) {
                    StopDirectPose(playback->root.get(), !actor || actor->Get3D(false) != playback->root.get());
                    if (playback->paired_start) StopPairedPartnerPose();
                }
                if (slot.IsPlayer()) playback_window.Close();
            }
            if (playback && playback->face.Active() && playback->session == session_id.load()) {
                ReleaseFace(playback->face, actor.get(), slot.IsPlayer());
            }
            if (playback) {
                playback->pair_collision.Release();
                ReleaseNpcPackage(*playback);
                const std::lock_guard lock(completion_mutex);
                completions.erase(playback->owner);
            }
            playback.reset();
            if (slot.IsPlayer()) player_active.store(false);
            if (publish_status) {
                PublishStatus(slot);
            }
        }

        bool ResetGraph(ActorPlayback& slot, RE::Actor* actor, bool native_idle = false)
        {
            ResetGraphRate(slot.view.target);
            const auto weapon = actor->AsActorState()->GetWeaponState();
            // Default-state resets can skip the weapon attachment/control events that
            // drawing and sheathing still need. Never force a reset in those transitions.
            if (weapon != RE::WEAPON_STATE::kSheathed && weapon != RE::WEAPON_STATE::kDrawn) return false;
            // Attempt every cleanup event even if an earlier one is rejected.
            bool accepted = false;
            if (native_idle) {
                // IdleStop_Loose exits the engine's special-idle action.
                auto* stop = RE::TESForm::LookupByID<RE::TESIdleForm>(0x0010D9EE);
                auto* process = actor->GetActorRuntimeData().currentProcess;
                const bool stopped = stop && process && process->PlayIdle(actor, stop, nullptr);
                accepted |= stopped;
                SKSE::log::info("Native idle stop accepted={}", stopped);
            }
            for (const auto event : {"IdleStop", "OffsetStop", "IdleForceDefaultState"}) {
                accepted |= actor->NotifyAnimationGraph(RE::BSFixedString(event));
            }
            return accepted;
        }

        bool OwnsGraph(ActorPlayback& slot, RE::Actor* actor)
        {
            const auto& playback = slot.playing;
            return playback && ready.load() && playback->session == session_id.load() && actor &&
                actor->Is3DLoaded() && playback->root.get() == actor->Get3D(false);
        }

        bool IsNearbyNpc(RE::Actor& actor, const RE::PlayerCharacter& player)
        {
            const auto* cell = actor.GetParentCell();
            const auto* world = actor.GetWorldspace();
            const bool same_area = cell && player.GetParentCell() &&
                (cell == player.GetParentCell() || (world && world == player.GetWorldspace()));
            return &actor != &player && actor.Is3DLoaded() && !actor.IsDead() && !actor.IsDisabled() &&
                same_area &&
                (actor.GetPosition() - player.GetPosition()).SqrLength() <= npc_range * npc_range &&
                actor.IsHumanoid() && !IsPlayerHubPeer(actor);
        }

        bool InFurniture(RE::Actor& actor)
        {
            return actor.GetOccupiedFurniture() ||
                actor.AsActorState()->GetSitSleepState() != RE::SIT_SLEEP_STATE::kNormal;
        }

        bool NpcBusy(RE::Actor& actor)
        {
            return actor.IsInCombat() || actor.GetCurrentScene() || InFurniture(actor);
        }

        RE::TESPackage* InterruptPackage(const RE::Actor& actor)
        {
            const auto* process = actor.GetMiddleHighProcess();
            return process ? process->runOncePackage.package : nullptr;
        }

        void LogNpcAction(RE::Actor& actor, const char* reason)
        {
            const auto* package = actor.GetCurrentPackage();
            const auto* high = actor.GetHighProcess();
            const auto* dialogue = RE::MenuTopicManager::GetSingleton();
            SKSE::log::debug("NPC emote {}: actor={:08X} package={} procedure={} runOnce={} weapon={} furniture={} "
                "speaker={} scene={} combat={} aiEnabled={} process={} greeting={}", reason, actor.GetFormID(),
                package ? static_cast<int>(package->packData.packType.get()) : -1,
                package ? static_cast<int>(package->procedureType.get()) : -1, InterruptPackage(actor) != nullptr,
                static_cast<unsigned>(actor.AsActorState()->GetWeaponState()), InFurniture(actor),
                dialogue && dialogue->IsCurrentSpeaker(actor.GetHandle()), actor.GetCurrentScene() != nullptr,
                actor.IsInCombat(), actor.IsAIEnabled(), actor.GetMiddleHighProcess() != nullptr,
                high && high->greetingPlayer);
        }

        bool CanTakeOverNpc(RE::Actor& actor)
        {
            const auto* dialogue = RE::MenuTopicManager::GetSingleton();
            const bool available = actor.IsAIEnabled() && actor.GetMiddleHighProcess() &&
                !actor.IsInCombat() && !actor.GetCurrentScene() &&
                !(dialogue && dialogue->IsCurrentSpeaker(actor.GetHandle()));
            if (!available) LogNpcAction(actor, "unavailable");
            return available;
        }

        bool AmbientAction(const RE::TESPackage& package)
        {
            using Type = RE::PACKAGE_TYPE;
            // PACKAGE_TYPE is a single ordinal even though CommonLib wraps it in EnumSet.
            switch (package.packData.packType.get()) {
            case Type::kFollow:
                // Proximity greetings create a temporary follow without an escort.
                return package.procedureType == RE::PACKAGE_PROCEDURE_TYPE::kFollowWithoutEscort;
            case Type::kDialogue:
            case Type::kInGameDialogue:
            case Type::kAvoidPlayer:
            case Type::kMovementBlocked:
            case Type::kSpectator:
            case Type::kReactToDead:
                return true;
            default:
                return false;
            }
        }

        bool HasOtherNpcAction(RE::Actor& actor, const RE::TESPackage* owned)
        {
            const auto* package = InterruptPackage(actor);
            if (!package || package == owned || AmbientAction(*package) ||
                package->packData.packType == RE::PACKAGE_TYPE::kGetUpFromChairBed) return false;
            LogNpcAction(actor, "blocked by another package");
            return true;
        }

        bool AcquireNpcPackage(Playback& playback, RE::Actor& actor)
        {
            if (!actor.GetMiddleHighProcess() || InterruptPackage(actor)) return false;
            auto* package = RE::TESPackage::CreatePackage(RE::PACKAGE_TYPE::kDoNothing);
            if (!package) return false;
            using Flag = RE::PACKAGE_DATA::GeneralFlag;
            package->packData.packFlags.set(Flag::kMustComplete, Flag::kContinueIfPCNear);
            package->packData.packFlags.set(playback.paired_drawn, Flag::kWeaponDrawn);
            // Disable greetings, chatter and world reactions only on our temporary package.
            package->packData.foBehaviorFlags.reset();
            package->procedureType = RE::PACKAGE_PROCEDURE_TYPE::kDoNothing;
            playback.npc_package_actor = RE::NiPointer<RE::Actor>(&actor);
            playback.npc_package = package;
            // The native run-once slot suspends the ordinary schedule while leaving
            // AI processing and the animation graph on. The engine owns the package.
            HoldNpcActions(&actor, {actor.GetFormID(), playback.root.get(), package,
                playback.Direct() ? std::optional{playback.paired_drawn} : std::nullopt});
            actor.PutCreatedPackage(package, true, true, false);
            if (InterruptPackage(actor) == package) {
                SKSE::log::debug("NPC emote AI paused: actor={:08X}", actor.GetFormID());
                return true;
            }
            ReleaseNpcPackage(playback);
            return false;
        }

        std::expected<bool, const char*> KeepNpcPackage(Playback& playback, RE::Actor& actor, double delta)
        {
            const auto* current = InterruptPackage(actor);
            playback.package_retry = std::max(0.0, playback.package_retry - delta);
            if (playback.npc_package) {
                if (playback.npc_package_actor.get() != &actor) return std::unexpected("NPC identity changed.");
                if (current == playback.npc_package) {
                    playback.ambient_wait = 0.0;
                    return true;
                }
                LogNpcAction(actor, "lost package");
                ReleaseNpcPackage(playback);
            }
            // Let short native reactions finish. Never clear or replace someone else's package.
            if (current) {
                if (playback.ambient_wait == 0.0) LogNpcAction(actor, "waiting for AI");
                playback.ambient_wait += delta;
                const auto* high = actor.GetHighProcess();
                const bool greeting = high && high->greetingPlayer &&
                    current->procedureType == RE::PACKAGE_PROCEDURE_TYPE::kFollowWithoutEscort;
                // A voiced greeting may outlast a short AI reaction. Still bound a stuck package.
                if (AmbientAction(*current) && playback.ambient_wait < (greeting ? 15.0 : 6.0)) return false;
                LogNpcAction(actor, "AI interrupted playback");
                return std::unexpected("The NPC's AI action interrupted playback.");
            }
            // Throttle recreation if Skyrim drops a hold on the first frame.
            if (playback.package_retry > 0.0) {
                playback.ambient_wait += delta;
                if (playback.ambient_wait < 6.0) return false;
                return std::unexpected("The NPC could not keep the AI hold.");
            }
            if (!AcquireNpcPackage(playback, actor)) {
                LogNpcAction(actor, "could not pause AI");
                return std::unexpected("The NPC's current AI action could not be paused.");
            }
            playback.package_retry = 0.25;
            return true;
        }

        void ScanActors()
        {
            if (!IsMenuOpen()) return;
            const auto now = Clock::now();
            if (now < next_actor_scan) return;
            next_actor_scan = now + std::chrono::milliseconds(400);
            auto* player = RE::PlayerCharacter::GetSingleton();
            for (auto& [target, slot] : npc_slots) slot.nearby = false;
            if (player) {
                if (const auto* name = player->GetDisplayFullName()) player_slot.view.name = name;
                if (auto* tes = RE::TES::GetSingleton()) {
                    tes->ForEachReferenceInRange(player, npc_range, [&](RE::TESObjectREFR* reference) {
                        auto* actor = reference ? reference->As<RE::Actor>() : nullptr;
                        if (!actor || !IsNearbyNpc(*actor, *player)) return RE::BSContainer::ForEachResult::kContinue;
                        const auto handle = actor->GetHandle();
                        if (handle) {
                            auto& slot = npc_slots[handle.native_handle()];
                            slot.actor = handle;
                            slot.view.target = handle.native_handle();
                            const auto* name = actor->GetDisplayFullName();
                            slot.view.name = name && *name ? name : "Unnamed NPC";
                            slot.nearby = true;
                        }
                        return RE::BSContainer::ForEachResult::kContinue;
                    });
                }
            }
            const std::lock_guard lock(request_mutex);
            std::erase_if(npc_slots, [](const auto& entry) {
                if (entry.second.nearby || entry.second.playing) return false;
                requests.Retire(entry.first);
                return true;
            });
            view_dirty = true;
        }

        std::string CannotStart(RE::Actor* actor, bool allow_midair = false)
        {
            if (!actor || !actor->Is3DLoaded() || actor->IsDead()) {
                return "The actor is unavailable for playback.";
            }
            if (auto* ui = RE::UI::GetSingleton(); ui && ui->GameIsPaused()) {
                return "Close the pause menu before playing an emote.";
            }
            const auto* state = actor->AsActorState();
            if (!state) {
                return "The actor's animation state is unavailable.";
            }
            if (state->IsSwimming()) {
                return "Leave the water before playing an emote.";
            }
            if (actor->IsOnMount()) {
                return "Dismount before playing an emote.";
            }
            if (!allow_midair && actor->IsInMidair()) {
                return "Land before playing an emote.";
            }
            if (actor->IsInKillMove() || actor->IsInRagdollState() || state->IsStaggered()) {
                return "Wait for the current action to finish before playing an emote.";
            }
            return {};
        }

        bool StanceReady(RE::Actor& actor, bool draw)
        {
            const auto wanted = draw ? RE::WEAPON_STATE::kDrawn : RE::WEAPON_STATE::kSheathed;
            const auto* state = actor.AsActorState();
            return state && state->GetWeaponState() == wanted;
        }

        std::expected<bool, const char*> PrepareWeaponStance(Playback& playback, RE::Actor& actor, double delta)
        {
            const auto weapon = actor.AsActorState()->GetWeaponState();
            const bool stable = weapon == RE::WEAPON_STATE::kDrawn || weapon == RE::WEAPON_STATE::kSheathed;
            const bool ready = StanceReady(actor, playback.paired_drawn);
            if (!ready && playback.npc_stance.elapsed == 0.0) LogNpcAction(actor, "correcting weapon stance");
            switch (playback.npc_stance.Update(ready, stable, delta)) {
            case NpcStance::Result::Ready:
                return true;
            case NpcStance::Result::Request:
                actor.DrawWeaponMagicHands(playback.paired_drawn);
                break;
            case NpcStance::Result::Timeout:
                LogNpcAction(actor, "weapon timeout");
                return std::unexpected("A weapon transition did not finish.");
            case NpcStance::Result::Wait:
                break;
            }
            return false;
        }

        void HoldPlaybackMovement(Playback& playback, RE::Actor& actor)
        {
            if ((playback.local_pair || !playback.options.allow_movement) &&
                HoldNpcMovement(actor, playback.root.get())) {
                playback.movement_owner = &actor;
            }
        }

        void RegisterPlayback(ActorPlayback& slot, RE::Actor& actor)
        {
            auto& playback = *slot.playing;
            playback.owner = actor.GetFormID();
            // Both local pair members need a starting position, including the player.
            playback.anchor = actor.GetPosition();
            if (!slot.IsPlayer() && playback.phase != Phase::PreparingNpc) HoldPlaybackMovement(playback, actor);
            if (!playback.Direct()) {
                const std::lock_guard lock(completion_mutex);
                completions[playback.owner] = {playback.request};
            }
            // Input and the remote pairing task can run before the render snapshot is published.
            if (slot.IsPlayer()) player_active.store(true);
            any_active.store(true);
        }

        // Run menu requests through SKSE so the render thread never accesses actors.
        // The session check prevents a request from running after another character/save loads.
        template <class Action>
        bool QueueTask(Action action)
        {
            const auto queued_session_id = session_id.load();
            if (!ready.load()) {
                LogPlaybackResult("Load a game before using playback.", true);
                return false;
            }
            const auto* tasks = SKSE::GetTaskInterface();
            if (!tasks) {
                LogPlaybackResult("SKSE task interface is unavailable.", true);
                return false;
            }
            tasks->AddTask([queued_session_id, action = std::move(action)] {
                const std::scoped_lock lock(playback_state_mutex);
                if (queued_session_id == session_id.load() && ready.load()) {
                    action();
                    PublishView();
                } else {
                    SKSE::log::debug("Playback task discarded: queuedSession={} currentSession={} ready={}", queued_session_id, session_id.load(), ready.load());
                }
            });
            return true;
        }

        // A sink is a listener Skyrim calls for graph events. Register it before a prepared
        // start. Keep the object alive for the process because graph sources retain its pointer.
        class CompletionSink final : public RE::BSTEventSink<RE::BSAnimationGraphEvent>
        {
            RE::BSEventNotifyControl ProcessEvent(const RE::BSAnimationGraphEvent* event,
                RE::BSTEventSource<RE::BSAnimationGraphEvent>* source) override
            {
                // Skyrim can report completion on a worker or during NotifyAnimationGraph.
                if (event && event->holder && event->tag == "IdleStop") {
                    const std::lock_guard lock(completion_mutex);
                    if (const auto found = completions.find(event->holder->GetFormID());
                        found != completions.end() && found->second.source == source) {
                        found->second.when = Clock::now();
                    }
                }
                return RE::BSEventNotifyControl::kContinue;
            }
        } completion_sink;

        bool HasAnimationGraph(RE::Actor* actor)
        {
            RE::BSAnimationGraphManagerPtr manager;
            actor->GetAnimationGraphManager(manager);
            return manager && !manager->graphs.empty();
        }

        bool SubscribeCompletion(ActorPlayback& slot, RE::Actor* actor)
        {
            RE::BSAnimationGraphManagerPtr manager;
            actor->GetAnimationGraphManager(manager);
            if (!manager) return false;
            for (const auto& graph : manager->graphs) {
                if (!graph || graph->holder != actor || graph->rootNode != slot.playing->root.get()) continue;
                auto* source = graph->GetEventSource<RE::BSAnimationGraphEvent>();
                {
                    const std::lock_guard lock(completion_mutex);
                    auto& completion = completions.at(slot.playing->owner);
                    if (completion.source == source) return true;
                    completion.source = source;
                }
                source->AddEventSink(&completion_sink);
                return true;
            }
            return false;
        }

        HeldState CurrentHeldState(ActorPlayback& slot, RE::Actor* actor)
        {
            auto& playback = slot.playing;
            if (!OwnsGraph(slot, actor) || playback->phase == Phase::PreparingNpc ||
                playback->phase == Phase::WaitingForWeapon || playback->phase == Phase::Preparing) {
                return {};
            }
            HeldState current{playback->options.state_scope, playback->state, {}};
            if (playback->phase == Phase::Sequence && playback->step_started) {
                current.entering = EnteringState{playback->steps[playback->step_index], playback->elapsed,
                    playback->step_index + 1 == playback->steps.size()};
            }
            return current;
        }

        StateSequence PlanSoloPlayback(ActorPlayback& slot, RE::Actor* actor, const std::string& event,
            const PlaybackOptions& options)
        {
            auto& playback = slot.playing;
            const bool direct = !options.clip.empty();
            const bool same_backend = playback && direct == playback->Direct();
            return PlanStateSequence(direct ? options.clip : event, options,
                same_backend ? CurrentHeldState(slot, actor) : HeldState{});
        }

        void RejectAction(ActorPlayback& slot, RE::Actor* actor, const std::string& event)
        {
            auto& playback = slot.playing;
            ResetGraphRate(slot.view.target);
            // A failed page-turn/rise must not throw away a reading/hovering state already reached.
            // Keep the parent pose, but stop retrying the rejected action or repeating its event.
            if (!playback->state.empty()) {
                ReleaseFace(playback->face, actor, slot.IsPlayer());
                playback->phase = Phase::Playing;
                playback->options.mode = PlaybackMode::Loop;
                playback->options.state = playback->state;
                playback->options.duration_seconds = playback->options.repeat_interval_seconds = 0.0;
                playback->elapsed = 0.0;
                PublishStatus(slot);
                ReportPlayback(slot, "Action rejected: " + event + ". Current state kept.", true);
            } else {
                const bool native_idle = playback->native_idle_started;
                const auto feedback = playback->feedback;
                const bool reset = slot.IsPlayer() || playback->graph_started;
                ForgetPlayback(slot);
                if (reset) ResetGraph(slot, actor, native_idle);
                PublishCommandResult(slot, "Animation rejected: " + event, true, feedback);
            }
        }

        RE::TESIdleForm* FindNativeIdle(const IdleForm& reference, const std::string& event)
        {
            auto* data = RE::TESDataHandler::GetSingleton();
            auto* idle = data ? data->LookupForm<RE::TESIdleForm>(reference.id, reference.plugin) : nullptr;
            return idle && idle->animEventName == RE::BSFixedString(event) ? idle : nullptr;
        }

        bool SendMainEvent(ActorPlayback& slot, RE::Actor* actor)
        {
            auto& playback = slot.playing;
            const auto& reference = playback->options.idle_form;
            if (!reference) {
                const bool accepted = actor->NotifyAnimationGraph(RE::BSFixedString(playback->event));
                SKSE::log::debug("Graph event: request={} event={} accepted={}", playback->request, playback->event, accepted);
                return accepted;
            }
            auto* idle = FindNativeIdle(*reference, playback->event);
            auto* process = actor->GetActorRuntimeData().currentProcess;
            // The IDLE record selects engine action context. Sending only its ENAM string
            // can fail even when that event and its clip both exist in the behavior graph.
            if (!idle || !process) {
                SKSE::log::warn("Native idle unavailable or event mismatch: {}|{:08X} event={}",
                    reference->plugin, reference->id, playback->event);
                return false;
            }
            const bool accepted = process->PlayIdle(actor, idle, nullptr);
            playback->native_idle_started |= accepted;
            SKSE::log::info("Native idle start: {}|{:08X} event={} accepted={}",
                reference->plugin, reference->id, playback->event, accepted);
            return accepted;
        }

        bool DialogueOpen()
        {
            auto* ui = RE::UI::GetSingleton();
            return ui && ui->IsMenuOpen("Dialogue Menu");
        }

        float FaceIntensity()
        {
            return static_cast<float>(FacePlaybackIntensity()) / 100.0F;
        }

        void StartPlaybackFace(ActorPlayback& slot, RE::Actor* actor)
        {
            auto& playback = slot.playing;
            if (playback->face.Active() || !OwnsGraph(slot, actor) ||
                (slot.IsPlayer() && (DialogueOpen() || GetPoseEditorState() != PoseEditorState::Closed))) return;
            if (slot.IsPlayer() && deferred_face.Active()) ReleaseDeferredFace(RE::PlayerCharacter::GetSingleton());
            const auto settings = GetFaceOverrideSettings();
            const auto custom = CustomExpressionPresets();
            const auto* preset = settings->enabled ? FindExpressionPreset(*custom, settings->preset) : nullptr;
            const auto* face = preset ? &preset->pose : playback->options.face ? &*playback->options.face : nullptr;
            if (face) playback->face.Start(*actor, *face, FaceIntensity());
        }

        void UpdateOwnedFace(FacePlayback& face, RE::Actor& actor, bool is_player = true)
        {
            const auto editor = is_player ? GetPoseEditorState() : PoseEditorState::Closed;
            if (editor == PoseEditorState::EditingFace) return;
            face.Update(actor, editor == PoseEditorState::Holding ? face.AppliedIntensity() : FaceIntensity());
        }

        void TickDeferredFace()
        {
            if (!deferred_face.Active()) return;
            auto* player = RE::PlayerCharacter::GetSingleton();
            const auto editor = GetPoseEditorState();
            if (editor == PoseEditorState::Closed || deferred_face_session != session_id.load() ||
                !ready.load() || !player || !player->Is3DLoaded() || player->IsDead() || DialogueOpen()) {
                ReleaseDeferredFace(player);
            } else if (editor == PoseEditorState::Holding) {
                deferred_face.Update(*player, deferred_face.AppliedIntensity());
                if (!deferred_face.Active()) ReleaseDeferredFace(player);
            }
        }

        void StopFacePreview(RE::Actor* player)
        {
            if (!face_preview) return;
            if (face_preview->session == session_id.load()) ReleaseFace(face_preview->face, player);
            face_preview.reset();
            face_preview_active.store(false);
        }

        void TickFacePreview()
        {
            if (!face_preview) return;
            auto* player = RE::PlayerCharacter::GetSingleton();
            const auto intensity = FaceIntensity();
            if (face_preview->session != session_id.load() || !ready.load() || !player || !player->Is3DLoaded() ||
                player->IsDead() || DialogueOpen() || intensity == 0.0F || Clock::now() >= face_preview->ends) {
                StopFacePreview(player);
                return;
            }
            UpdateOwnedFace(face_preview->face, *player);
            if (!face_preview->face.Active()) StopFacePreview(player);
        }

        std::filesystem::path GameDataDirectory()
        {
            return std::filesystem::path(REL::Module::get().filePath().data()).parent_path() / L"Data";
        }

        std::expected<PoseClip, std::string> LoadDirectClip(const std::string& scope, const std::string& id)
        {
            const auto file = ClipPath(scope, id);
            std::ifstream input(GameDataDirectory() / file, std::ios::binary);
            if (!input) return std::unexpected("Missing or unreadable Data/" + file + ".");
            auto clip = ReadPoseClip(input);
            if (!clip) return std::unexpected("Data/" + file + ": " + clip.error() + ".");
            return clip;
        }

        std::string CannotPlayDirect(RE::Actor& actor, bool leaving_furniture = false)
        {
            if (!DirectPoseAvailable()) return "Direct playback is unavailable on this Skyrim runtime.";
            if (&actor == RE::PlayerCharacter::GetSingleton() && GetPoseEditorState() != PoseEditorState::Closed) return "Close the pose editor before playing a direct clip.";
            const auto state = actor.AsActorState()->GetSitSleepState();
            const bool furniture = static_cast<bool>(actor.GetOccupiedFurniture());
            if (actor.IsInCombat() || (!leaving_furniture && (furniture || state != RE::SIT_SLEEP_STATE::kNormal))) {
                SKSE::log::warn("Direct pose unavailable: combat={} furniture={} sit_sleep={}",
                    actor.IsInCombat(), furniture, static_cast<unsigned>(state));
                return "Stand outside combat and furniture before playing a direct clip.";
            }
            return {};
        }

        void TryStep(ActorPlayback& slot, RE::Actor* actor)
        {
            auto& playback = slot.playing;
            const auto& step = playback->steps[playback->step_index];
            const bool main = playback->step_index + 1 == playback->steps.size();
            const bool direct = playback->Direct();
            const bool reverse = main && !playback->paired_start && step.seconds == 0.0 &&
                playback->options.requires_state.empty() && AnimationRate(slot) < 0.0F;
            double initial_sample = 0.0;
            if (direct) {
                const auto& clip = playback->direct_clips[playback->step_index];
                if (reverse && playback->options.mode == PlaybackMode::Once) {
                    initial_sample = std::min(DirectDuration(*playback, clip), static_cast<double>(clip.seconds));
                }
                if (!StartDirectPose(*actor, clip, initial_sample)) {
                    const auto feedback = playback->feedback;
                    ForgetPlayback(slot);
                    PublishCommandResult(slot, "The actor's skeleton could not start the direct clip.", true, feedback);
                    return;
                }
            }
            ResetGraphRate(slot.view.target);
            playback->graph_start_reversed = !direct && reverse;
            playback->rate_support = playback->paired_start ? AnimationRateSupport::Paired : AnimationRateSupport::Available;
            if (!direct && (!SubscribeCompletion(slot, actor) || !(main ? SendMainEvent(slot, actor) :
                actor->NotifyAnimationGraph(RE::BSFixedString(step.event))))) {
                const bool stateful = !playback->options.state.empty() || !playback->options.requires_state.empty() ||
                    !playback->options.setup.empty();
                if (!stateful) {
                    const auto event = step.event;
                    RejectAction(slot, actor, event);
                } else {
                    // Native state transitions can accept the follow-up shortly after its timer.
                    // Retry rejected stateful events every 250 ms for at most four seconds.
                    if (playback->elapsed == 0.0) {
                        ReportPlayback(slot, "Waiting for the animation state...");
                    }
                    playback->retry_wait = 0.0;
                }
                return;
            }
            // Graph events, PlayIdle forms and direct clips all reach this point
            // after Skyrim accepts the step. Rejected attempts open no window.
            if (slot.IsPlayer()) playback_window.Open(PlayerHubAPI::Get());
            playback->graph_started |= !direct;
            SKSE::log::debug("Playback step accepted: request={} step={} event={} main={} waitSeconds={} elapsedBeforeAcceptance={}",
                playback->request, playback->step_index, step.event, main, step.seconds, playback->elapsed);
            playback->step_started = true;
            playback->elapsed = playback->retry_wait = 0.0;
            playback->clip_elapsed = initial_sample;
            playback->previous_tick = Clock::now();
            // A loop's face starts with its first accepted setup or entry step.
            if (main || (playback->options.mode == PlaybackMode::Loop && playback->step_index == 0)) {
                if (slot.IsPlayer()) StopFacePreview(RE::PlayerCharacter::GetSingleton());
                StartPlaybackFace(slot, actor);
            }
            if (main) {
                playback->started = playback->previous_tick;
                if (step.seconds == 0.0) {
                    playback->state = playback->options.state;
                    playback->phase = Phase::Playing;
                }
                ReportPlayback(slot, (playback->options.mode == PlaybackMode::Loop ? "Looping " : "Started ") + playback->name + ".");
            } else {
                ReportPlayback(slot, "Entering " + (step.state_after.empty() ? playback->name : step.state_after) + "...");
            }
            PublishStatus(slot);
        }

        void PrepareAfterSheathing(ActorPlayback& slot, RE::Actor* actor)
        {
            auto& playback = slot.playing;
            if (slot.IsPlayer() && !playback->stance_requested && StanceReady(*actor, true)) {
                actor->DrawWeaponMagicHands(false);
                playback->stance_requested = true;
            }
            if (StanceReady(*actor, false)) {
                if (slot.IsPlayer() && !playback->Direct()) ResetGraph(slot, actor);
                playback->phase = Phase::Preparing;
                playback->elapsed = 0.0;
                ReportPlayback(slot, "Preparing " + playback->name + "...");
                PublishStatus(slot);
            }
        }

        // Both solo and paired playback use the same furniture exit and AI package.
        std::expected<bool, const char*> PrepareNpcForPlayback(Playback& playback, RE::Actor& actor, double delta)
        {
            if (actor.IsOnMount() || actor.AsActorState()->IsSwimming()) {
                return std::unexpected("The NPC is mounted or swimming.");
            }
            const bool furniture = InFurniture(actor);
            if (playback.phase != Phase::PreparingNpc && furniture) {
                LogNpcAction(actor, "entered furniture");
                return std::unexpected("The NPC returned to furniture.");
            }
            const auto* package = playback.phase == Phase::PreparingNpc ? actor.GetCurrentPackage() : nullptr;
            const bool getting_up = package && package->packData.packType == RE::PACKAGE_TYPE::kGetUpFromChairBed;
            if (furniture || getting_up) {
                const auto sit = actor.AsActorState()->GetSitSleepState();
                const bool can_leave = sit == RE::SIT_SLEEP_STATE::kIsSitting ||
                    sit == RE::SIT_SLEEP_STATE::kIsSleeping || (sit == RE::SIT_SLEEP_STATE::kNormal && playback.elapsed >= 0.4);
                if (!getting_up && !InterruptPackage(actor) && !playback.requested_furniture_exit && can_leave) {
                    playback.requested_furniture_exit = true;
                    SKSE::log::debug("NPC emote requested furniture exit: actor={:08X} sitSleepState={}",
                        actor.GetFormID(), static_cast<unsigned>(sit));
                    actor.InitiateGetUpPackage();
                }
                if (playback.elapsed < 6.0) return false;
                LogNpcAction(actor, "furniture timeout");
                return std::unexpected("The NPC did not finish leaving furniture.");
            }
            const auto held = KeepNpcPackage(playback, actor, delta);
            if (!held || !*held) return held;
            playback.npc_conversation.Hold(actor);
            if (playback.phase == Phase::PreparingNpc) {
                playback.phase = Phase::WaitingForWeapon;
                playback.elapsed = 0.0;
            }
            // Graph idles can draw props during their own entry.
            if (!playback.Direct() && (playback.phase == Phase::Sequence || playback.phase == Phase::Playing)) return true;
            return PrepareWeaponStance(playback, actor, delta);
        }

        void PrepareSoloNpc(ActorPlayback& slot, RE::Actor& actor, const RE::Actor& player, double delta)
        {
            auto& playback = *slot.playing;
            playback.elapsed += delta;
            const auto prepared = PrepareNpcForPlayback(playback, actor, delta);
            if (!prepared) {
                const auto feedback = playback.feedback;
                ForgetPlayback(slot);
                PublishCommandResult(slot, prepared.error(), true, feedback);
                return;
            }
            if (!*prepared) return;
            PlaceNpcInFrontOfPlayer(actor, player);
            playback.anchor = actor.GetPosition();
            HoldPlaybackMovement(playback, actor);
            PrepareAfterSheathing(slot, &actor);
        }

        bool KnockDownInPlace(RE::Actor& actor)
        {
            auto* process = actor.GetActorRuntimeData().currentProcess;
            if (!process || !actor.GetCharController()) return false;
            // Give Havok a direction and a negligible positive impulse for the normal get-up sequence.
            const auto origin = actor.GetPosition() + RE::NiPoint3{0.0F, 0.0F, 1.0F};
            process->KnockExplosion(&actor, origin, std::numeric_limits<float>::min());
            return true;
        }

        void FinishDirectPlayback(ActorPlayback& slot, RE::Actor& player, double seconds, Clock::time_point now)
        {
            auto& playback = slot.playing;
            using namespace std::chrono_literals;
            const auto name = playback->name;
            const auto feedback = playback->feedback;
            const bool receiver = playback->staged_pair &&
                playback->staged_pair->kind == Pairing::Part::FinisherReceiver;
            const auto partner = receiver ? playback->paired_partner.get() : RE::NiPointer<RE::Actor>{};
            // A delayed early pose can look recent after the performer has dropped out.
            // Require motion well into the final part of the clip.
            const auto minimum_phase = seconds * .55;
            const bool can_knock_down = partner && playback->clip_elapsed <= seconds + 0.25 &&
                PairedPartnerHasProgress(*partner, now - 650ms, minimum_phase);
            ForgetPlayback(slot);
            const bool knocked_down = can_knock_down && KnockDownInPlace(player);
            PublishCommandResult(slot, "Finished " + name + (receiver && !knocked_down ? " without knockdown." : "."), false, feedback);
        }

        bool UpdatePairedPeer(ActorPlayback& slot, RE::Actor& player, Clock::time_point now, double sample)
        {
            auto& playback = slot.playing;
            using namespace std::chrono_literals;
            auto partner = playback->paired_partner.get();
            const auto& staged = playback->staged_pair;
            if (!partner || !partner->Is3DLoaded() || partner->IsDead() || partner->IsInRagdollState() ||
                partner->GetParentCell() != player.GetParentCell() ||
                (partner->GetPosition() - playback->paired_partner_origin).SqrLength() > 24.0F * 24.0F ||
                !UpdatePairedPartnerPose(*partner, sample, playback->paired_plane_z)) return false;
            if (!staged) return (partner->GetPosition() - player.GetPosition()).SqrLength() <= 600.0F * 600.0F;
            // Direct poses move bones while the actor references stay on their stage marks.
            if ((player.GetPosition() - staged->player_origin).SqrLength() > 12.0F * 12.0F || player.IsInWater() ||
                player.AsActorState()->IsSneaking() ||
                player.AsActorState()->GetKnockState() != RE::KNOCK_STATE_ENUM::kNormal) return false;
            // Let the remote graph and PlayerHub deliver their first samples before evaluating motion.
            return now < *playback->paired_start + 1500ms || PairedPartnerHasProgress(*partner, now - 1000ms);
        }

        void EndLocalPair(ActorPlayback& slot, const std::string& result, bool error = false)
        {
            const auto pair = slot.playing->local_pair;
            for (const auto target : {pair->first, pair->second}) {
                auto* member = FindSlot(target);
                if (!member || !member->playing || member->playing->local_pair != pair) continue;
                ForgetPlayback(*member);
                PublishCommandResult(*member, result, error);
            }
        }

        void StopOwnedPlayback(ActorPlayback& slot, RE::Actor* actor, bool manual = false)
        {
            auto& playback = slot.playing;
            if (!playback) return;
            if (playback->local_pair) {
                EndLocalPair(slot, "Paired emote stopped.");
                return;
            }
            const auto feedback = manual ? Feedback::Menu : playback->feedback;
            const bool direct = playback->Direct();
            const bool waiting = playback->phase == Phase::WaitingForWeapon;
            const bool preparing_npc = playback->phase == Phase::PreparingNpc;
            const bool native_idle = playback->native_idle_started;
            const auto* state = actor ? actor->AsActorState() : nullptr;
            const bool reset = OwnsGraph(slot, actor) && !waiting && !preparing_npc && !direct && state &&
                (slot.IsPlayer() || (playback->graph_started && !NpcBusy(*actor))) &&
                !actor->IsDead() && !actor->IsInKillMove() && !actor->IsInRagdollState() && !state->IsStaggered();
            ForgetPlayback(slot);
            const bool accepted = reset && ResetGraph(slot, actor, native_idle);
            if (!manual) PublishCommandResult(slot, "Emote interrupted.", false, feedback);
            else if (preparing_npc) PublishCommandResult(slot, "Pending NPC emote canceled.");
            else if (waiting) PublishCommandResult(slot, "Pending emote canceled. Weapon transition left to Skyrim.");
            else if (direct || !reset) PublishCommandResult(slot, "Animation stopped.");
            else PublishCommandResult(slot, accepted ? "Stop events sent." : "Animation graph rejected stop events.", !accepted);
        }

        void InterruptSlot(ActorPlayback& slot, RE::Actor* actor)
        {
            IssueRequest(slot.view.target);
            if (slot.IsPlayer()) StopFacePreview(actor);
            StopOwnedPlayback(slot, actor);
        }

        bool PlaybackPaused()
        {
            auto* ui = RE::UI::GetSingleton();
            const auto* main = RE::Main::GetSingleton();
            return (ui && ui->GameIsPaused()) || (main && main->GetRuntimeData().freezeTime);
        }

        std::string CannotPrepareLocalPair(RE::Actor* actor, const RE::PlayerCharacter& player)
        {
            if (auto reason = CannotStart(actor, true); !reason.empty()) return reason;
            const bool npc = actor != &player;
            if (npc && (!IsNearbyNpc(*actor, player) || !CanTakeOverNpc(*actor))) {
                return "The NPC is no longer available for playback.";
            }
            return CannotPlayDirect(*actor, npc);
        }

        std::expected<bool, const char*> PreparePairMember(ActorPlayback& slot, RE::Actor& actor, double delta)
        {
            auto& playback = *slot.playing;
            if (slot.IsPlayer()) {
                if (!StanceReady(actor, playback.paired_drawn)) {
                    return std::unexpected("Your character changed weapon stance during preparation.");
                }
                return true;
            }
            playback.elapsed += delta;
            const auto prepared = PrepareNpcForPlayback(playback, actor, delta);
            if (!prepared) return prepared;
            // Give pending native requests a chance to settle before aligning either actor.
            if (!*prepared && playback.phase == Phase::WaitingForWeapon) playback.elapsed = 0.0;
            return *prepared && playback.elapsed >= 0.2;
        }

        void StartLocalPairPoses(ActorPlayback& first_slot, RE::Actor& first, ActorPlayback& second_slot,
            RE::Actor& second, const RE::PlayerCharacter& player)
        {
            auto& a = *first_slot.playing;
            auto& b = *second_slot.playing;
            const auto& first_clip = a.direct_clips.front();
            const auto& second_clip = b.direct_clips.front();
            if (!StartDirectPose(first, first_clip, 0.0, true) || !StartDirectPose(second, second_clip, 0.0, true)) {
                EndLocalPair(first_slot, "Could not start both paired poses.", true);
                return;
            }
            auto& pair = *a.local_pair;
            const auto [first_mark, second_mark] = pair.placement(player);
            const auto place = [](ActorPlayback& slot, RE::Actor& actor, const LocalPairMark& mark) {
                if (slot.IsPlayer()) return;
                actor.SetPosition(mark.position, true);
                actor.SetHeading(mark.heading);
            };
            const LocalPairMark first_before{first.GetPosition(), first.GetAngleZ()};
            const LocalPairMark second_before{second.GetPosition(), second.GetAngleZ()};
            a.pair_collision.Hold(first, first_slot.IsPlayer());
            b.pair_collision.Hold(second, second_slot.IsPlayer());
            SKSE::log::debug("Local pair collision: first={:08X} controller={} second={:08X} controller={} playerSetting={}",
                first.GetFormID(), a.pair_collision.controller.get() != nullptr,
                second.GetFormID(), b.pair_collision.controller.get() != nullptr,
                a.pair_collision.player_collision || b.pair_collision.player_collision);
            place(first_slot, first, first_mark);
            place(second_slot, second, second_mark);
            a.anchor = first_mark.position;
            b.anchor = second_mark.position;
            a.anchor.z = b.anchor.z = first_slot.IsPlayer() || second_slot.IsPlayer() ? player.GetPosition().z : first.GetPosition().z;
            const bool loop = a.options.mode == PlaybackMode::Loop;
            if (!UpdateLocalPairPoses(first, first_clip, second, second_clip, 0.0, loop, a.anchor, b.anchor)) {
                place(first_slot, first, first_before);
                place(second_slot, second, second_before);
                EndLocalPair(first_slot, "Could not start both paired poses.", true);
                return;
            }
            pair.placement = {};
            pair.elapsed = 0.0;
            pair.previous_tick = Clock::now();
            const auto start_role = [](ActorPlayback& slot, RE::Actor& actor) {
                auto& playback = *slot.playing;
                if (!slot.IsPlayer()) HoldPlaybackMovement(playback, actor);
                playback.phase = Phase::Playing;
                playback.step_started = true;
                StartPlaybackFace(slot, &actor);
                PublishStatus(slot);
                ReportPlayback(slot, "Started " + playback.name + ".");
            };
            start_role(first_slot, first);
            start_role(second_slot, second);
        }

        void TickLocalPair(ActorPlayback& slot)
        {
            auto& a = *slot.playing;
            auto& pair = *a.local_pair;
            if (slot.view.target != pair.first) return;
            auto* other = FindSlot(pair.second);
            const auto first = slot.Resolve();
            const auto second = other ? other->Resolve() : RE::NiPointer<RE::Actor>{};
            const auto* player = RE::PlayerCharacter::GetSingleton();
            const auto now = Clock::now();
            const auto delta = std::clamp(std::chrono::duration<double>(now - pair.previous_tick).count(), 0.0, 0.25);
            pair.previous_tick = now;
            if (PlaybackPaused()) return;
            if (!player || !other || !other->playing || other->playing->local_pair.get() != &pair ||
                !OwnsGraph(slot, first.get()) || !OwnsGraph(*other, second.get()) ||
                ((slot.IsPlayer() || other->IsPlayer()) && PlayerMovementRequested())) {
                EndLocalPair(slot, "Paired emote interrupted.");
                return;
            }
            auto reason = CannotPrepareLocalPair(first.get(), *player);
            if (reason.empty()) reason = CannotPrepareLocalPair(second.get(), *player);
            if (!reason.empty()) {
                EndLocalPair(slot, reason, true);
                return;
            }
            if (a.phase != Phase::Playing) {
                if (!CurrentRequest(pair.first, a.request, pair.second)) {
                    EndLocalPair(slot, "Paired emote canceled.");
                    return;
                }
                const auto first_ready = PreparePairMember(slot, *first, delta);
                if (!first_ready) {
                    EndLocalPair(slot, first_ready.error(), true);
                    return;
                }
                const auto second_ready = PreparePairMember(*other, *second, delta);
                if (!second_ready) {
                    EndLocalPair(slot, second_ready.error(), true);
                } else if (*first_ready && *second_ready) {
                    StartLocalPairPoses(slot, *first, *other, *second, *player);
                }
                return;
            }
            auto& b = *other->playing;
            const auto valid = [delta](ActorPlayback& member, RE::Actor* actor, const RE::NiPoint3& partner) {
                auto& playback = *member.playing;
                if (member.IsPlayer()) {
                    if (!StanceReady(*actor, playback.paired_drawn)) {
                        SKSE::log::debug("Local pair player changed weapon stance");
                        return false;
                    }
                } else if (!PrepareNpcForPlayback(playback, *actor, delta).has_value()) {
                    // A pending correction keeps both poses on the same clock. Only errors end the pair.
                    return false;
                }
                playback.pair_collision.Hold(*actor, member.IsPlayer());
                const auto apart = playback.anchor - partner;
                const auto offset = actor->GetPosition() - playback.anchor;
                if (WithinPairMark(offset.x, offset.y, apart.x, apart.y)) return true;
                SKSE::log::debug("Local pair actor moved horizontally: actor={:08X} offset=({}, {}) apart=({}, {})",
                    actor->GetFormID(), offset.x, offset.y, apart.x, apart.y);
                return false;
            };
            if (!valid(slot, first.get(), b.anchor) || !valid(*other, second.get(), a.anchor)) {
                EndLocalPair(slot, "Paired emote interrupted.");
                return;
            }
            const auto& first_clip = a.direct_clips.front();
            const auto& second_clip = b.direct_clips.front();
            const bool loop = a.options.mode == PlaybackMode::Loop;
            pair.elapsed += delta;
            if (!loop && pair.elapsed >= std::max(DirectDuration(a, first_clip), DirectDuration(b, second_clip))) {
                EndLocalPair(slot, "Finished " + a.name + ".");
                return;
            }
            if (!UpdateLocalPairPoses(*first, first_clip, *second, second_clip, pair.elapsed, loop, a.anchor, b.anchor)) {
                EndLocalPair(slot, "Paired emote lost an actor's skeleton.", true);
                return;
            }
            if (a.face.Active()) UpdateOwnedFace(a.face, *first, slot.IsPlayer());
            if (b.face.Active()) UpdateOwnedFace(b.face, *second, other->IsPlayer());
        }

        void TickPlayback(ActorPlayback& slot)
        {
            auto& playback = slot.playing;
            if (!playback) {
                return;
            }
            if (playback->local_pair) {
                TickLocalPair(slot);
                return;
            }
            const auto resolved = slot.Resolve();
            auto* actor = resolved.get();
            if (!OwnsGraph(slot, actor)) {
                // Never send old cleanup events into a newly loaded save or rebuilt model.
                ForgetPlayback(slot);
                return;
            }
            const auto feedback = playback->feedback;
            if (playback->face.Active()) {
                if (slot.IsPlayer() && DialogueOpen()) playback->face.Release(actor);
                else if (!slot.IsPlayer() || !face_preview) UpdateOwnedFace(playback->face, *actor, slot.IsPlayer());
            }
            const auto now = Clock::now();
            // Bound timer advancement after a stalled frame instead of skipping whole animation phases.
            const auto delta = std::clamp(std::chrono::duration<double>(now - playback->previous_tick).count(), 0.0, 0.25);
            playback->previous_tick = now;
            // tfc 1 freezes the actor without necessarily opening a paused menu.
            // Keep the current phase and refresh previous_tick so resuming cannot
            // expire an emote or skip its entry while the engine is frozen.
            const auto* camera = RE::PlayerCamera::GetSingleton();
            const bool free_camera = camera && camera->IsInFreeCameraMode();
            const bool paused = PlaybackPaused();
            if (playback->free_camera != free_camera || playback->clock_paused != paused) {
                SKSE::log::debug("Playback camera/clock: request={} freeCamera={} paused={}",
                    playback->request, free_camera, paused);
                playback->free_camera = free_camera;
                playback->clock_paused = paused;
            }
            const bool direct = playback->Direct();
            if (paused || (direct && slot.IsPlayer() && GetPoseEditorState() != PoseEditorState::Closed)) {
                if (playback->staged_pair) InterruptSlot(slot, actor);
                return;
            }
            const auto* local = RE::PlayerCharacter::GetSingleton();
            if (!slot.IsPlayer()) {
                if (!local || !IsNearbyNpc(*actor, *local) || !CanTakeOverNpc(*actor)) {
                    SKSE::log::debug("NPC emote lost eligibility: actor={:08X} combat={} scene={} aiEnabled={}",
                        actor->GetFormID(), actor->IsInCombat(), actor->GetCurrentScene() != nullptr, actor->IsAIEnabled());
                    InterruptSlot(slot, actor);
                    return;
                }
            }
            const auto* state = actor->AsActorState();
            if (actor->IsDead() || actor->IsInKillMove() || actor->IsInRagdollState() ||
                (state && state->IsStaggered())) {
                // The game owns these transitions. Do not force its graph back to standing.
                ForgetPlayback(slot);
                PublishCommandResult(slot, "Emote interrupted.", false, feedback);
                return;
            }
            if (!slot.IsPlayer()) {
                if (playback->phase == Phase::PreparingNpc || playback->phase == Phase::WaitingForWeapon) {
                    PrepareSoloNpc(slot, *actor, *local, delta);
                    return;
                }
                const auto prepared = PrepareNpcForPlayback(*playback, *actor, delta);
                if (!prepared) {
                    InterruptSlot(slot, actor);
                    return;
                }
                // Keep sampling an active pose during a short reaction, but never start one mid-transition.
                if (!*prepared && playback->phase == Phase::Preparing) {
                    playback->elapsed = 0.0;
                    return;
                }
            }
            // Free-camera controls move the camera. They must not cancel the actor's idle.
            // The active graph's Speed can miss first-person movement. Gameplay input
            // also catches held keys, a controller stick and auto-move in either view.
            // Authored walking emotes may move themselves, but user movement still cancels.
            if (slot.IsPlayer() && PlayerMovementRequested()) {
                InterruptSlot(slot, actor);
                return;
            }
            float speed = 0.0F;
            actor->GetGraphVariableFloat("Speed", speed);
            // Ignore small residual speeds while an idle settles. Authored walking gestures
            // may move themselves, but actual movement buttons still interrupt through Input.
            // Do not cancel on weapon state here. Native idles can draw a prop/weapon during
            // their own entry. Ready Weapon and attack inputs already interrupt through Input.
            const bool settling_after_alignment = playback->paired_start &&
                now - *playback->paired_start < std::chrono::milliseconds{350};
            // A held NPC can still have a pending locomotion request in its graph.
            // Release the pose if outside movement has actually displaced it.
            const bool preparing_npc = !slot.IsPlayer() && playback->phase == Phase::Preparing;
            const bool moved = !preparing_npc && (playback->movement_owner ?
                (actor->GetPosition() - playback->anchor).SqrLength() > 24.0F * 24.0F :
                (!slot.IsPlayer() || !free_camera) && !playback->options.allow_movement &&
                    !settling_after_alignment && speed > 5.0F);
            if (!state || state->IsSwimming() || actor->IsOnMount() || (slot.IsPlayer() && actor->IsInMidair()) || moved) {
                if (!slot.IsPlayer()) {
                    SKSE::log::debug("NPC emote lost footing: actor={:08X} midair={} moved={} speed={}",
                        actor->GetFormID(), actor->IsInMidair(), moved, speed);
                }
                InterruptSlot(slot, actor);
                return;
            }
            auto animation_delta = delta;
            const auto rate = AnimationRate(slot);
            GraphRate graph_rate;
            auto support = AnimationRateSupport::Available;
            if (direct) {
                if (playback->paired_start) support = AnimationRateSupport::Paired;
                else if (rate < 0.0F && !playback->ReverseAllowed()) support = AnimationRateSupport::ForwardOnly;
                if (actor->IsInCombat() || actor->GetOccupiedFurniture() ||
                    state->GetSitSleepState() != RE::SIT_SLEEP_STATE::kNormal ||
                    (slot.IsPlayer() && playback->phase != Phase::WaitingForWeapon &&
                        !StanceReady(*actor, playback->paired_drawn))) {
                    InterruptSlot(slot, actor);
                    return;
                }
                if (playback->step_started) {
                    const bool playing = playback->phase == Phase::Playing;
                    const auto& clip = playing && playback->direct_loop ?
                        *playback->direct_loop : playback->direct_clips[playback->step_index];
                    const bool main = playback->step_index + 1 == playback->steps.size();
                    const bool loop = main && playback->options.mode == PlaybackMode::Loop &&
                        (playing || !playback->direct_loop);
                    auto sample = playback->clip_elapsed;
                    auto direct_rate = 1.0F;
                    if (playback->paired_start) {
                        playback->paired_uplink_seconds = Pairing::AdjustLead(
                            playback->paired_uplink_seconds, PairedUplinkSeconds(), delta);
                        const auto elapsed = std::chrono::duration<double>(now - *playback->paired_start).count();
                        const auto time = Pairing::PlaybackTime(elapsed, playback->paired_uplink_seconds);
                        playback->clip_elapsed = time.elapsed;
                        sample = time.sample;
                    } else {
                        direct_rate = playback->ReverseAllowed() ? rate : std::abs(rate);
                        animation_delta *= std::abs(rate);
                        // A one-shot with a longer stop timer can hold its final pose.
                        // Reversing that pose should start moving on this tick.
                        if (!loop && direct_rate < 0.0F) sample = std::min(sample, static_cast<double>(clip.seconds));
                        sample += delta * direct_rate;
                        playback->clip_elapsed = sample;
                    }
                    if (!UpdateDirectPose(*actor, clip, sample, loop, playback->paired_plane_z)) {
                        InterruptSlot(slot, actor);
                        return;
                    }
                    if (playback->paired_partner && !UpdatePairedPeer(slot, *actor, now, sample)) {
                        if (playback->staged_pair) {
                            InterruptSlot(slot, actor);
                            return;
                        }
                        StopPairedPartnerPose();
                        playback->paired_partner = {};
                    }
                    if (playback->phase == Phase::Playing) {
                        if (playback->rate_support != support) {
                            playback->rate_support = support;
                            PublishStatus(slot);
                        }
                        const auto duration = DirectDuration(*playback, clip);
                        if (!loop && (direct_rate < 0.0F ? sample <= 0.0 : playback->clip_elapsed >= duration)) {
                            FinishDirectPlayback(slot, *actor, clip.seconds, now);
                        }
                        return;
                    }
                }
            } else if (playback->step_started) {
                graph_rate = UpdateGraphRate(slot.view.target, *actor, playback->steps[playback->step_index].event,
                    rate, playback->ReverseAllowed(), playback->graph_start_reversed);
                if (graph_rate.matched) playback->graph_start_reversed = false;
                if (rate != 1.0F && !graph_rate.matched) support = AnimationRateSupport::NoMatchingClip;
                else if (rate < 0.0F && !graph_rate.can_reverse) support = AnimationRateSupport::ForwardOnly;
                animation_delta *= graph_rate.multiplier;
            }
            if (playback->rate_support != support) {
                playback->rate_support = support;
                PublishStatus(slot);
            }
            playback->elapsed += animation_delta;

            bool finished = false;
            if (!direct) {
                const std::lock_guard lock(completion_mutex);
                const auto notice = completions.find(playback->owner);
                if (notice != completions.end() && notice->second.request == playback->request) {
                    const auto when = std::exchange(notice->second.when, {});
                    // Ignore reset and previous entry notifications.
                    finished = playback->phase == Phase::Playing &&
                        when >= playback->started + std::chrono::milliseconds(100);
                }
            }
            if (finished && playback->options.repeat_interval_seconds == 0.0) {
                // A stateful gesture can finish while its underlying body idle continues.
                ReleaseFace(playback->face, actor, slot.IsPlayer());
            }
            if (playback->phase == Phase::WaitingForWeapon) {
                if (playback->elapsed >= 4.0) {
                    ForgetPlayback(slot);
                    PublishCommandResult(slot, "Weapon transition did not finish. Emote cancelled.", true, feedback);
                } else PrepareAfterSheathing(slot, actor);
            } else if (playback->phase == Phase::Preparing) {
                // Keep Stop/Start separation after the weapon has fully sheathed.
                if (playback->elapsed >= 4.0) {
                    ForgetPlayback(slot);
                    PublishCommandResult(slot, "The actor did not become ready for the emote.", true, feedback);
                } else if (playback->elapsed >= 0.6 && state->GetWeaponState() == RE::WEAPON_STATE::kSheathed &&
                           (direct || SubscribeCompletion(slot, actor))) {
                    if (preparing_npc) playback->anchor = actor->GetPosition();
                    playback->phase = Phase::Sequence;
                    playback->elapsed = 0.0;
                    TryStep(slot, actor);
                }
            } else if (playback->phase == Phase::Sequence) {
                if (!playback->step_started) {
                    playback->retry_wait += delta;
                    if (playback->elapsed >= 4.0) {
                        const auto event = playback->steps[playback->step_index].event;
                        RejectAction(slot, actor, event);
                    } else if (playback->retry_wait >= 0.25) {
                        TryStep(slot, actor);
                    }
                } else if (playback->elapsed >= playback->steps[playback->step_index].seconds) {
                    const auto& step = playback->steps[playback->step_index];
                    if (!step.state_after.empty()) {
                        playback->state = step.state_after;
                    }
                    playback->elapsed = 0.0;
                    if (playback->step_index + 1 == playback->steps.size()) {
                        if (playback->direct_loop) {
                            if (!StartDirectPose(*actor, *playback->direct_loop)) {
                                ForgetPlayback(slot);
                                PublishCommandResult(slot, "The actor's skeleton could not start the loop clip.", true, feedback);
                                return;
                            }
                            playback->clip_elapsed = 0.0;
                        }
                        playback->phase = Phase::Playing;
                        PublishStatus(slot);
                    } else {
                        ++playback->step_index;
                        playback->step_started = false;
                        TryStep(slot, actor);
                    }
                }
            } else if (finished && playback->options.repeat_interval_seconds == 0.0 && playback->options.state.empty()) {
                // Native completion already returned the actor to normal. Another reset causes a seam.
                // Named states survive their gesture's IdleStop, such as returning to reading after a page turn.
                // Anonymous graph loops end here. Timed repeats expect IdleStop at each cycle.
                const auto name = playback->name;
                ForgetPlayback(slot);
                PublishCommandResult(slot, "Finished " + name + ".", false, feedback);
            } else if (playback->options.repeat_interval_seconds == 0.0 &&
                       ((graph_rate.finished && playback->options.mode == PlaybackMode::Once) ||
                       (!graph_rate.reversed && playback->options.duration_seconds > 0.0 &&
                       playback->elapsed >= playback->options.duration_seconds))) {
                const auto name = playback->name;
                const bool native_idle = playback->native_idle_started;
                ForgetPlayback(slot);
                ResetGraph(slot, actor, native_idle);
                PublishCommandResult(slot, "Finished " + name + ".", false, feedback);
            } else if (playback->options.repeat_interval_seconds > 0.0 &&
                       (graph_rate.finished || (!graph_rate.reversed &&
                       playback->elapsed >= playback->options.repeat_interval_seconds))) {
                // Repeat only authored native one-shots. True graph loops receive one start.
                // Send at most once per update so a pause/stall cannot produce a catch-up burst.
                playback->elapsed = 0.0;
                ResetGraphRate(slot.view.target);
                playback->graph_start_reversed = rate < 0.0F;
                if (!SendMainEvent(slot, actor)) {
                    const auto event = playback->event;
                    RejectAction(slot, actor, event);
                }
            }
        }
    }

    unsigned FacePlaybackIntensity()
    {
        return face_playback_intensity.load();
    }

    void SetAnimationRate(ActorTarget target, int tenths)
    {
        const auto rate = tenths < 0 ? std::clamp(tenths, -MaxAnimationRate, -MinAnimationRate) :
            std::clamp(tenths, MinAnimationRate, MaxAnimationRate);
        QueueTask([target, rate] {
            if (auto* slot = FindSlot(target); slot && slot->view.animation_rate != rate) {
                slot->view.animation_rate = rate;
                view_dirty = true;
            }
        });
    }

    void SetFacePlaybackIntensity(unsigned percent)
    {
        percent = std::min(percent, MaxFacePlaybackIntensity);
        if (face_playback_intensity.exchange(percent) != percent) QueuePlaybackUpdate();
    }

    bool FacePreviewActive()
    {
        return face_preview_active.load();
    }

    bool PlaybackOwnsPose()
    {
        return player_active.load() || FacePreviewActive() || deferred_face_active.load();
    }

    void QueueFacePreview(FacePose pose)
    {
        QueueTask([pose = std::move(pose)] {
            const auto intensity = FaceIntensity();
            if (intensity == 0.0F) return;
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player || !player->Is3DLoaded() || player->IsDead() || DialogueOpen()) {
                PublishCommandResult(player_slot, "Load a living player outside dialogue to test an expression.", true);
                return;
            }
            if (GetPoseEditorState() != PoseEditorState::Closed) {
                PublishCommandResult(player_slot, "Close the pose editor before testing an expression.", true);
                return;
            }
            if (deferred_face.Active()) ReleaseDeferredFace(player);
            StopFacePreview(player);
            // Suspend the emote face without discarding it. If the emote is still
            // playing after the preview, the next playback tick can resume it.
            if (OwnsGraph(player_slot, player) && player_slot.playing->face.Active()) {
                player_slot.playing->face.Update(*player, 0.0F);
            }
            auto& preview = face_preview.emplace(FacePreview{{}, Clock::now() + std::chrono::seconds(5), session_id.load()});
            preview.face.Start(*player, pose, intensity);
            if (!preview.face.Active()) {
                StopFacePreview(player);
                PublishCommandResult(player_slot, "Player face controls are unavailable.", true);
                return;
            }
            face_preview_active.store(true);
            QueuePlaybackUpdate();
        });
    }

    bool PlayerMovementRequested()
    {
        const auto* camera = RE::PlayerCamera::GetSingleton();
        const auto* controls = RE::PlayerControls::GetSingleton();
        if (!controls || (camera && camera->IsInFreeCameraMode())) return false;
        // Ignore small residual stick input. Auto-move is an explicit movement request.
        const auto& movement = controls->data.moveInputVec;
        return controls->data.autoMove || movement.x * movement.x + movement.y * movement.y > 0.01F;
    }

    static bool QueueSoloPlay(std::string event, std::string name, PlaybackOptions options, Feedback feedback, ActorTarget target)
    {
        const auto request = IssueRequest(target);
        SKSE::log::info("Playback request: id={} session={} event={} name={} mode={} state={} setupSteps={} entrySeconds={} durationSeconds={} repeatSeconds={}",
            request, session_id.load(), event, name, options.mode == PlaybackMode::Loop ? "loop" : "once",
            options.state, options.setup.size(), options.entry_seconds, options.duration_seconds, options.repeat_interval_seconds);
        // Nonfinite/negative clocks cannot finish reliably. Validate timing, not catalogue membership.
        if (!std::isfinite(options.duration_seconds) || !std::isfinite(options.repeat_interval_seconds) ||
            !std::isfinite(options.entry_seconds) || options.entry_seconds < 0.0 ||
            options.duration_seconds < 0.0 || options.repeat_interval_seconds < 0.0 ||
            (options.mode == PlaybackMode::Once && options.repeat_interval_seconds != 0.0) ||
            (options.mode == PlaybackMode::Loop && options.duration_seconds != 0.0) ||
            (!options.state.empty() && options.mode != PlaybackMode::Loop) ||
            ((options.entry_seconds > 0.0 || options.state_only) && options.state.empty()) ||
            (!options.loop_clip.empty() && (options.clip.empty() || options.entry_seconds == 0.0)) ||
            !std::all_of(options.setup.begin(), options.setup.end(), [](const PlaybackStep& step) {
                return std::isfinite(step.seconds) && step.seconds > 0.0;
            })) {
            LogPlaybackResult("Invalid playback timing.", true);
            return false;
        }
        return QueueTask([event = std::move(event), name = std::move(name), options = std::move(options), request, feedback, target] {
            auto* entry = FindSlot(target);
            if (!entry || !CurrentRequest(target, request)) return;
            auto& slot = *entry;
            auto& playback = slot.playing;
            const auto resolved = slot.Resolve();
            auto* actor = resolved.get();
            if (!slot.IsPlayer()) {
                const auto* local = RE::PlayerCharacter::GetSingleton();
                if (!local || !actor || !IsNearbyNpc(*actor, *local)) {
                    PublishCommandResult(slot, "This NPC is no longer nearby.", true);
                    return;
                }
                if (!CanTakeOverNpc(*actor)) {
                    PublishCommandResult(slot, "This NPC is in combat, in dialogue, or unavailable to take over.", true);
                    return;
                }
                if (HasOtherNpcAction(*actor, playback ? playback->npc_package : nullptr)) {
                    PublishCommandResult(slot, "This NPC is finishing another AI action.", true);
                    return;
                }
            }
            if (auto reason = CannotStart(actor, !slot.IsPlayer()); !reason.empty()) {
                PublishCommandResult(slot, std::move(reason), true, feedback);
                return;
            }
            const bool direct = !options.clip.empty();
            if (direct) {
                if (auto reason = CannotPlayDirect(*actor, !slot.IsPlayer()); !reason.empty()) {
                    PublishCommandResult(slot, std::move(reason), true, feedback);
                    return;
                }
            }
            const auto& animation = direct ? options.clip : event;
            const auto plan = PlanSoloPlayback(slot, actor, event, options);
            SKSE::log::debug("Playback plan: request={} reuse={} preserveFirst={} noOp={} steps={} initialState={}",
                request, plan.reuse, plan.preserve_first, plan.no_op, plan.steps.size(), plan.initial_state);
            if (plan.no_op) {
                PublishCommandResult(slot, options.state.empty() ? "That state is not active." : "Keeping the current animation.",
                    false, feedback);
                return;
            }
            std::vector<PoseClip> direct_clips;
            std::optional<PoseClip> direct_loop;
            if (direct) {
                direct_clips.reserve(plan.steps.size());
                for (const auto& step : plan.steps) {
                    auto clip = LoadDirectClip(options.state_scope, step.event);
                    if (!clip) {
                        PublishCommandResult(slot, std::move(clip.error()), true, feedback);
                        return;
                    }
                    direct_clips.push_back(std::move(*clip));
                }
                if (!options.loop_clip.empty()) {
                    auto clip = LoadDirectClip(options.state_scope, options.loop_clip);
                    if (!clip) {
                        PublishCommandResult(slot, std::move(clip.error()), true, feedback);
                        return;
                    }
                    direct_loop.emplace(std::move(*clip));
                }
            }
            if (slot.IsPlayer()) StopFacePreview(actor);
            if (playback && playback->local_pair) EndLocalPair(slot, "Paired emote replaced.");
            const bool native_idle = plan.reuse && OwnsGraph(slot, actor) && playback->native_idle_started;
            // Native idle forms need their special-idle exit before an unrelated replacement.
            // Release them while Drawn too. ResetGraph preserves weapon transitions.
            if (!plan.reuse && OwnsGraph(slot, actor) && !playback->Direct() &&
                playback->phase != Phase::PreparingNpc && playback->phase != Phase::WaitingForWeapon &&
                (slot.IsPlayer() ? direct || playback->native_idle_started ||
                    actor->AsActorState()->GetWeaponState() == RE::WEAPON_STATE::kDrawn : playback->graph_started)) {
                ResetGraph(slot, actor, playback->native_idle_started);
            }
            // Publish one replacement snapshot, without briefly showing an empty state in between.
            const bool graph_started = plan.reuse && playback && playback->graph_started;
            auto package_actor = plan.reuse && playback ? std::move(playback->npc_package_actor) : RE::NiPointer<RE::Actor>{};
            auto* package = plan.reuse && playback ? std::exchange(playback->npc_package, nullptr) : nullptr;
            const auto conversation = package ? playback->npc_conversation : NpcConversation{};
            ForgetPlayback(slot, false, plan.reuse);
            playback.emplace(Playback{event, name.empty() ? animation : name, options,
                session_id.load(), request, RE::NiPointer<RE::NiAVObject>(actor->Get3D(false))});
            playback->feedback = feedback;
            playback->direct_clips = std::move(direct_clips);
            playback->direct_loop = std::move(direct_loop);
            playback->native_idle_started = native_idle;
            playback->steps = plan.steps;
            playback->state = plan.initial_state;
            playback->graph_started = graph_started;
            playback->npc_package_actor = std::move(package_actor);
            playback->npc_package = package;
            playback->npc_conversation = conversation;
            if (!slot.IsPlayer() && !plan.reuse) playback->phase = Phase::PreparingNpc;
            RegisterPlayback(slot, *actor);
            if (plan.reuse) {
                // Preserve the accepted entry's clock and graph state. Never reset or resend it.
                playback->phase = Phase::Sequence;
                playback->step_started = plan.preserve_first;
                playback->elapsed = plan.first_elapsed;
                if (!plan.preserve_first) {
                    TryStep(slot, actor);
                } else {
                    if (direct) {
                        const auto& clip = playback->direct_clips.front();
                        playback->clip_elapsed = plan.first_elapsed;
                        if (!StartDirectPose(*actor, clip) || !UpdateDirectPose(*actor, clip, plan.first_elapsed, false)) {
                            ForgetPlayback(slot);
                            PublishCommandResult(slot, "The actor's skeleton could not resume the direct clip.", true, feedback);
                            return;
                        }
                    }
                    // Apply the replacement's face while reusing the accepted body entry.
                    if (playback->options.mode == PlaybackMode::Loop) StartPlaybackFace(slot, actor);
                    PublishStatus(slot);
                    ReportPlayback(slot, "Continuing entry for " + playback->name + "...");
                }
            } else {
                PublishStatus(slot);
                if (!slot.IsPlayer()) {
                    ReportPlayback(slot, InFurniture(*actor) ? "Waiting for the NPC to leave furniture..." : "Preparing emote...");
                    return;
                }
                if (actor->AsActorState()->GetWeaponState() != RE::WEAPON_STATE::kSheathed) {
                    ReportPlayback(slot, "Preparing emote...");
                }
                PrepareAfterSheathing(slot, actor);
            }
        });
    }

    void QueuePlay(std::string event, std::string name, PlaybackOptions options, ActorTarget target)
    {
        QueueSoloPlay(std::move(event), std::move(name), std::move(options), Feedback::Menu, target);
    }

    bool QueueExternalSoloEmote(const Emote& emote)
    {
        // The v2 caller is on the game thread. Check eligibility before replacing
        // a queued request, then let the regular task recheck the actor and state.
        const std::scoped_lock lock(playback_state_mutex);
        if (!ready.load() || !SKSE::GetTaskInterface() || emote.action != EmoteAction::Play) return false;
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!CannotStart(player).empty()) return false;
        const auto& options = emote.playback;
        const auto plan = PlanSoloPlayback(player_slot, player, emote.event, options);
        if (plan.no_op) return false;
        if (!options.clip.empty()) {
            if (!CannotPlayDirect(*player).empty()) return false;
            const auto data = GameDataDirectory();
            const auto exists = [&](const std::string& clip) {
                std::error_code error;
                return std::filesystem::is_regular_file(data / ClipPath(options.state_scope, clip), error);
            };
            if ((!options.loop_clip.empty() && !exists(options.loop_clip)) ||
                !std::ranges::all_of(plan.steps, [&](const PlaybackStep& step) { return exists(step.event); })) return false;
        } else {
            if (!HasAnimationGraph(player)) return false;
            if (options.idle_form && (!player->GetActorRuntimeData().currentProcess ||
                !FindNativeIdle(*options.idle_form, emote.event))) return false;
        }
        return QueueSoloPlay(emote.event, emote.name, options, Feedback::LogOnly, PlayerTarget);
    }

    bool PairedStanceReady(RE::PlayerCharacter& player, bool draw)
    {
        return StanceReady(player, draw);
    }

    bool StartPairedPlayback(std::string name, PlaybackOptions options, PoseClip clip, Clock::time_point start,
        double uplink_seconds, RE::Actor& partner, std::shared_ptr<const PoseClip> partner_clip, Pairing::Part kind,
        bool draw, std::optional<float> plane_z)
    {
        auto& slot = player_slot;
        auto& playback = slot.playing;
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!ready.load() || playback || !CannotStart(player).empty() || !CannotPlayDirect(*player).empty() ||
            !PairedStanceReady(*player, draw)) return false;
        const bool staged = kind != Pairing::Part::Emote;
        const bool loop = options.mode == PlaybackMode::Loop;
        if (staged && (loop || !partner_clip || !partner.Is3DLoaded() || partner.IsDead() ||
            partner.GetParentCell() != player->GetParentCell())) return false;
        const auto request = IssueRequest(PlayerTarget);
        StopFacePreview(player);
        playback.emplace(Playback{{}, std::move(name), std::move(options),
            session_id.load(), request, RE::NiPointer<RE::NiAVObject>(player->Get3D(false))});
        playback->steps.push_back({playback->options.clip, 0.0, {}});
        playback->direct_clips.push_back(std::move(clip));
        playback->phase = Phase::Sequence;
        playback->paired_start = start;
        RegisterPlayback(slot, *player);
        TryStep(slot, player);
        if (!playback) return false;
        const auto time = Pairing::PlaybackTime(std::chrono::duration<double>(Clock::now() - start).count(), uplink_seconds);
        if (!UpdateDirectPose(*player, playback->direct_clips.front(), time.sample, loop, plane_z)) {
            ForgetPlayback(slot);
            PublishCommandResult(slot, "The player's skeleton could not start the paired clip.", true);
            return false;
        }
        playback->clip_elapsed = time.elapsed;
        playback->paired_plane_z = plane_z;
        playback->paired_drawn = draw;
        playback->paired_uplink_seconds = uplink_seconds;
        if (partner_clip) {
            if (auto handle = partner.GetHandle(); handle &&
                StartPairedPartnerPose(partner, std::move(partner_clip), start, loop, staged)) {
                playback->paired_partner = handle;
                playback->paired_partner_origin = partner.GetPosition();
                if (staged) playback->staged_pair.emplace(StagedPair{player->GetPosition(), kind});
                UpdatePairedPartnerPose(partner, time.sample, plane_z);
            } else if (staged) {
                ForgetPlayback(slot);
                PublishCommandResult(slot, "The partner's skeleton could not start the paired clip.", true);
                return false;
            } else {
                SKSE::log::info("Paired partner pose unavailable for the peer skeleton.");
            }
        }
        PublishView();
        return true;
    }

    RE::NiPointer<RE::Actor> ResolvePlaybackActor(ActorTarget target)
    {
        const auto* slot = FindSlot(target);
        return slot ? slot->Resolve() : RE::NiPointer<RE::Actor>{};
    }

    void PrepareLocalPair(std::string name, LocalPairRole first, LocalPairRole second,
        LocalPairPlacement placement, std::uint64_t request)
    {
        if (!CurrentRequest(first.target, request, second.target)) return;
        auto* a = FindSlot(first.target);
        auto* b = FindSlot(second.target);
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!a || !b || a == b || !player) return;
        const auto first_actor = a->Resolve();
        const auto second_actor = b->Resolve();
        const auto validate = [&](ActorPlayback& slot, RE::Actor* actor, bool draw) -> std::string {
            if (auto reason = CannotPrepareLocalPair(actor, *player); !reason.empty()) return reason;
            if (slot.IsPlayer()) {
                if (!StanceReady(*actor, draw)) return draw ? "Draw your weapon first." : "Sheathe your weapon first.";
            } else if (HasOtherNpcAction(*actor, slot.playing ? slot.playing->npc_package : nullptr)) {
                return "This NPC is finishing another AI action.";
            }
            return {};
        };
        auto reason = validate(*a, first_actor.get(), first.draw);
        if (reason.empty()) reason = validate(*b, second_actor.get(), second.draw);
        if (!reason.empty()) {
            ReportLocalPairError(first.target, std::move(reason));
            return;
        }
        if (a->IsPlayer() || b->IsPlayer()) {
            CancelPairing();
            StopFacePreview(player);
        }
        StopOwnedPlayback(*a, first_actor.get());
        StopOwnedPlayback(*b, second_actor.get());
        const auto pair = std::make_shared<LocalPair>(LocalPair{first.target, second.target, std::move(placement)});
        const auto reserve_role = [&](ActorPlayback& slot, RE::Actor& actor, LocalPairRole role) {
            slot.playing.emplace(Playback{{}, name, std::move(role.options),
                session_id.load(), request, RE::NiPointer<RE::NiAVObject>(actor.Get3D(false))});
            auto& playback = *slot.playing;
            playback.direct_clips.push_back(std::move(role.clip));
            playback.phase = slot.IsPlayer() ? Phase::WaitingForWeapon : Phase::PreparingNpc;
            playback.rate_support = AnimationRateSupport::Paired;
            playback.local_pair = pair;
            playback.paired_drawn = role.draw;
            RegisterPlayback(slot, actor);
            PublishStatus(slot);
            ReportPlayback(slot, "Preparing " + name + "...");
        };
        reserve_role(*a, *first_actor, std::move(first));
        reserve_role(*b, *second_actor, std::move(second));
        PublishView();
    }

    void ReportLocalPairError(ActorTarget target, std::string message)
    {
        if (auto* slot = FindSlot(target)) PublishCommandResult(*slot, std::move(message), true);
    }

    void QueueLocalPairCommand(ActorTarget first, ActorTarget second, std::function<void(std::uint64_t)> command)
    {
        std::uint64_t request;
        {
            const std::lock_guard lock(request_mutex);
            request = requests.Issue(first, second);
        }
        QueueTask([first, second, request, command = std::move(command)] {
            if (CurrentRequest(first, request, second)) command(request);
        });
    }

    void QueueStop(ActorTarget target)
    {
        const auto request = IssueRequest(target);
        QueueTask([target, request] {
            auto* slot = FindSlot(target);
            if (!slot || !CurrentRequest(target, request)) return;
            const auto actor = slot->Resolve();
            if (slot->IsPlayer()) {
                CancelPairing();
                StopFacePreview(actor.get());
            }
            StopOwnedPlayback(*slot, actor.get(), true);
        });
    }

    void QueueUnstuck()
    {
        const auto request = IssueRequest(PlayerTarget);
        QueueTask([request] {
            if (!CurrentRequest(PlayerTarget, request)) return;
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (Clock::now() < next_unstuck || PlaybackPaused() || DialogueOpen() ||
                !CannotStart(player).empty() || InFurniture(*player) ||
                player->AsActorState()->GetKnockState() != RE::KNOCK_STATE_ENUM::kNormal) {
                PublishCommandResult(player_slot, "Wait until you are standing on solid ground to use Unstuck.", true);
                return;
            }

            // A vanilla animation can stay frozen after the playback slot has already cleared.
            CancelPairing();
            StopFacePreview(player);
            StopOwnedPlayback(player_slot, player, true);
            if (!KnockDownInPlace(*player)) {
                PublishCommandResult(player_slot, "Unstuck could not access player physics.", true);
                return;
            }
            next_unstuck = Clock::now() + std::chrono::seconds(2);
            PublishCommandResult(player_slot, "Unstuck requested. Let your character get back up.");
        });
    }

    void QueueStopAll(ActorTarget selected)
    {
        std::uint64_t cutoff;
        {
            const std::lock_guard lock(request_mutex);
            cutoff = requests.CancelAll();
        }
        QueueTask([cutoff, selected] {
            CancelPairing();
            StopFacePreview(RE::PlayerCharacter::GetSingleton());
            const auto stop = [cutoff](ActorPlayback& slot) {
                if (!slot.playing || slot.playing->request > cutoff) return;
                const auto actor = slot.Resolve();
                StopOwnedPlayback(slot, actor.get(), true);
            };
            stop(player_slot);
            for (auto& [target, slot] : npc_slots) stop(slot);
            if (auto* slot = FindSlot(selected); slot && (!slot->playing || slot->playing->request <= cutoff)) {
                PublishCommandResult(*slot, "Stopped all SkyEmote animations.");
            }
        });
    }

    void InterruptPlayback()
    {
        InterruptSlot(player_slot, RE::PlayerCharacter::GetSingleton());
        PublishView();
    }

    void QueuePlaybackUpdate()
    {
        if ((!any_active.load() && !FacePreviewActive() && !deferred_face_active.load() && !(ready.load() && IsMenuOpen())) ||
            update_pending.exchange(true)) return;
        const auto* tasks = SKSE::GetTaskInterface();
        if (!tasks) {
            update_pending.store(false);
            return;
        }
        tasks->AddTask([] {
            const std::scoped_lock lock(playback_state_mutex);
            TickDeferredFace();
            TickFacePreview();
            if (ready.load()) {
                TickPlayback(player_slot);
                for (auto& [target, slot] : npc_slots) TickPlayback(slot);
                ScanActors();
            }
            PublishView();
            update_pending.store(false);
        });
    }

    void SetPlaybackReady(bool value)
    {
        SKSE::log::info("Playback readiness: ready={} nextSession={}", value, session_id.load() + 1);
        const auto player_rate = player_slot.view.animation_rate;
        if (any_active.load()) ReleasePlaybackBeforeLoad();
        ClearNpcMovement();
        ready.store(false);
        ++session_id;
        {
            const std::lock_guard lock(request_mutex);
            requests.CancelAll();
        }
        player_slot = {};
        player_slot.view.animation_rate = player_rate;
        npc_slots.clear();
        next_actor_scan = {};
        next_unstuck = {};
        view_dirty = true;
        ready.store(value);
        PublishView();
    }

    void ReleasePlaybackBeforeLoad()
    {
        ClearNpcMovement();
        auto* player = RE::PlayerCharacter::GetSingleton();
        ForgetPlayback(player_slot);
        for (auto& [target, slot] : npc_slots) {
            const auto actor = slot.Resolve();
            StopOwnedPlayback(slot, actor.get());
        }
        playback_window.Close();
        DiscardDirectPose();
        ReleaseDeferredFace(player);
        if (face_preview && face_preview->session == session_id.load()) face_preview->face.Release(player);
        StopFacePreview(player);
        PublishView();
    }

    void ReleaseNpcPackagesBeforeSave()
    {
        // SKSE dispatches kSaveGame before Skyrim serializes the actors.
        // The next normal update reacquires the holds in this session.
        if (player_slot.playing) player_slot.playing->pair_collision.Release();
        for (auto& [target, slot] : npc_slots) {
            if (!slot.playing) continue;
            slot.playing->pair_collision.Release();
            ReleaseNpcPackage(*slot.playing);
            slot.playing->package_retry = 0.0;
        }
    }

    std::shared_ptr<const PlaybackView> GetPlaybackView()
    {
        return published_view.load();
    }
}
