// SPDX-License-Identifier: MIT
#include "PairedEmotes.h"

#include "DirectPose.h"
#include "Input.h"
#include "Pack.h"
#include "PairClock.h"
#include "PairSignal.h"
#include "Playback.h"
#include "PlayerHubAPI.h"
#include "PoseClip.h"

#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include <imgui.h>

// Keep Windows SDK macros out of the CommonLib headers above.
#include <Windows.h>
#include "InvitationPrompt.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <fstream>
#include <format>
#include <numbers>
#include <random>
#include <unordered_map>
#include <utility>

namespace SkyEmote
{
    namespace
    {
        using namespace std::chrono_literals;
        using namespace Pairing;
        using Keyframe = RE::BSFaceGenKeyframeMultiple;
        using InviteKey = RE::BSKeyboardDevice::Key;
        using PlayerMods::InvitationPrompt;
        constexpr auto pair_invitation_window = 25s;
        constexpr auto pair_response_window = 7s;
        constexpr auto pair_invite_retry_delay = 1250ms;
        constexpr auto pair_accept_retry_delay = 1700ms;
        constexpr auto pair_start_retry_delay = 1850ms;
        constexpr auto pair_commit_retry_delay = 1100ms;
        constexpr auto pair_start_grace = 650ms;
        constexpr auto stance_wait = 4s;
        constexpr auto staged_placement_settle = 350ms;

        PairedCatalogue paired;
        std::filesystem::path playerhub_ini;

        const Candidate& Definition(Clip code)
        {
            const auto found = std::ranges::find(paired.entries, code, &Candidate::code);
            static const Candidate missing{Clip::Hug, "Unavailable paired emote", {}, {}, 0, 0};
            return found != paired.entries.end() ? *found : missing;
        }

        using PairClock::UtcMilliseconds;

        std::int64_t WindowsUtcMilliseconds()
        {
            FILETIME file_time{};
            GetSystemTimeAsFileTime(&file_time);
            ULARGE_INTEGER ticks{};
            ticks.LowPart = file_time.dwLowDateTime;
            ticks.HighPart = file_time.dwHighDateTime;
            constexpr std::int64_t unix_epoch_file_time = 116444736000000000LL;
            return (static_cast<std::int64_t>(ticks.QuadPart) - unix_epoch_file_time) / 10000;
        }

        struct Peer
        {
            RE::ActorHandle handle;
            std::string name;

            std::uint32_t ID() const { return handle.native_handle(); }
        };

        struct View
        {
            std::vector<Peer> peers;
            std::optional<int> clock_offset_ms;
            std::string status;
            bool busy{};
            std::string prompt;
            std::uint32_t invitation{};
            Clock::time_point invitation_deadline{};
            InvitationPrompt::Ticket ticket{};
            bool popup{};
        };

        InvitationPrompt invitation_prompt;
        std::atomic<std::shared_ptr<const View>> view{std::make_shared<const View>()};
        std::atomic<bool> ready{false};
        std::atomic<bool> invite_popups{true};
        std::atomic<int> pair_round_trip_ms{AutomaticPairRoundTripMs};
        std::atomic<bool> ping_visible{false};
        std::atomic<bool> active{false};
        std::atomic<bool> update_pending{false};
        std::atomic<std::uint64_t> generation{0};
        auto next_scan = Clock::time_point{};

        struct Transmission
        {
            Clock::time_point start;
            RE::NiPointer<RE::NiAVObject> root;
            PlayerHubAPI::PoseWindowHold hold;
            LoadPose pair_pose{};
            bool calibrating{true};
        };

        enum class PairStage { Offered, Rejecting, AwaitAccept, AwaitStart, GuestAligning, AwaitReceipt, AwaitCommit, Scheduled, GuestPreparing, HostPreparing };

        using PairAnchor = LocalPairMark;

        struct PairReception
        {
            const RE::NiAVObject* root{};
            PoseMarker::Receiver marker;
            SignalPose basis{};
            unsigned calibration_count{};
            unsigned payload_samples{};
            unsigned decoded_samples{};
        };

        struct PairedRun
        {
            PairStage stage;
            PairMessage message{};
            PairAnchor host{};
            PairAnchor guest{};
            bool draw{};
            bool stance_requested{};
            std::optional<Clock::time_point> start;
            Clock::time_point aligned_after{};
            PairReception receive;
            bool outbound{};
            Clock::time_point retry_at{};
            Clock::time_point accepted_at{};
            unsigned retries{};
            float formation_scale{1.0F};
            std::optional<PoseClip> clip;
            std::shared_ptr<const PoseClip> partner_clip;
            PlaybackOptions playback;
        };

        struct Exchange
        {
            RE::ActorHandle peer;
            Clip clip;
            Clock::time_point deadline;
            Clock::time_point started;
            std::optional<Transmission> tx;
            unsigned attempts{};
            std::optional<PairedRun> paired;
        };

        std::optional<Exchange> exchange;
        struct Incoming
        {
            PairReception receive;
            std::uint32_t last_invite{};
        };
        std::unordered_map<std::uint32_t, Incoming> incoming;
        std::string local_name;

        bool LiveInvitation(const View& snapshot)
        {
            return ready.load() && snapshot.invitation && Clock::now() < snapshot.invitation_deadline;
        }

        auto PublishInvitation(const View& snapshot, bool popup)
        {
            return invitation_prompt.Publish((popup || IsMenuOpen()) && LiveInvitation(snapshot) ? snapshot.invitation : 0);
        }

        void Status(std::string status)
        {
            auto updated = std::make_shared<View>(*view.load());
            updated->busy = exchange.has_value();
            updated->prompt.clear();
            updated->invitation = 0;
            if (exchange && exchange->paired && exchange->paired->stage == PairStage::Offered) {
                auto peer = exchange->peer.get();
                const auto& candidate = Definition(exchange->clip);
                const auto& message = exchange->paired->message;
                const auto* label = peer ? peer->GetDisplayFullName() : nullptr;
                updated->prompt = Invitation(label && *label ? label : "a nearby player", candidate,
                    PlaysAlternatePart(message.alternate_role, false));
                updated->invitation = message.invitation;
                updated->invitation_deadline = exchange->deadline;
            }
            updated->popup = LiveInvitation(*updated) && PairInvitePopupsEnabled() && PairInviteShortcutsAvailable();
            updated->ticket = PublishInvitation(*updated, updated->popup);
            updated->status = std::move(status);
            SKSE::log::info("PlayerHub pair: {}", updated->status);
            view.store(std::move(updated));
        }

        void StopTransmission(RE::PlayerCharacter* player)
        {
            if (!exchange || !exchange->tx) return;
            auto& tx = *exchange->tx;
            StopPairSignal(player);
            if (auto* hub = PlayerHubAPI::Get()) hub->ClosePoseWindow(tx.hold);
            exchange->tx.reset();
        }

        void Finish(RE::PlayerCharacter* player, std::string status)
        {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - exchange->started);
            if (const auto& pair = exchange->paired) {
                SKSE::log::info("Paired result: clip={} inviter={} stage={} attempts={} elapsed_ms={} "
                    "calibrations={} payload_samples={} decoded_samples={}",
                    Definition(exchange->clip).name, pair->outbound,
                    static_cast<unsigned>(pair->stage), exchange->attempts, elapsed.count(),
                    pair->receive.calibration_count, pair->receive.payload_samples, pair->receive.decoded_samples);
            }
            StopTransmission(player);
            exchange.reset();
            active.store(false);
            Status(std::move(status));
        }

        bool StartTransmission(RE::PlayerCharacter& player, Clock::time_point now)
        {
            auto* root = player.Get3D(false);
            auto* hub = PlayerHubAPI::Get();
            if (!root || !hub) return false;
            const auto hold = hub->OpenPoseWindow("SkyEmote paired emote");
            if (!hold) return false;
            if (!StartPairSignal(player)) {
                hub->ClosePoseWindow(hold);
                return false;
            }
            exchange->tx.emplace(Transmission{now, RE::NiPointer<RE::NiAVObject>{root}, hold});
            return true;
        }

        bool LikelyPeer(RE::Actor& actor, const RE::PlayerCharacter& player)
        {
            return &actor != &player && IsPlayerHubPeer(actor) && actor.Is3DLoaded() && !actor.IsDead() &&
                actor.GetParentCell() == player.GetParentCell() &&
                (actor.GetPosition() - player.GetPosition()).SqrLength() <= PairRadius * PairRadius;
        }

        void ScanPeers(RE::PlayerCharacter& player)
        {
            auto updated = std::make_shared<View>(*view.load());
            const auto offset = PairClock::Poll();
            updated->clock_offset_ms = offset.transform([](auto value) {
                return static_cast<int>(std::chrono::round<std::chrono::milliseconds>(value).count());
            });
            updated->peers.clear();
            if (auto* cell = player.GetParentCell()) {
                cell->ForEachReferenceInRange(player.GetPosition(), PairRadius, [&](RE::TESObjectREFR* reference) {
                    auto* actor = reference ? reference->As<RE::Actor>() : nullptr;
                    if (actor && LikelyPeer(*actor, player)) {
                        const auto* name = actor->GetDisplayFullName();
                        if (name && *name) updated->peers.push_back({actor->GetHandle(), name});
                    }
                    return RE::BSContainer::ForEachResult::kContinue;
                });
            }
            std::ranges::sort(updated->peers, {}, &Peer::name);
            std::erase_if(incoming, [&](const auto& entry) {
                return std::ranges::find(updated->peers, entry.first, &Peer::ID) == updated->peers.end();
            });
            view.store(std::move(updated));
            wchar_t name[16]{};
            const auto size = GetPrivateProfileStringW(L"Connection", L"DisplayName", L"", name,
                static_cast<DWORD>(std::size(name)), playerhub_ini.c_str());
            local_name.clear();
            for (DWORD i = 0; i < size; ++i) {
                if (name[i] > 127) {
                    local_name.clear();
                    break;
                }
                local_name.push_back(static_cast<char>(name[i]));
            }
        }

        bool CanSignal(RE::PlayerCharacter* player)
        {
            return player && player->Is3DLoaded() && player->GetParentCell() && !player->IsDead() &&
                !player->IsInCombat() && !player->IsOnMount() && !player->GetOccupiedFurniture() &&
                !player->IsInRagdollState() && GetPoseEditorState() == PoseEditorState::Closed;
        }

        std::uint32_t NewPairToken(Clip clip)
        {
            try {
                return static_cast<std::uint32_t>(std::random_device{}()) & TokenMask(clip);
            } catch (const std::exception& error) {
                SKSE::log::warn("SkyEmote pair randomness unavailable: {}", error.what());
                return 0;
            }
        }

        PairAnchor Anchor(const RE::Actor& actor)
        {
            return {actor.GetPosition(), actor.GetAngleZ()};
        }

        RE::NiPoint3 Forward(float heading)
        {
            return {std::sin(heading), std::cos(heading), 0.0F};
        }

        PairAnchor InFrontOf(const PairAnchor& anchor)
        {
            constexpr float distance = 96.0F;
            return {anchor.position + Forward(anchor.heading) * distance, anchor.heading};
        }

        void PlaceActor(RE::Actor& actor, const PairAnchor& target)
        {
            actor.SetPosition(target.position, true);
            actor.SetHeading(target.heading);
        }

        bool NearAnchor(const RE::Actor& actor, const PairAnchor& anchor)
        {
            const auto delta = actor.GetPosition() - anchor.position;
            return delta.SqrLength() <= 36.0F &&
                std::abs(std::remainder(actor.GetAngleZ() - anchor.heading, 2.0F * std::numbers::pi_v<float>)) <= 0.15F;
        }

        bool CanPair(RE::PlayerCharacter& player, bool require_ground = true)
        {
            const auto* state = player.AsActorState();
            if (!state) return false;
            auto* ui = RE::UI::GetSingleton();
            const auto* main = RE::Main::GetSingleton();
            return ui && !ui->GameIsPaused() && !(main && main->GetRuntimeData().freezeTime) &&
                !state->IsSneaking() && !state->IsSwimming() && !state->IsStaggered() &&
                (!require_ground || !player.IsInMidair()) && !player.IsInWater() && !player.IsInKillMove();
        }

        bool PreparePairStance(RE::PlayerCharacter& player, PairedRun& pair)
        {
            if (PairedStanceReady(player, pair.draw)) return true;
            const auto state = player.AsActorState()->GetWeaponState();
            if (!pair.stance_requested && (state == RE::WEAPON_STATE::kDrawn || state == RE::WEAPON_STATE::kSheathed)) {
                // Wait for any existing transition. Send one native request after it ends.
                pair.stance_requested = true;
                player.DrawWeaponMagicHands(pair.draw);
            }
            return false;
        }

        void PreparePairedStart(RE::PlayerCharacter& player, PairedRun& pair, PairStage stage, Clock::time_point now)
        {
            const auto has_weapon = [&player](bool left) {
                const auto* item = player.GetEquippedObject(left);
                return item && item->As<RE::TESObjectWEAP>();
            };
            pair.draw = ReadyEquippedWeapon(pair.message.LocalPart(pair.outbound), has_weapon(false) || has_weapon(true));
            pair.stage = stage;
            pair.retry_at = {};
            exchange->deadline = now + stance_wait;
        }

        PairAnchor GuestTarget(const Candidate& def, const PairAnchor& host, float formation_scale, bool alternate)
        {
            auto right = def.right;
            auto forward = def.forward;
            auto turn = def.turn * std::numbers::pi_v<float> / 180.0F;
            if (alternate) {
                // Swapping roles inverts the transform from the first part to the second.
                right = -def.right * std::cos(turn) + def.forward * std::sin(turn);
                forward = -def.forward * std::cos(turn) - def.right * std::sin(turn);
                turn = -turn;
            }
            right *= formation_scale;
            forward *= formation_scale;
            const auto c = std::cos(host.heading);
            const auto s = std::sin(host.heading);
            const RE::NiPoint3 offset{right * c + forward * s, forward * c - right * s, 0.0F};
            auto heading = std::fmod(host.heading + turn, 2.0F * std::numbers::pi_v<float>);
            if (heading < 0.0F) heading += 2.0F * std::numbers::pi_v<float>;
            return {host.position + offset, heading};
        }

        class PairSurfaceHit final : public RE::hkpClosestRayHitCollector
        {
        public:
            void AddRayHit(const RE::hkpCdBody& body, const RE::hkpShapeRayCastCollectorOutput& hit) override
            {
                if (hit.hitFraction >= earlyOutHitFraction) return;
                auto* root = &body;
                while (root->parent) root = root->parent;
                const auto* object = static_cast<const RE::hkpCollidable*>(root);
                const auto layer = object->GetCollisionLayer();
                if (layer == RE::COL_LAYER::kBiped || layer == RE::COL_LAYER::kBipedNoCC ||
                    layer == RE::COL_LAYER::kCharController) return;
                rayHit.normal = hit.normal;
                rayHit.hitFraction = hit.hitFraction;
                rayHit.rootCollidable = object;
                earlyOutHitFraction = hit.hitFraction;
            }
        };

        PairSurfaceHit TracePair(RE::bhkWorld& world, RE::NiPoint3 from, RE::NiPoint3 to)
        {
            const auto scale = RE::bhkWorld::GetWorldScale();
            RE::bhkPickData pick{};
            pick.rayInput.from = RE::hkVector4(from.x * scale, from.y * scale, from.z * scale, 0.0F);
            pick.rayInput.to = RE::hkVector4(to.x * scale, to.y * scale, to.z * scale, 0.0F);
            pick.rayInput.filterInfo.SetCollisionLayer(RE::COL_LAYER::kCharController);
            PairSurfaceHit hit;
            pick.closestRayHitCollector = &hit;
            world.PickObject(pick);
            return hit;
        }

        std::optional<PairAnchor> GroundedGuestTarget(const RE::TESObjectCELL* cell, PairAnchor target, bool require_floor)
        {
            if (auto* world = cell ? cell->GetbhkWorld() : nullptr) {
                constexpr float floor_search = 40.0F;
                const RE::NiPoint3 offset{0, 0, floor_search};
                auto floor = TracePair(*world, target.position + offset, target.position - offset);
                if (floor.HasHit()) {
                    const float rise = floor_search * (1.0F - 2.0F * floor.rayHit.hitFraction);
                    if (require_floor && std::abs(rise) > 6.0F) return {};
                    target.position.z += rise;
                    return target;
                }
            }
            if (require_floor) return {};
            return target;
        }

        const char* DeclineReason(std::uint16_t reason)
        {
            switch (static_cast<PairDecline>(reason)) {
            case PairDecline::Unavailable: return "The invitee could not play an emote in their current state.";
            case PairDecline::InviterMoved: return "The inviter moved before the invitee accepted.";
            case PairDecline::MissingClip: return "This paired emote is unavailable on the invitee's PC.";
            default: return "The invitee declined the invitation.";
            }
        }

        float RigScale(RE::Actor& actor)
        {
            const auto root = actor.Get3D(false);
            if (!root) return 0;
            static const RE::BSFixedString name("NPC Root [Root]");
            const auto* skeleton = root->GetObjectByName(name);
            return (skeleton ? skeleton : root)->world.scale;
        }

        struct PairMotion
        {
            PoseClip first;
            std::shared_ptr<const PoseClip> second;
            float scale = 1.0F;
        };

        std::optional<PairMotion> PreparePairMotion(const Candidate& candidate, RE::Actor& first, RE::Actor& second,
            bool alternate)
        {
            const auto found = paired.clips.find(candidate.code);
            if (found == paired.clips.end()) return {};
            const auto& parts = found->second;
            const bool other = !candidate.other.empty() && !alternate;
            if (!parts[alternate] || !parts[other]) return {};
            if (!candidate.height_fit) return PairMotion{*parts[alternate], parts[other]};
            const auto& fit = *candidate.height_fit;
            std::array scales{RigScale(first), RigScale(second)};
            if (alternate) std::swap(scales[0], scales[1]);
            auto formation = MeasureFormation(fit, scales);
            if (!std::isfinite(formation.scale) || !std::isfinite(formation.difference) ||
                scales[0] <= 0 || scales[1] <= 0 || formation.scale <= 0 ||
                formation.scale * std::hypot(candidate.right, candidate.forward) > PairRadius) {
                formation = {1.0F, 0.0F};
            }
            SKSE::log::info("Paired fit: clip={} leader={:.3f} follower={:.3f} formation={:.3f} difference={:.4f}",
                candidate.name, scales[0], scales[1], formation.scale, formation.difference);
            return PairMotion{FitRole(*parts[alternate], fit, formation, alternate),
                std::make_shared<const PoseClip>(FitRole(*parts[other], fit, formation, other)), formation.scale};
        }

        PlaybackOptions PairRoleOptions(const Candidate& candidate, bool alternate)
        {
            PlaybackOptions playback;
            playback.clip = alternate ? candidate.other : candidate.id;
            playback.mode = candidate.loop ? PlaybackMode::Loop : PlaybackMode::Once;
            if (!candidate.loop && !IsPackClip(candidate.code) && !UsesVanillaPair(candidate.code)) {
                const bool heart_dote = candidate.code == Clip::HeartDote;
                FacePose face;
                face.mood = FaceMood{Keyframe::MoodHappy - Keyframe::MoodNeutral, heart_dote ? .69F : .8F};
                face.modifiers[Keyframe::SquintLeft - Keyframe::BrowDownLeft] = heart_dote ? .17F : .19F;
                face.modifiers[Keyframe::SquintRight - Keyframe::BrowDownLeft] = heart_dote ? .17F : .19F;
                face.phonemes[Keyframe::Eee] = heart_dote ? .22F : .33F;
                playback.face = face;
                if (candidate.code == Clip::HighFive) playback.duration_seconds = 2.9;
                if (candidate.code == Clip::FistBump || (heart_dote && alternate)) playback.duration_seconds = 4.0;
            }
            return playback;
        }

        bool PreparePairClip(PairedRun& pair, RE::Actor& player, RE::Actor& peer)
        {
            const auto& candidate = Definition(exchange->clip);
            const bool alternate = !candidate.other.empty() && PlaysAlternatePart(pair.message.alternate_role, pair.outbound);
            auto motion = PreparePairMotion(candidate, player, peer, alternate);
            if (!motion) return false;
            pair.clip = std::move(motion->first);
            pair.partner_clip = std::move(motion->second);
            pair.formation_scale = motion->scale;
            pair.playback = PairRoleOptions(candidate, alternate);
            return true;
        }

        void BeginLocalPair(ActorTarget first, ActorTarget second, Clip clip, bool alternate, std::uint64_t request)
        {
            const auto host = ResolvePlaybackActor(first);
            const auto guest = ResolvePlaybackActor(second);
            const auto fail = [first](std::string message) { ReportLocalPairError(first, std::move(message)); };
            if (!host || !guest || host.get() == guest.get()) {
                fail("Both actors need to be available for the paired emote.");
                return;
            }
            const auto& candidate = Definition(clip);
            const bool guest_alternate = !candidate.other.empty() && !alternate;
            const auto draw = [clip](RE::Actor& actor, bool role) {
                const auto* left = actor.GetEquippedObject(true);
                const auto* right = actor.GetEquippedObject(false);
                return ReadyEquippedWeapon(PlaybackPart(clip, role),
                    (left && left->As<RE::TESObjectWEAP>()) || (right && right->As<RE::TESObjectWEAP>()));
            };
            const bool host_draw = draw(*host, alternate);
            const bool guest_draw = draw(*guest, guest_alternate);
            auto motion = PreparePairMotion(candidate, *host, *guest, alternate);
            if (!motion) {
                fail("Both clips are required for this paired emote.");
                return;
            }
            const bool move_host = first != PlayerTarget;
            const bool move_guest = second != PlayerTarget;
            auto placement = [clip, alternate, move_host, move_guest, scale = motion->scale](const RE::Actor& player_actor) {
                const auto& definition = Definition(clip);
                const auto anchor = Anchor(player_actor);
                auto host_target = anchor;
                auto guest_target = anchor;
                if (!move_host) {
                    guest_target = GuestTarget(definition, anchor, scale, alternate);
                } else if (!move_guest) {
                    host_target = GuestTarget(definition, anchor, scale, !alternate);
                } else {
                    host_target = InFrontOf(anchor);
                    guest_target = GuestTarget(definition, host_target, scale, alternate);
                    const auto separation = guest_target.position - host_target.position;
                    const auto forward = Forward(anchor.heading);
                    // Center the formation and keep its nearest role in front of the player.
                    const auto offset = (forward * std::abs(separation.Dot(forward)) - separation) * 0.5F;
                    host_target.position += offset;
                    guest_target.position += offset;
                }
                const auto* cell = player_actor.GetParentCell();
                if (move_host) host_target = GroundedGuestTarget(cell, host_target, false).value_or(host_target);
                if (move_guest) guest_target = GroundedGuestTarget(cell, guest_target, false).value_or(guest_target);
                return std::array{host_target, guest_target};
            };
            PrepareLocalPair(candidate.name, {first, std::move(motion->first), PairRoleOptions(candidate, alternate), host_draw},
                {second, *motion->second, PairRoleOptions(candidate, guest_alternate), guest_draw}, std::move(placement), request);
        }

        bool WritePairCalibration(bool mark)
        {
            LoadPose neutral;
            neutral.rotations.fill(NeutralRotation);
            neutral.translation = NeutralTranslation;
            return SetSignalPayload(neutral, mark, true);
        }

        bool SendPair(RE::PlayerCharacter& player, const PairMessage& message, Clock::time_point now)
        {
            if (exchange->tx || !StartTransmission(player, now)) return false;
            auto& tx = *exchange->tx;
            tx.pair_pose = EncodePairMessage(message);
            if (!WritePairCalibration(false)) {
                StopTransmission(&player);
                return false;
            }
            tx.start = Clock::now();
            ++exchange->attempts;
            SKSE::log::info("Pair timing sent: clip={} invite={} kind={} attempt={} stage={} start_tick={} utc_ms={} "
                "calibration_ms={} payload_ms={}", Definition(message.clip).name, message.invitation,
                static_cast<unsigned>(message.kind), exchange->attempts, static_cast<unsigned>(exchange->paired->stage),
                message.start_tick, UtcMilliseconds().count(), PairCalibrationTime.count(), PairPayloadTime.count());
            return true;
        }

        bool TickPairSend(RE::PlayerCharacter& player, Clock::time_point now)
        {
            if (!exchange->tx) return true;
            auto& tx = *exchange->tx;
            auto elapsed = now - tx.start;
            if (player.Get3D(false) != tx.root.get()) return false;
            if (tx.calibrating) {
                if (elapsed < PairCalibrationTime) return WritePairCalibration((elapsed / PoseMarker::pulseTime) % 2 != 0);
                // Give the payload its full window even when a game update was late.
                tx.calibrating = false;
                tx.start = now;
                elapsed = {};
            }
            if (elapsed >= PairPayloadTime) {
                StopTransmission(&player);
                return true;
            }
            return SetSignalPayload(tx.pair_pose, (elapsed / PoseMarker::pulseTime) % 2 == 0, false);
        }

        std::optional<PairMessage> ReceivePair(RE::Actor& peer, PairReception& pair, Clock::time_point now)
        {
            auto* root = peer.Get3D(false);
            if (pair.root != root) pair = PairReception{root};
            const auto phase = pair.marker.Observe(ReadPairMarker(peer), now);
            if (phase == PoseMarker::Phase::Reference) {
                if (ReadSignalPose(peer, pair.basis)) {
                    ++pair.calibration_count;
                    pair.marker.Captured(now + 2s);
                }
                return {};
            }
            if (phase != PoseMarker::Phase::Data) return {};
            SignalPose sample;
            if (!ReadSignalPose(peer, sample)) return {};
            ++pair.payload_samples;
            const auto decoded = DecodePairMessage(DecodeSignalPose(pair.basis, sample));
            if (decoded) ++pair.decoded_samples;
            return decoded;
        }

        void ListenForPair(RE::PlayerCharacter& player, Clock::time_point now)
        {
            if (local_name.empty()) return;
            const auto snapshot = view.load();
            for (const auto& entry : snapshot->peers) {
                auto peer = entry.handle.get();
                if (!peer || !LikelyPeer(*peer, player)) continue;
                auto& capture = incoming[entry.ID()];
                const auto message = ReceivePair(*peer, capture.receive, now);
                if (!message || message->kind != PairKind::Invite || message->invitation == capture.last_invite ||
                    message->acceptance != PairRecipientTag(local_name, message->invitation, message->clip)) continue;
                capture.last_invite = message->invitation;
                exchange.emplace(Exchange{entry.handle, message->clip, now + pair_invitation_window, now});
                auto& pair = exchange->paired.emplace(PairedRun{PairStage::Offered});
                pair.message = *message;
                active.store(true);
                if (Definition(message->clip).id.empty()) {
                    pair.stage = PairStage::Rejecting;
                    pair.message.kind = PairKind::Accept;
                    pair.message.acceptance = 0;
                    pair.message.start_tick = static_cast<std::uint16_t>(PairDecline::MissingClip);
                    constexpr auto unavailable = "This paired emote is unavailable on your PC.";
                    if (PlaybackOwnsPose() || !SendPair(player, pair.message, now)) {
                        Finish(&player, unavailable);
                    } else {
                        Status(unavailable);
                    }
                    return;
                }
                SKSE::log::info("SkyEmote invite display: popups={} menu_open={}", PairInvitePopupsEnabled(), IsMenuOpen());
                Status(std::format("Paired {} invitation received.", Definition(message->clip).name));
                return;
            }
        }

        void AnswerPair(std::uint32_t invitation, bool accept)
        {
            if (!exchange || !exchange->paired || exchange->paired->stage != PairStage::Offered ||
                exchange->paired->message.invitation != invitation) return;
            auto& pair = *exchange->paired;
            auto* player = RE::PlayerCharacter::GetSingleton();
            const auto host = exchange->peer.get();
            if (Clock::now() >= exchange->deadline || !CanSignal(player) || !host || !LikelyPeer(*host, *player)) {
                Finish(player, "This paired invitation is no longer available.");
                return;
            }
            auto reason = PairDecline::Declined;
            if (accept) {
                SKSE::log::info("Accept pressed for paired {}.", Definition(exchange->clip).name);
                if (!CanPair(*player) ||
                    (UsesVanillaPair(exchange->clip) && PlayerMovementRequested())) reason = PairDecline::Unavailable;
                else if (!PreparePairClip(pair, *player, *host)) reason = PairDecline::MissingClip;
                accept = reason == PairDecline::Declined;
            }
            if (PlaybackOwnsPose()) {
                if (!accept) {
                    Finish(player, DeclineReason(static_cast<std::uint16_t>(reason)));
                    return;
                }
                InterruptPlayback();
            }
            pair.message.acceptance = accept ? NewPairToken(exchange->clip) : 0;
            pair.message.kind = PairKind::Accept;
            pair.message.start_tick = static_cast<std::uint16_t>(reason);
            const auto now = Clock::now();
            if (accept && pair.message.acceptance) {
                PreparePairedStart(*player, pair, PairStage::GuestPreparing, now);
                Status("Pair accepted. Preparing to play.");
                return;
            }
            if (accept || !SendPair(*player, pair.message, now)) {
                Finish(player, "Could not send the invitation response.");
                return;
            }
            pair.stage = PairStage::Rejecting;
            exchange->deadline = now + pair_response_window;
            Status(DeclineReason(pair.message.start_tick));
        }

        void RefreshInvitation()
        {
            const auto snapshot = view.load();
            if (!snapshot->invitation) return;
            const bool popup = LiveInvitation(*snapshot) && PairInvitePopupsEnabled() && PairInviteShortcutsAvailable();
            const auto ticket = PublishInvitation(*snapshot, popup);
            if (popup) {
                if (const auto reply = invitation_prompt.TakeKeyReply(ticket)) {
                    AnswerPair(snapshot->invitation, *reply == InvitationPrompt::Answer::Accept);
                    return;
                }
            } else if (snapshot->popup && ticket) {
                invitation_prompt.ClearKeys(ticket);
            }
            if (ticket == snapshot->ticket && popup == snapshot->popup) return;
            auto updated = std::make_shared<View>(*snapshot);
            updated->ticket = ticket;
            updated->popup = popup;
            view.store(std::move(updated));
        }

        void BeginPairedPlayback(RE::PlayerCharacter& player, RE::Actor& peer, PairedRun& pair, Clock::time_point now)
        {
            const auto& candidate = Definition(exchange->clip);
            if (!CanPair(player) || !PairedStanceReady(player, pair.draw) || (pair.outbound && !NearAnchor(player, pair.host)) ||
                (!pair.outbound && UsesVanillaPair(candidate.code) &&
                    (!NearAnchor(player, pair.guest) || !NearAnchor(peer, pair.host))) ||
                now - *pair.start > pair_start_grace) {
                Finish(&player, "Pair canceled. The start position or time expired.");
                return;
            }
            const std::string name = candidate.name;
            const bool alternate = PlaysAlternatePart(pair.message.alternate_role, pair.outbound);
            const auto part = PartNames(candidate)[alternate];
            const auto kind = pair.message.LocalPart(pair.outbound);
            const auto send_lead = PairedUplinkSeconds();
            std::optional<float> plane_z;
            if (kind == Pairing::Part::Emote) {
                plane_z = pair.host.position.z;
                SKSE::log::info("Paired emote plane: clip={} inviter={} plane_z={:.2f} player_z={:.2f} peer_z={:.2f}",
                    name, pair.outbound, *plane_z, player.GetPosition().z, peer.GetPosition().z);
            }
            if (!pair.clip || !StartPairedPlayback(name, pair.playback, std::move(*pair.clip), *pair.start,
                send_lead, peer, pair.partner_clip, kind, pair.draw, plane_z)) {
                Finish(&player, "Could not start the paired clip at the agreed position.");
                return;
            }
            SKSE::log::info("Paired {} pose stream primed: inviter={} role={} clip={} utc_tick={} "
                "offset_from_start_ms={} initial_send_lead_ms={:.1f}",
                name, pair.outbound, *part ? part : "shared", pair.playback.clip,
                pair.outbound ? PairCommitTick(pair.message.start_tick) : pair.message.start_tick,
                std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - *pair.start).count(),
                1000.0 * send_lead);
            Finish(&player, std::format("{} paired {}{}{}.", now < *pair.start ? "Ready for" : "Started",
                name, *part ? " as " : "", part));
        }

        void TickPair(RE::PlayerCharacter& player, RE::Actor& peer, Clock::time_point now)
        {
            auto& pair = *exchange->paired;
            if (UsesVanillaPair(exchange->clip) && pair.stage != PairStage::Offered && pair.stage != PairStage::Rejecting) {
                // SetPosition can leave the guest airborne or produce a movement sample
                // on the next update. Wait for the normal controller to settle.
                const bool aligning = pair.stage == PairStage::GuestAligning;
                const bool settling = aligning && now < pair.aligned_after;
                const bool moved = !settling && PlayerMovementRequested();
                if (moved || !CanPair(player, !aligning)) {
                    SKSE::log::info("Paired action interrupted: stage={} movement={} airborne={}",
                        static_cast<unsigned>(pair.stage), moved, player.IsInMidair());
                    Finish(&player, moved ? "Paired action canceled because you moved." :
                        "Paired action canceled. Stand on level ground.");
                    return;
                }
            }
            if (!TickPairSend(player, now)) {
                Finish(&player, "Pair signaling was interrupted.");
                return;
            }
            if (now >= exchange->deadline) {
                if (pair.stage == PairStage::GuestAligning) {
                    const auto distance = (player.GetPosition() - pair.guest.position).Length();
                    SKSE::log::info("Paired placement timed out: distance={:.2f} heading_error={:.3f} airborne={} stance_ready={}",
                        distance, std::remainder(player.GetAngleZ() - pair.guest.heading, 2.0F * std::numbers::pi_v<float>),
                        player.IsInMidair(), PairedStanceReady(player, pair.draw));
                }
                const auto status = pair.stage == PairStage::GuestPreparing || pair.stage == PairStage::HostPreparing ?
                    "The weapon transition did not finish." :
                    pair.stage == PairStage::GuestAligning ? "The invitee could not settle on the start mark." :
                    pair.stage == PairStage::AwaitReceipt ? "The invitee did not confirm alignment in time." :
                    pair.stage == PairStage::AwaitCommit ? "The inviter did not confirm the start in time." :
                    pair.stage == PairStage::AwaitAccept ? "No acceptance reached the inviter." :
                    pair.stage == PairStage::AwaitStart ? "No start time reached the invitee." :
                    pair.stage == PairStage::Offered ? "Paired invitation expired." :
                    "Paired emote timed out.";
                Finish(&player, status);
                return;
            }
            if (pair.stage == PairStage::GuestPreparing || pair.stage == PairStage::HostPreparing) {
                if (!CanPair(player) || !PreparePairStance(player, pair)) return;
                // Both calibration and the clip need a settled animation graph.
                if (pair.stage == PairStage::GuestPreparing) {
                    if (!SendPair(player, pair.message, now)) {
                        Finish(&player, "Could not send the invitation response.");
                        return;
                    }
                    pair.stage = PairStage::AwaitStart;
                    pair.accepted_at = now;
                    pair.retry_at = now + pair_accept_retry_delay;
                    exchange->deadline = now + pair_response_window;
                    Status("Pair accepted. Waiting for the start time.");
                    return;
                }
                pair.host = Anchor(player);
                pair.message.kind = PairKind::Start;
                const auto utc = UtcMilliseconds();
                pair.message.start_tick = PairStartTick(utc + PairStartLead);
                pair.start = Clock::now() + PairStartLead - utc % 10ms;
                if (!SendPair(player, pair.message, now)) {
                    Finish(&player, "Could not send the paired start time.");
                    return;
                }
                SKSE::log::info("Pair timing proposal: invite={} utc_ms={} local_tick={} start_tick={} lead_ms={} windows_utc_ms={}",
                    pair.message.invitation, utc.count(), PairStartTick(utc), pair.message.start_tick, PairStartLead.count(), WindowsUtcMilliseconds());
                pair.stage = PairStage::AwaitReceipt;
                pair.retry_at = now + pair_start_retry_delay;
                exchange->deadline = *pair.start - PairBurstTime - 250ms;
                Status("Start time sent. Waiting for confirmation.");
                return;
            }
            if (pair.stage == PairStage::Scheduled) {
                if (pair.outbound && !exchange->tx && pair.retry_at != Clock::time_point{} && now >= pair.retry_at) {
                    pair.retry_at = {};
                    if (now + PairBurstTime + 250ms < *pair.start && !SendPair(player, pair.message, now)) {
                        SKSE::log::warn("Could not repeat the final paired confirmation.");
                    }
                }
                if (now >= *pair.start - Preroll && !exchange->tx) BeginPairedPlayback(player, peer, pair, now);
                return;
            }
            if (pair.stage == PairStage::GuestAligning) {
                if (now < pair.aligned_after || !CanPair(player) || !PairedStanceReady(player, pair.draw)) return;
                if (UsesVanillaPair(exchange->clip) && !NearAnchor(player, pair.guest)) return;
                pair.message.kind = PairKind::Receipt;
                if (!SendPair(player, pair.message, now)) {
                    Finish(&player, "Could not confirm the paired start after alignment.");
                    return;
                }
                pair.receive = {};
                pair.stage = PairStage::AwaitCommit;
                pair.retry_at = now + pair_start_retry_delay;
                exchange->deadline = *pair.start - 125ms;
                Status("Aligned. Waiting for the inviter to confirm.");
                return;
            }
            if (pair.stage == PairStage::Offered) return;
            if (pair.stage == PairStage::Rejecting) {
                if (!exchange->tx)
                    Finish(&player, DeclineReason(pair.message.start_tick));
                return;
            }
            const auto message = ReceivePair(peer, pair.receive, now);
            if (!message || !ExpectedReply(pair.message, *message)) {
                if (exchange->tx || pair.retry_at == Clock::time_point{} || now < pair.retry_at ||
                    pair.receive.marker.Calibrating(now)) return;
                const auto useful_until = pair.stage == PairStage::AwaitCommit ?
                    *pair.start - PairBurstTime - 250ms : exchange->deadline;
                pair.retry_at = {};
                if (now + PairBurstTime + 250ms >= useful_until) return;
                ++pair.retries;
                SKSE::log::info("Pair retry: invite={} stage={} retry={} remaining_ms={}", pair.message.invitation,
                    static_cast<unsigned>(pair.stage), pair.retries,
                    std::chrono::duration_cast<std::chrono::milliseconds>(useful_until - now).count());
                if (!SendPair(player, pair.message, now))
                    SKSE::log::warn("Could not repeat paired packet at stage {}.", static_cast<unsigned>(pair.stage));
                if (pair.retries < 2)
                    pair.retry_at = now + (pair.stage == PairStage::AwaitAccept ? 4s : pair_start_retry_delay);
                return;
            }
            pair.retries = 0;
            pair.retry_at = {};
            SKSE::log::info("Pair timing matched: invite={} kind={} stage={} tick={} utc_ms={} elapsed_ms={}",
                message->invitation, static_cast<unsigned>(message->kind), static_cast<unsigned>(pair.stage),
                message->start_tick, UtcMilliseconds().count(),
                std::chrono::duration_cast<std::chrono::milliseconds>(now - exchange->started).count());
            if (pair.stage == PairStage::AwaitAccept) {
                StopTransmission(&player);
                if (!message->acceptance) {
                    Finish(&player, DeclineReason(message->start_tick));
                    return;
                }
                if (!CanPair(player)) {
                    Finish(&player, "Pair canceled. The inviter cannot play an emote in their current state.");
                    return;
                }
                pair.message = *message;
                PreparePairedStart(player, pair, PairStage::HostPreparing, now);
                return;
            }
            if (pair.stage == PairStage::AwaitStart) {
                StopTransmission(&player);
                const auto utc = UtcMilliseconds();
                const auto local_now = Clock::now();
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(local_now - pair.accepted_at);
                const auto plan = PlanStart(message->start_tick, utc, elapsed);
                SKSE::log::info("Pair timing received: invite={} start_tick={} utc_ms={} local_tick={} since_accept_ms={} "
                    "remaining_ms={} chosen_ms={} estimated={} windows_utc_ms={}", message->invitation, message->start_tick,
                    utc.count(), PairStartTick(utc), elapsed.count(), plan.raw.count(), plan.delay.count(), plan.estimated, WindowsUtcMilliseconds());
                if (!CanPair(player)) {
                    Finish(&player, "Pair canceled. The invitee cannot play an emote in their current state.");
                    return;
                }
                // PlayerHub can keep advancing the remote pose after the invite arrives.
                // Read the formation anchor when the inviter confirms alignment.
                pair.host = Anchor(peer);
                const auto target = GroundedGuestTarget(player.GetParentCell(),
                    GuestTarget(Definition(pair.message.clip), pair.host, pair.formation_scale, pair.message.alternate_role),
                    UsesVanillaPair(pair.message.clip));
                if (!target) {
                    Finish(&player, "Pair canceled. Find level ground for both players.");
                    return;
                }
                pair.message = *message;
                pair.start = local_now + plan.delay;
                pair.guest = *target;
                player.SetPosition(target->position, true);
                player.SetHeading(target->heading);
                pair.aligned_after = local_now + (UsesVanillaPair(exchange->clip) ? staged_placement_settle : 250ms);
                pair.retry_at = {};
                pair.stage = PairStage::GuestAligning;
                exchange->deadline = *pair.start - 2 * PairBurstTime - 250ms;
                Status("Moved into position. Waiting for the character to settle.");
            } else if (pair.stage == PairStage::AwaitReceipt) {
                StopTransmission(&player);
                // Mark the final confirmation so a repeated proposal cannot commit a guest.
                pair.message.start_tick = PairCommitTick(pair.message.start_tick);
                if (!NearAnchor(player, pair.host)) {
                    Finish(&player, "Pair canceled. The inviter moved after alignment began.");
                    return;
                }
                if (!CanPair(player) || !PairedStanceReady(player, pair.draw) || !SendPair(player, pair.message, now)) {
                    Finish(&player, "Could not confirm the shared start to the invitee.");
                    return;
                }
                pair.stage = PairStage::Scheduled;
                pair.retry_at = now + pair_commit_retry_delay;
                exchange->deadline = *pair.start + pair_start_grace;
                Status("Invitee ready. Hold position for the shared start time.");
            } else if (pair.stage == PairStage::AwaitCommit) {
                StopTransmission(&player);
                pair.stage = PairStage::Scheduled;
                pair.retry_at = {};
                exchange->deadline = *pair.start + pair_start_grace;
                Status("Inviter confirmed. Hold position for the shared start time.");
            }
        }

        void Tick()
        {
            auto* player = RE::PlayerCharacter::GetSingleton();
            const auto now = Clock::now();
            if (player && now >= next_scan) {
                next_scan = now + 500ms;
                ScanPeers(*player);
                if (PairRoundTripMs() == AutomaticPairRoundTripMs) {
                    UpdatePlayerHubPing(playerhub_ini, ping_visible.exchange(false) || exchange || !view.load()->peers.empty());
                } else {
                    ResetPlayerHubPing();
                }
            }
            if (!exchange) {
                if (CanSignal(player)) ListenForPair(*player, now);
                return;
            }
            auto peer = exchange->peer.get();
            if (!CanSignal(player) || !peer || !LikelyPeer(*peer, *player) ||
                (PlaybackOwnsPose() && (!exchange->paired || exchange->paired->stage != PairStage::Offered))) {
                Finish(player, "Paired activity stopped. Player or partner unavailable.");
                return;
            }
            TickPair(*player, *peer, now);
        }

        void Begin(std::uint32_t handle, Clip clip, bool alternate)
        {
            auto* player = RE::PlayerCharacter::GetSingleton();
            const auto listed = view.load();
            if (exchange) return;
            const auto selected = std::ranges::find(listed->peers, handle, &Peer::ID);
            if (!CanSignal(player) || !paired.clips.contains(clip) || selected == listed->peers.end()) {
                Status("Paired emote unavailable. Stand near the selected peer with the pose editor closed.");
                return;
            }
            const auto peer = selected->handle;
            const auto actor = peer.get();
            if (!actor || !LikelyPeer(*actor, *player)) {
                Status("The selected peer is no longer nearby.");
                return;
            }
            const auto now = Clock::now();
            exchange.emplace(Exchange{peer, clip, now + pair_invitation_window, now});
            active.store(true);
            auto& pair = exchange->paired.emplace(PairedRun{PairStage::AwaitAccept});
            pair.outbound = true;
            const auto token = NewPairToken(clip);
            pair.message = {PairKind::Invite, clip, token, PairRecipientTag(selected->name, token, clip), 0, alternate};
            if (!CanPair(*player) || (UsesVanillaPair(clip) && PlayerMovementRequested()) ||
                !PreparePairClip(pair, *player, *actor)) {
                Finish(player, "Pair unavailable. Stand still on level ground near the peer.");
                return;
            }
            if (PlaybackOwnsPose()) InterruptPlayback();
            if (!token || !pair.message.acceptance || !SendPair(*player, pair.message, now)) {
                Finish(player, "Could not send the paired invitation.");
                return;
            }
            pair.retry_at = now + pair_invite_retry_delay;
            exchange->deadline = now + pair_invitation_window + pair_invite_retry_delay + 4s +
                pair_accept_retry_delay + 3 * PairBurstTime;
            const auto& candidate = Definition(clip);
            const auto role = PartNames(candidate)[!alternate];
            Status(std::format("Invited {} to {}{}{}.", selected->name, candidate.name, *role ? " as " : "", role));
        }

        bool QueueCommand(auto command)
        {
            const auto* tasks = SKSE::GetTaskInterface();
            if (!tasks) return false;
            tasks->AddTask([session = generation.load(), command] {
                const std::scoped_lock lock(playback_state_mutex);
                if (ready.load() && generation.load() == session) command();
            });
            return true;
        }

        bool QueueAnswer(const View& snapshot, bool accept)
        {
            if (!LiveInvitation(snapshot) || !invitation_prompt.TryReply(snapshot.ticket)) return false;
            if (QueueCommand([invitation = snapshot.invitation, accept] { AnswerPair(invitation, accept); })) return true;
            invitation_prompt.Retry(snapshot.ticket);
            return false;
        }
    }

    void LoadPairedClips(const std::filesystem::path& data, std::vector<PackError>& errors)
    {
        playerhub_ini = data / L"SKSE/Plugins/PlayerHub.ini";
        paired = LoadPairedPacks(data, errors);
        SKSE::log::info("Loaded {} paired emotes", paired.entries.size());
    }

    void SetPairingReady(bool value)
    {
        ready.store(false);
        ++generation;
        if (exchange) Finish(RE::PlayerCharacter::GetSingleton(), "Pairing ended with the game session.");
        invitation_prompt.Publish(0);
        view.store(std::make_shared<const View>());
        incoming.clear();
        local_name.clear();
        next_scan = {};
        ping_visible.store(false);
        ResetPlayerHubPing();
        ready.store(value);
    }

    bool PairedEmotesAvailable()
    {
        return ready.load() && !paired.entries.empty() &&
            DirectPoseAvailable();
    }

    bool IsPlayerHubPeer(RE::Actor& actor)
    {
        const auto* base = actor.GetActorBase();
        return PlayerHubAPI::Get() && actor.IsDynamicForm() && base && base->IsDynamicForm() && actor.IsActivationBlocked();
    }

    void PlaceNpcInFrontOfPlayer(RE::Actor& npc, const RE::Actor& player)
    {
        const auto target = InFrontOf(Anchor(player));
        PlaceActor(npc, GroundedGuestTarget(player.GetParentCell(), target, false).value_or(target));
    }

    bool CancelPairing()
    {
        if (!exchange || !exchange->paired || exchange->paired->stage == PairStage::Offered) return false;
        Finish(RE::PlayerCharacter::GetSingleton(), "Paired activity canceled.");
        return true;
    }

    void QueuePairingUpdate()
    {
        if ((!active.load() && (!PairedEmotesAvailable() || !PlayerHubAPI::Get())) || update_pending.exchange(true)) return;
        const auto* tasks = SKSE::GetTaskInterface();
        if (!tasks) {
            update_pending.store(false);
            return;
        }
        tasks->AddTask([session = generation.load()] {
            const std::scoped_lock lock(playback_state_mutex);
            if (ready.load() && session == generation.load()) {
                Tick();
                RefreshInvitation();
            }
            update_pending.store(false);
        });
    }

    void DrawPairedEmotes(ActorTarget first, const PlaybackView& actors)
    {
        struct PartnerChoice
        {
            ActorTarget target;
            std::string label;
            bool remote = false;
        };
        static std::optional<PartnerChoice> partner;
        static ActorTarget previous = PlayerTarget;
        static std::uint64_t previous_session{};
        static Clip clip = Clip::Flamenco;
        static int role = 0;
        const auto snapshot = view.load();
        const bool remote_available = first == PlayerTarget && PlayerHubAPI::Get();
        if (paired.entries.empty()) return;
        if (!paired.clips.contains(clip)) clip = paired.entries.front().code;
        if (std::exchange(previous, first) != first || previous_session != actors.session) {
            partner.reset();
            previous_session = actors.session;
        }
        std::vector<PartnerChoice> choices;
        if (first != PlayerTarget) {
            auto label = actors.player.name.empty() ? std::string("Player") : actors.player.name + " (Player)";
            if (actors.player.playing) label += " *";
            choices.push_back({PlayerTarget, std::move(label)});
        }
        for (const auto& actor : actors.npcs) {
            if (actor.target == first) continue;
            choices.push_back({actor.target, actor.name + (actor.playing ? " (NPC) *" : " (NPC)")});
        }
        if (remote_available) {
            for (const auto& peer : snapshot->peers) choices.push_back({peer.ID(), peer.name, true});
        }
        if (partner) {
            const auto selected = std::ranges::find_if(choices, [&](const PartnerChoice& item) {
                return item.target == partner->target && item.remote == partner->remote;
            });
            if (selected == choices.end()) partner.reset();
            else partner = *selected;
        }
        if (remote_available) {
            auto popups = PairInvitePopupsEnabled();
            if (ImGui::Checkbox("Show paired invitation popups", &popups)) SetMenuPairInvitePopups(popups);
            ping_visible.store(true);
            const auto sample = AutomaticPing();
            auto ping = sample.Setting(PairRoundTripMs());
            bool automatic = ping == AutomaticPairRoundTripMs;
            if (ImGui::Checkbox("Read PlayerHub ping automatically", &automatic)) {
                if (automatic) RetryPlayerHubPing();
                ping = automatic ? AutomaticPairRoundTripMs : sample.CompensationMs();
                SetMenuPairRoundTripMs(ping);
                SaveInputSettings();
            }
            if (automatic) {
                switch (sample.source) {
                case PingSource::PlayerHub: ImGui::Text("PlayerHub ping: %d ms", sample.milliseconds); break;
                case PingSource::Gateway: ImGui::Text("Estimated gateway ping: %d ms", sample.milliseconds); break;
                case PingSource::Pending:
                case PingSource::Failed: ImGui::TextUnformatted("Measuring ping..."); break;
                case PingSource::Offline: ImGui::TextUnformatted("PlayerHub disconnected"); break;
                }
            } else {
                if (ImGui::SliderInt("PlayerHub ping", &ping, 0, MaxPairRoundTripMs, "%d ms", ImGuiSliderFlags_AlwaysClamp))
                    SetMenuPairRoundTripMs(ping);
                if (ImGui::IsItemDeactivatedAfterEdit()) SaveInputSettings();
            }
            if (const auto offset = snapshot->clock_offset_ms) {
                if (std::abs(*offset) < 10) ImGui::TextUnformatted("Your clock is in sync.");
                else ImGui::TextWrapped("Paired timing adjusts for your clock being %d ms %s.",
                    std::abs(*offset), *offset < 0 ? "ahead" : "behind");
            }
        }
        if (ImGui::BeginCombo("Partner", partner ? partner->label.c_str() : "Select a partner")) {
            for (const auto& entry : choices) {
                ImGui::PushID(entry.remote ? "remote" : "local");
                ImGui::PushID(static_cast<int>(entry.target));
                // Actor names are display text. Keep the ImGui ID scoped to the handle.
                auto label = entry.label;
                for (std::size_t at = 0; (at = label.find("##", at)) != std::string::npos; at += 2) label.insert(at + 1, " ");
                const bool selected = partner && partner->target == entry.target && partner->remote == entry.remote;
                if (ImGui::Selectable((label + "###partner").c_str(), selected)) partner = entry;
                ImGui::PopID();
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        const auto& current = Definition(clip);
        if (paired.entries.front().pack != paired.entries.back().pack &&
            ImGui::BeginCombo("Paired pack", current.pack_name.c_str())) {
            std::string_view previous;
            for (const auto& entry : paired.entries) {
                if (previous == entry.pack) continue;
                previous = entry.pack;
                ImGui::PushID(entry.pack.c_str());
                if (ImGui::Selectable(entry.pack_name.c_str(), entry.pack == current.pack) && entry.pack != current.pack) {
                    clip = entry.code;
                    role = 0;
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        const auto& pack = Definition(clip).pack;
        if (ImGui::BeginCombo("Paired emote", Definition(clip).name.c_str())) {
            constexpr std::array groups{"Emotes", "Dances", "Finishers"};
            for (std::size_t group = 0; group < groups.size(); ++group) {
                const auto available = [group, &pack](const Candidate& candidate) {
                    const auto section = IsFinisher(candidate.code) ? 2U : (candidate.loop || IsPackClip(candidate.code)) ? 1U : 0U;
                    return group == section && pack == candidate.pack;
                };
                if (!std::ranges::any_of(paired.entries, available)) continue;
                ImGui::SeparatorText(groups[group]);
                for (const auto& candidate : paired.entries) {
                    if (!available(candidate)) continue;
                    ImGui::PushID(static_cast<int>(candidate.code));
                    if (ImGui::Selectable(candidate.name.c_str(), candidate.code == clip)) clip = candidate.code;
                    ImGui::PopID();
                }
            }
            ImGui::EndCombo();
        }
        const auto& candidate = Definition(clip);
        if (!candidate.other.empty()) {
            auto roles = PartNames(candidate);
            if (candidate.alternate_leads) std::swap(roles[0], roles[1]);
            ImGui::Combo("Actor's part", &role, roles.data(), static_cast<int>(roles.size()));
        }
        const bool remote = partner && partner->remote;
        const bool can_play = partner && (!remote || (remote_available && !snapshot->busy));
        ImGui::BeginDisabled(!can_play);
        if (ImGui::Button(remote ? "Send invite" : "Play paired emote") && can_play) {
            const auto alternate = !candidate.other.empty() && ((role == 1) != candidate.alternate_leads);
            if (remote) QueueCommand([handle = partner->target, choice = clip, alternate] { Begin(handle, choice, alternate); });
            else QueueLocalPairCommand(first, partner->target,
                [first, second = partner->target, choice = clip, alternate](std::uint64_t request) {
                    BeginLocalPair(first, second, choice, alternate, request);
                });
        }
        ImGui::EndDisabled();
        if (remote_available && snapshot->busy && !snapshot->invitation && ImGui::Button("Cancel")) QueueCommand([] {
            if (exchange) Finish(RE::PlayerCharacter::GetSingleton(), "Canceled.");
        });
        if (remote_available && !snapshot->invitation && !snapshot->status.empty()) ImGui::TextWrapped("%s", snapshot->status.c_str());
    }

    void DrawMenuPairInvite()
    {
        const auto snapshot = view.load();
        if (!LiveInvitation(*snapshot) || !invitation_prompt.Presented(snapshot->ticket)) return;
        // Keep the reply buttons above the scrolling list on every menu page,
        // including when the player has opted out of gameplay popups.
        ImGui::TextWrapped("%s", snapshot->prompt.c_str());
        ImGui::PushID(static_cast<int>(snapshot->ticket));
        if (ImGui::Button("Yes")) QueueAnswer(*snapshot, true);
        ImGui::SameLine();
        if (ImGui::Button("No")) QueueAnswer(*snapshot, false);
        ImGui::PopID();
        ImGui::Separator();
    }

    bool PairInvitePopupsEnabled()
    {
        return invite_popups.load();
    }

    void SetPairInvitePopupsEnabled(bool enabled)
    {
        invite_popups.store(enabled);
        if (!enabled) ClearPairInviteKeys();
    }

    int PairRoundTripMs()
    {
        return pair_round_trip_ms.load();
    }

    void SetPairRoundTripMs(int milliseconds)
    {
        pair_round_trip_ms.store(std::clamp(milliseconds, AutomaticPairRoundTripMs, MaxPairRoundTripMs));
    }

    double PairedUplinkSeconds()
    {
        const auto configured = PairRoundTripMs();
        const auto ping = configured == AutomaticPairRoundTripMs ? AutomaticPing().CompensationMs() : configured;
        return Pairing::PoseLeadSeconds(ping);
    }

    bool PairInvitePopupVisible()
    {
        const auto snapshot = view.load();
        return snapshot->popup && PairInvitePopupsEnabled() && LiveInvitation(*snapshot) && invitation_prompt.Visible(snapshot->ticket);
    }

    bool RoutePairInviteKey(unsigned code)
    {
        return invitation_prompt.RouteKey(code);
    }

    void ClearPairInviteKeys()
    {
        if (const auto ticket = view.load()->ticket) invitation_prompt.ClearKeys(ticket);
    }

    void DrawPairInvite()
    {
        const auto snapshot = view.load();
        if (!snapshot->popup || !PairInvitePopupsEnabled() || !LiveInvitation(*snapshot) ||
            !invitation_prompt.Visible(snapshot->ticket)) return;
        const auto center = ImGui::GetMainViewport()->GetCenter();
        ImGui::SetNextWindowPos({center.x, center.y * 0.62F}, ImGuiCond_Always, {0.5F, 0.5F});
        constexpr auto flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoInputs |
            ImGuiWindowFlags_NoCollapse;
        if (ImGui::Begin("Paired invitation", nullptr, flags) && invitation_prompt.Presented(snapshot->ticket, InviteKey::kY, InviteKey::kN)) {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0F);
            ImGui::TextUnformatted(snapshot->prompt.c_str());
            ImGui::PopTextWrapPos();
            ImGui::Separator();
            ImGui::TextUnformatted("Y to accept   N to decline");
        }
        ImGui::End();
    }
}
