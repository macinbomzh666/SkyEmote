// SPDX-License-Identifier: MIT
#include "DirectPose.h"
#include "PairSignal.h"
#include "PoseClip.h"

#include <RE/Skyrim.h>
#include <REX/W32/KERNEL32.h>
#include <SKSE/SKSE.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace SkyEmote
{
    PoseEditorState GetPoseEditorState()
    {
        using Query = std::uint32_t (*)() noexcept;
        static const auto query = []() -> Query {
            const auto module = REX::W32::GetModuleHandleW(L"GModPose.dll");
            return module ? reinterpret_cast<Query>(REX::W32::GetProcAddress(module, "GModPose_GetEditorStateV1")) : nullptr;
        }();
        const auto flags = query ? query() : 0U;
        if (!(flags & 1U)) return PoseEditorState::Closed;
        return flags & 2U ? PoseEditorState::EditingFace : PoseEditorState::Holding;
    }

    namespace
    {
        constexpr std::string_view center_name = "NPC COM [COM ]";
        std::atomic<bool> installed{false};
        std::atomic<bool> has_bindings{false};

        struct BoundBone
        {
            std::uint32_t index;
            std::optional<std::size_t> track;
            RE::NiTransform* previous_slot{};
            RE::NiTransform previous{};
            RE::NiTransform applied{};
        };

        struct PoseBinding
        {
            RE::NiPointer<RE::NiAVObject> root;
            RE::NiPointer<RE::NiAVObject> center_parent;
            const RE::BShkbAnimationGraph* graph{};
            const RE::hkaSkeleton* skeleton{};
            std::uint32_t bone_count{};
            std::vector<BoundBone> bones;
            std::vector<PoseSample> sampled;
            std::optional<RE::NiPoint3> world_offset;
            bool active{};
            bool player{};
            bool primed{};
        };

        // The two animation copy sites can run on animation workers.
        std::mutex pose_mutex;
        std::unordered_map<const RE::NiAVObject*, PoseBinding> bindings;
        struct PartnerPose
        {
            PoseBinding binding;
            std::shared_ptr<const PoseClip> clip;
            Pairing::Clock::time_point start{};
            Pairing::Clock::time_point next_check{};
            Pairing::Clock::time_point previous_copy{};
            Pairing::Clock::time_point local_sampled{};
            std::optional<Pairing::Clock::time_point> last_progress;
            double last_progress_phase{};
            std::vector<std::size_t> probes;
            std::vector<PoseSample> comparison;
            std::array<RE::NiMatrix3, 8> previous_rotations{};
            RE::NiPoint3 previous_center{};
            bool loop{};
            bool track_phase{};
            bool have_baseline{};
            bool showing{};
            float blend{};
        };
        PartnerPose partner_pose;
        std::atomic<const RE::NiAVObject*> partner_root{nullptr};

        struct LoadBone
        {
            std::size_t channel;
            std::uint32_t index;
            RE::NiMatrix3 base;
            RE::NiTransform* last_slot{};
            RE::NiMatrix3 before;
            RE::NiMatrix3 written;
        };

        struct LoadCenter
        {
            Pairing::LoadTranslation base;
            Pairing::LoadTranslation before{};
            Pairing::LoadTranslation written{};
        };

        struct NudgeBinding
        {
            RE::NiPointer<RE::NiAVObject> root;
            const RE::BShkbAnimationGraph* graph{};
            const RE::hkaSkeleton* skeleton{};
            std::uint32_t center{};
            RE::NiTransform* last_slot{};
            float before{};
            float written{};
            std::optional<bool> mark;
            float initial_x{};
            bool calibrating{true};
            std::vector<LoadBone> load_bones;
            std::optional<LoadCenter> load_center;
            Pairing::LoadPose load{};
        };

        NudgeBinding nudge;
        std::atomic<const RE::NiAVObject*> nudge_root{nullptr};

        const RE::hkaSkeleton* Skeleton(const RE::BShkbAnimationGraph& graph)
        {
            const auto* setup = graph.characterInstance.setup.get();
            return setup ? setup->animationSkeleton.get() : nullptr;
        }

        RE::NiTransform* BoneLocal(const RE::BShkbAnimationGraph::BoneNodeEntry& entry)
        {
            auto* node = entry.node;
            if (!node) return nullptr;
            if (static_cast<std::int32_t>(entry.unk08) < 0) return &node->local;
            auto& tree = static_cast<RE::BSFlattenedBoneTree*>(node)->GetRuntimeData();
            if (!tree.boneEntries || entry.unk08 >= tree.numBones) return nullptr;
            auto& slot = tree.boneEntries[entry.unk08];
            return slot.node ? &slot.node->local : &slot.local;
        }

        std::string_view BoneName(const RE::hkaSkeleton& skeleton, std::uint32_t index)
        {
            const auto* name = skeleton.bones[static_cast<std::int32_t>(index)].name.c_str();
            return name ? std::string_view(name) : std::string_view{};
        }

        // PlayerHub 3.2 humanoid rotations, excluding the optional Weapon and Shield nodes.
        constexpr std::array<std::string_view, Pairing::LoadBoneCount> load_names{
            center_name, "NPC Pelvis [Pelv]", "NPC L Thigh [LThg]", "NPC L Calf [LClf]",
            "NPC L Foot [Lft ]", "NPC L Toe0 [LToe]", "NPC R Thigh [RThg]", "NPC R Calf [RClf]",
            "NPC R Foot [Rft ]", "NPC R Toe0 [RToe]", "NPC Spine [Spn0]", "NPC Spine1 [Spn1]",
            "NPC Spine2 [Spn2]", "NPC Neck [Neck]", "NPC Head [Head]", "NPC L Clavicle [LClv]",
            "NPC L UpperArm [LUar]", "NPC L Forearm [LLar]", "NPC L Hand [LHnd]", "NPC R Clavicle [RClv]",
            "NPC R UpperArm [RUar]", "NPC R Forearm [RLar]", "NPC R Hand [RHnd]", "NPC L ForearmTwist1 [LLt1]",
            "NPC L ForearmTwist2 [LLt2]", "NPC L UpperarmTwist1 [LUt1]", "NPC L UpperarmTwist2 [LUt2]",
            "NPC R ForearmTwist1 [RLt1]", "NPC R ForearmTwist2 [RLt2]", "NPC R UpperarmTwist1 [RUt1]",
            "NPC R UpperarmTwist2 [RUt2]", "NPC L Finger00 [LF00]", "NPC L Finger01 [LF01]",
            "NPC L Finger02 [LF02]", "NPC L Finger10 [LF10]", "NPC L Finger11 [LF11]", "NPC L Finger12 [LF12]",
            "NPC L Finger20 [LF20]", "NPC L Finger21 [LF21]", "NPC L Finger22 [LF22]", "NPC L Finger30 [LF30]",
            "NPC L Finger31 [LF31]", "NPC L Finger32 [LF32]", "NPC L Finger40 [LF40]", "NPC L Finger41 [LF41]",
            "NPC L Finger42 [LF42]", "NPC R Finger00 [RF00]", "NPC R Finger01 [RF01]", "NPC R Finger02 [RF02]",
            "NPC R Finger10 [RF10]", "NPC R Finger11 [RF11]", "NPC R Finger12 [RF12]", "NPC R Finger20 [RF20]",
            "NPC R Finger21 [RF21]", "NPC R Finger22 [RF22]", "NPC R Finger30 [RF30]", "NPC R Finger31 [RF31]",
            "NPC R Finger32 [RF32]", "NPC R Finger40 [RF40]", "NPC R Finger41 [RF41]", "NPC R Finger42 [RF42]"};

        auto LoadBoneIndices(const RE::BShkbAnimationGraph& graph, const RE::hkaSkeleton& skeleton)
        {
            std::array<std::optional<std::uint32_t>, load_names.size()> indices{};
            const auto count = std::min(graph.boneNodes.size(), static_cast<std::uint32_t>(skeleton.bones.size()));
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto name = std::ranges::find(load_names, BoneName(skeleton, i));
                if (name == load_names.end()) continue;
                auto& index = indices[static_cast<std::size_t>(name - load_names.begin())];
                if (!index) index = i;
            }
            return indices;
        }

        const auto& LoadOffsets()
        {
            static const auto offsets = [] {
                std::array<std::array<RE::NiMatrix3, 27>, Pairing::LoadRotationDegrees.size()> result{};
                for (std::size_t group = 0; group < result.size(); ++group) {
                    const auto step = Pairing::LoadRotationDegrees[group] * std::numbers::pi_v<float> / 180.0F;
                    for (int i = 0; i < static_cast<int>(result[group].size()); ++i) {
                        result[group][i].SetEulerAnglesXYZ((i % 3 - 1) * step,
                            (i / 3 % 3 - 1) * step, (i / 9 - 1) * step);
                    }
                }
                return result;
            }();
            return offsets;
        }

        RE::NiMatrix3 LoadRotationBasis(const RE::NiMatrix3& rotation, std::size_t channel)
        {
            const RE::NiQuaternion q(rotation);
            const auto base = Pairing::CalibrateLoadRotation({q.x, q.y, q.z, q.w}, Pairing::LoadRotationGroup(channel));
            return RE::NiQuaternion(base[3], base[0], base[1], base[2]).ToRotation();
        }

        float RotationDistance(const RE::NiMatrix3& a, const RE::NiMatrix3& b)
        {
            float sum = 0.0F;
            for (unsigned row = 0; row < 3; ++row) {
                for (unsigned column = 0; column < 3; ++column) {
                    const auto diff = a.entry[row][column] - b.entry[row][column];
                    sum += diff * diff;
                }
            }
            return sum;
        }

        bool BelowCenter(const RE::hkaSkeleton& skeleton, std::int32_t bone, std::int32_t center)
        {
            while (bone > center && bone < skeleton.parentIndices.size()) {
                const auto parent = skeleton.parentIndices[bone];
                if (parent >= bone) return false;
                bone = parent;
            }
            return bone == center;
        }

        void RemoveBinding(const RE::NiAVObject* root)
        {
            bindings.erase(root);
            has_bindings.store(!bindings.empty());
        }

        bool SameGraph(const PoseBinding& target, const RE::BShkbAnimationGraph& graph)
        {
            return target.graph == &graph && target.skeleton == Skeleton(graph) &&
                target.bone_count == graph.boneNodes.size();
        }

        bool BindPose(PoseBinding& target, RE::BShkbAnimationGraph& graph, RE::NiAVObject* root, const PoseClip& clip)
        {
            const auto* skeleton = Skeleton(graph);
            if (!skeleton) return false;
            const auto count = std::min(graph.boneNodes.size(), static_cast<std::uint32_t>(skeleton->bones.size()));
            std::uint32_t center = 0;
            while (center < count && BoneName(*skeleton, center) != center_name) ++center;
            if (center == count || !BoneLocal(graph.boneNodes[center])) return false;
            if (!SameGraph(target, graph) || target.root.get() != root) {
                target = {};
                target.root.reset(root);
                static const RE::BSFixedString skeleton_root("NPC Root [Root]");
                target.center_parent.reset(root->GetObjectByName(skeleton_root));
                target.graph = &graph;
                target.skeleton = skeleton;
                target.bone_count = graph.boneNodes.size();
                for (auto i = center; i < count; ++i) {
                    if (BelowCenter(*skeleton, static_cast<std::int32_t>(i), static_cast<std::int32_t>(center)))
                        target.bones.push_back({i, std::nullopt});
                }
            }
            std::unordered_map<std::string_view, std::size_t> tracks;
            for (std::size_t i = 0; i < clip.tracks.size(); ++i) tracks.emplace(clip.tracks[i].bone, i);
            bool mapped = false;
            for (auto& bone : target.bones) {
                const auto track = tracks.find(BoneName(*skeleton, bone.index));
                const bool found = track != tracks.end() && BoneLocal(graph.boneNodes[bone.index]);
                bone.track = found ? std::optional{track->second} : std::nullopt;
                mapped |= found;
            }
            if (!mapped) return false;
            target.sampled.resize(clip.tracks.size());
            clip.Sample(0.0, false, target.sampled);
            target.world_offset.reset();
            target.active = true;
            return true;
        }

        void RestorePose(RE::BShkbAnimationGraph& graph, PoseBinding& target)
        {
            for (auto& bone : target.bones) {
                auto* local = BoneLocal(graph.boneNodes[bone.index]);
                if (local && local == bone.previous_slot && *local == bone.applied) *local = bone.previous;
                bone.previous_slot = nullptr;
            }
        }

        void WritePose(RE::BShkbAnimationGraph& graph, PoseBinding& target, float blend = 1.0F)
        {
            for (auto& bone : target.bones) {
                if (!bone.track) continue;
                auto* local = BoneLocal(graph.boneNodes[bone.index]);
                if (!local) continue;
                bone.previous = *local;
                bone.previous_slot = local;
                const auto& pose = target.sampled[*bone.track];
                const auto& q = pose.rotation;
                RE::NiPoint3 translation{pose.translation[0], pose.translation[1], pose.translation[2]};
                if (&bone == &target.bones.front() && target.world_offset && target.center_parent) {
                    const auto& parent = target.center_parent->world;
                    if (std::isfinite(parent.scale) && parent.scale > 0.0F) {
                        // Offset the sampled pose without changing the clip's own motion.
                        translation += parent.rotate.Transpose() * (*target.world_offset / parent.scale);
                    }
                }
                if (blend == 1.0F) {
                    local->translate = translation;
                    local->rotate = RE::NiQuaternion(q[3], q[0], q[1], q[2]).ToRotation();
                } else {
                    local->translate += (translation - local->translate) * blend;
                    const RE::NiQuaternion original(local->rotate);
                    const auto dot = original.x * q[0] + original.y * q[1] + original.z * q[2] + original.w * q[3];
                    const auto sign = dot < 0.0F ? -1.0F : 1.0F;
                    const auto x = std::lerp(original.x, sign * q[0], blend);
                    const auto y = std::lerp(original.y, sign * q[1], blend);
                    const auto z = std::lerp(original.z, sign * q[2], blend);
                    const auto w = std::lerp(original.w, sign * q[3], blend);
                    const auto inv_length = 1.0F / std::sqrt(x * x + y * y + z * z + w * w);
                    local->rotate = RE::NiQuaternion(w * inv_length, x * inv_length, y * inv_length, z * inv_length).ToRotation();
                }
                bone.applied = *local;
            }
        }

        void ApplyPose(RE::BShkbAnimationGraph& graph)
        {
            std::scoped_lock lock(pose_mutex);
            const auto found = bindings.find(graph.rootNode);
            if (found == bindings.end()) return;
            auto& binding = found->second;
            if (&graph != binding.graph) return;
            if (!SameGraph(binding, graph)) {
                RemoveBinding(graph.rootNode);
                return;
            }
            if (binding.player && GetPoseEditorState() != PoseEditorState::Closed) return;
            RestorePose(graph, binding);
            if (binding.active) WritePose(graph, binding);
            else if (!binding.primed) RemoveBinding(graph.rootNode);
        }

        bool HasActiveBinding(const RE::NiAVObject* root)
        {
            const auto found = bindings.find(root);
            return found != bindings.end() && found->second.active;
        }

        void ClearPartner()
        {
            partner_root.store(nullptr);
            partner_pose = {};
        }

        bool PartnerPoseMatches(RE::BShkbAnimationGraph& graph, PartnerPose& partner, Pairing::Clock::time_point now)
        {
            using namespace std::chrono_literals;
            auto& target = partner.binding;
            const auto* center = BoneLocal(graph.boneNodes[target.bones.front().index]);
            if (!center || !target.bones.front().track) return false;
            std::array<RE::NiMatrix3, 8> observed{};
            for (std::size_t i = 0; i < partner.probes.size(); ++i) {
                const auto& probe = target.bones[partner.probes[i]];
                const auto* local = BoneLocal(graph.boneNodes[probe.index]);
                if (!local) return false;
                observed[i] = local->rotate;
            }

            const auto elapsed = std::chrono::duration<double>(now - partner.start).count();
            std::optional<double> matched_phase;
            float best_error{};
            for (int i = -1; i <= 18; ++i) {
                const auto phase = std::max(0.0, elapsed - .05 * i);
                partner.clip->Sample(phase, partner.loop, partner.comparison);
                const auto& t = partner.comparison[*target.bones.front().track].translation;
                const RE::NiPoint3 position{t[0], t[1], t[2]};
                auto delta = position - center->translate;
                // The sender's local floor offset is independent of the receiver's view.
                if (target.world_offset) {
                    if (target.center_parent) delta = target.center_parent->world.rotate * delta;
                    delta.z = 0.0F;
                }
                const auto distance = delta.SqrLength();
                if (distance > 144.0F) continue;
                std::size_t agreeing = 0;
                auto error = distance / 144.0F;
                for (std::size_t j = 0; j < partner.probes.size(); ++j) {
                    const auto& q = partner.comparison[*target.bones[partner.probes[j]].track].rotation;
                    const auto expected = RE::NiQuaternion(q[3], q[0], q[1], q[2]).ToRotation();
                    const auto rotation = RotationDistance(expected, observed[j]);
                    agreeing += rotation < .25F;
                    error += rotation;
                }
                if (agreeing + 1 < partner.probes.size()) continue;
                // For a staged action, a moving pose needs to match the later
                // part of the clip before it can authorize the receiver's fall.
                if (!matched_phase || error < best_error) {
                    matched_phase = phase;
                    best_error = error;
                }
                if (!partner.track_phase) break;
            }
            if (!matched_phase) return false;

            if (!partner.have_baseline) {
                partner.have_baseline = true;
            } else {
                std::size_t moving = 0;
                for (std::size_t i = 0; i < partner.probes.size(); ++i)
                    moving += RotationDistance(observed[i], partner.previous_rotations[i]) > .0015F;
                const auto distance = (center->translate - partner.previous_center).SqrLength();
                if (moving < 2 && distance < .6F) return true;
                partner.last_progress = now;
                partner.last_progress_phase = *matched_phase;
            }
            partner.previous_rotations = observed;
            partner.previous_center = center->translate;
            return true;
        }

        void ApplyPartnerPose(RE::BShkbAnimationGraph& graph)
        {
            using namespace std::chrono_literals;
            std::scoped_lock lock(pose_mutex);
            auto& partner = partner_pose;
            auto& target = partner.binding;
            if (graph.rootNode != target.root.get() || &graph != target.graph) return;
            if (!SameGraph(target, graph)) {
                ClearPartner();
                return;
            }
            RestorePose(graph, target);
            if (!target.active) {
                ClearPartner();
                return;
            }
            if (GetPoseEditorState() != PoseEditorState::Closed) {
                partner.last_progress.reset();
                partner.have_baseline = false;
                partner.showing = false;
                partner.blend = 0.0F;
                return;
            }

            const auto now = Pairing::Clock::now();
            if (now - partner.local_sampled > 250ms) {
                partner.last_progress.reset();
                partner.have_baseline = false;
                partner.showing = false;
                partner.blend = 0.0F;
                return;
            }
            const auto delta = std::chrono::duration<float>(now - partner.previous_copy).count();
            const auto blend_step = std::clamp(delta / .14F, 0.0F, 1.0F);
            partner.previous_copy = now;
            if (now >= partner.next_check) {
                partner.next_check = now + 100ms;
                const auto matched = PartnerPoseMatches(graph, partner, now);
                // The observation above follows RestorePose and precedes the
                // redraw. A locally drawn pose cannot authorize a staged fall.
                const auto show = Pairing::MayShowPartnerPose(partner.showing, matched, partner.last_progress, now);
                if (show != partner.showing) {
                    SKSE::log::info("Paired partner pose: {}", show ? "local sync active" : "returned to PlayerHub");
                    partner.showing = show;
                }
            }
            partner.blend = std::clamp(partner.blend + (partner.showing ? blend_step : -blend_step), 0.0F, 1.0F);
            if (partner.blend > 0.0F) WritePose(graph, target, partner.blend);
        }

        RE::NiTransform* RestoreNudge(RE::BShkbAnimationGraph& graph)
        {
            if (nudge.skeleton != Skeleton(graph)) return nullptr;
            for (const auto& bone : nudge.load_bones) {
                if (bone.index >= graph.boneNodes.size()) continue;
                auto* local = BoneLocal(graph.boneNodes[bone.index]);
                if (local && local == bone.last_slot && local->rotate == bone.written) local->rotate = bone.before;
            }
            auto* local = nudge.center < graph.boneNodes.size() ? BoneLocal(graph.boneNodes[nudge.center]) : nullptr;
            if (local && local == nudge.last_slot) {
                if (local->translate.x == nudge.written) local->translate.x = nudge.before;
                if (const auto& center = nudge.load_center) {
                    if (local->translate.y == center->written[0]) local->translate.y = center->before[0];
                    if (local->translate.z == center->written[1]) local->translate.z = center->before[1];
                }
            }
            return local;
        }

        void ClearNudge()
        {
            nudge = {};
            nudge_root.store(nullptr);
        }

        void ApplyNudge(RE::BShkbAnimationGraph& graph)
        {
            const std::scoped_lock lock(pose_mutex);
            if (graph.rootNode != nudge.root.get() || &graph != nudge.graph) return;
            if (nudge.skeleton != Skeleton(graph)) {
                ClearNudge();
                return;
            }
            auto* local = RestoreNudge(graph);
            if (HasActiveBinding(graph.rootNode) || GetPoseEditorState() != PoseEditorState::Closed) {
                ClearNudge();
                return;
            }
            if (!local || !nudge.mark) {
                ClearNudge();
                return;
            }
            nudge.last_slot = local;
            nudge.before = local->translate.x;
            nudge.written = PoseMarker::Encode(nudge.initial_x, nudge.calibrating, *nudge.mark);
            local->translate.x = nudge.written;
            if (auto& center = nudge.load_center) {
                center->before = {local->translate.y, local->translate.z};
                center->written = Pairing::EncodeLoadTranslation(center->base, nudge.load.translation);
                local->translate.y = center->written[0];
                local->translate.z = center->written[1];
            }
            for (auto& bone : nudge.load_bones) {
                bone.last_slot = bone.index < graph.boneNodes.size() ? BoneLocal(graph.boneNodes[bone.index]) : nullptr;
                if (!bone.last_slot) continue;
                bone.before = bone.last_slot->rotate;
                const auto group = Pairing::LoadRotationGroup(bone.channel);
                bone.written = bone.base * LoadOffsets()[group][nudge.load.rotations[bone.channel]];
                bone.last_slot->rotate = bone.written;
            }
        }

        template <unsigned Site>
        struct PoseCopy
        {
            using Function = void(RE::BShkbAnimationGraph*, const std::uint8_t*);
            static inline std::atomic<Function*> original{};

            static void Copy(RE::BShkbAnimationGraph* graph, const std::uint8_t* flags)
            {
                original.load()(graph, flags);
                if (graph && has_bindings.load()) ApplyPose(*graph);
                if (const auto* root = partner_root.load(); graph && root && root == graph->rootNode) ApplyPartnerPose(*graph);
                if (const auto* root = nudge_root.load(); graph && root && root == graph->rootNode) ApplyNudge(*graph);
            }

            static void Install(std::uintptr_t address)
            {
                std::int32_t offset;
                std::memcpy(&offset, reinterpret_cast<const void*>(address + 1), sizeof(offset));
                original.store(reinterpret_cast<Function*>(address + 5 + offset));
                SKSE::GetTrampoline().write_call<5>(address, Copy);
            }
        };
    }

    bool InstallDirectPoseHooks()
    {
        if (installed.load()) return true;
        const auto runtime = REL::Module::get().version();
        if (runtime != SKSE::RUNTIME_SSE_1_5_97 && runtime != SKSE::RUNTIME_SSE_1_6_640 &&
            runtime != SKSE::RUNTIME_SSE_1_6_1170 && runtime != SKSE::RUNTIME_SSE_1_6_1179 &&
            runtime != SKSE::RUNTIME_SSE_1_7_104) return false;
        const REL::Relocation<std::uintptr_t> copy{RELOCATION_ID(62416, 63358), REL::VariantOffset(0x267, 0x319, 0)};
        const REL::Relocation<std::uintptr_t> deferred{RELOCATION_ID(62417, 63359), REL::VariantOffset(0x66, 0x77, 0)};
        const auto text = REL::Module::get().segment(REL::Segment::textx);
        for (const auto site : {copy.address(), deferred.address()}) {
            if (text.size() < 5 || site < text.address() || site - text.address() > text.size() - 5 ||
                *reinterpret_cast<const std::uint8_t*>(site) != 0xE8) {
                SKSE::log::error("Expected skeleton-copy call at Skyrim offset {:#x}",
                    site - REL::Module::get().base());
                return false;
            }
        }
        PoseCopy<0>::Install(copy.address());
        PoseCopy<1>::Install(deferred.address());
        installed.store(true);
        return true;
    }

    bool DirectPoseAvailable()
    {
        return installed.load();
    }

    bool StartDirectPose(RE::Actor& actor, const PoseClip& clip, double sample, bool prime_pair)
    {
        RE::BSAnimationGraphManagerPtr manager;
        if (!DirectPoseAvailable() || !actor.GetAnimationGraphManager(manager) || !manager) return false;
        auto* root = actor.Get3D(false);
        const RE::BSSpinLockGuard graph_lock(manager->GetRuntimeData().updateLock);
        const std::scoped_lock lock(pose_mutex);
        for (const auto& graph : manager->graphs) {
            if (!root || !graph || graph->rootNode != root || graph->holder != &actor) continue;
            auto& binding = bindings[root];
            if (!BindPose(binding, *graph, root, clip)) {
                // Keep a previous binding long enough to restore its bone locals.
                binding.active = false;
                if (!binding.root) RemoveBinding(root);
                return false;
            }
            binding.player = &actor == RE::PlayerCharacter::GetSingleton();
            binding.primed = prime_pair;
            binding.active = !prime_pair;
            if (sample != 0.0) clip.Sample(sample, false, binding.sampled);
            has_bindings.store(true);
            return true;
        }
        return false;
    }

    bool UpdateDirectPose(RE::Actor& actor, const PoseClip& clip, double elapsed, bool loop, std::optional<float> plane_z)
    {
        const auto* root = actor.Get3D(false);
        const std::scoped_lock lock(pose_mutex);
        const auto found = bindings.find(root);
        if (found == bindings.end() || !found->second.active) return false;
        auto& binding = found->second;
        clip.Sample(elapsed, loop, binding.sampled);
        binding.world_offset = plane_z ? std::optional{RE::NiPoint3{0.0F, 0.0F, *plane_z - actor.GetPosition().z}} : std::nullopt;
        return true;
    }

    bool UpdateLocalPairPoses(RE::Actor& first, const PoseClip& first_clip, RE::Actor& second,
        const PoseClip& second_clip, double elapsed, bool loop, const RE::NiPoint3& first_mark, const RE::NiPoint3& second_mark)
    {
        const auto* first_root = first.Get3D(false);
        const auto* second_root = second.Get3D(false);
        const std::scoped_lock lock(pose_mutex);
        const auto a = bindings.find(first_root);
        const auto b = bindings.find(second_root);
        if (a == bindings.end() || b == bindings.end() || (!a->second.active && !a->second.primed) ||
            (!b->second.active && !b->second.primed)) return false;
        first_clip.Sample(elapsed, loop, a->second.sampled);
        second_clip.Sample(elapsed, loop, b->second.sampled);
        // Keep the visual marks fixed even if physics separates the controllers.
        a->second.world_offset = first_mark - first.GetPosition();
        b->second.world_offset = second_mark - second.GetPosition();
        // Publish both roles only after both skeletons and samples are ready.
        a->second.primed = b->second.primed = false;
        a->second.active = b->second.active = true;
        return true;
    }

    bool StartPairedPartnerPose(RE::Actor& actor, std::shared_ptr<const PoseClip> clip, Pairing::Clock::time_point start,
        bool loop, bool track_phase)
    {
        RE::BSAnimationGraphManagerPtr manager;
        auto* root = actor.Get3D(false);
        if (!root || !clip || !actor.GetAnimationGraphManager(manager) || !manager) return false;
        const RE::BSSpinLockGuard graph_lock(manager->GetRuntimeData().updateLock);
        const std::scoped_lock lock(pose_mutex);
        for (const auto& graph : manager->graphs) {
            if (!graph || graph->rootNode != root || graph->holder != &actor) continue;
            auto& partner = partner_pose;
            if (!BindPose(partner.binding, *graph, root, *clip)) return false;
            constexpr std::array<std::string_view, 8> names{
                "NPC Pelvis [Pelv]", "NPC Spine2 [Spn2]", "NPC L Thigh [LThg]", "NPC R Thigh [RThg]",
                "NPC L UpperArm [LUar]", "NPC R UpperArm [RUar]", "NPC L Forearm [LLar]", "NPC R Forearm [RLar]"};
            partner.probes.clear();
            for (std::size_t i = 0; i < partner.binding.bones.size(); ++i) {
                const auto& bone = partner.binding.bones[i];
                if (bone.track && std::ranges::find(names, BoneName(*partner.binding.skeleton, bone.index)) != names.end())
                    partner.probes.push_back(i);
            }
            if (partner.probes.size() < 6) {
                partner.binding.active = false;
                return false;
            }
            partner.clip = std::move(clip);
            partner.loop = loop;
            partner.track_phase = track_phase;
            partner.start = start;
            partner.next_check = start;
            partner.previous_copy = partner.local_sampled = Pairing::Clock::now();
            partner.blend = 0.0F;
            partner.last_progress.reset();
            partner.have_baseline = partner.showing = false;
            partner.comparison.resize(partner.clip->tracks.size());
            partner_root.store(root);
            return true;
        }
        return false;
    }

    bool UpdatePairedPartnerPose(RE::Actor& actor, double elapsed, std::optional<float> plane_z)
    {
        const auto* root = actor.Get3D(false);
        const std::scoped_lock lock(pose_mutex);
        if (!partner_pose.binding.active || !root || partner_pose.binding.root.get() != root) return false;
        partner_pose.clip->Sample(elapsed, partner_pose.loop, partner_pose.binding.sampled);
        partner_pose.binding.world_offset = plane_z ? std::optional{RE::NiPoint3{0.0F, 0.0F, *plane_z - actor.GetPosition().z}} : std::nullopt;
        partner_pose.local_sampled = Pairing::Clock::now();
        return true;
    }

    bool PairedPartnerHasProgress(const RE::Actor& actor, Pairing::Clock::time_point since, double minimum_phase)
    {
        const auto* root = actor.Get3D(false);
        const std::scoped_lock lock(pose_mutex);
        return root && partner_pose.binding.active && partner_pose.binding.root.get() == root &&
            partner_pose.last_progress && *partner_pose.last_progress >= since &&
            partner_pose.last_progress_phase >= minimum_phase;
    }

    void StopPairedPartnerPose()
    {
        const std::scoped_lock lock(pose_mutex);
        partner_pose.binding.active = false;
    }

    void StopDirectPose(const RE::NiAVObject* root, bool discard)
    {
        const std::scoped_lock lock(pose_mutex);
        if (discard) {
            RemoveBinding(root);
        } else if (const auto found = bindings.find(root); found != bindings.end()) {
            // The next copy restores a retained local only if it still matches our last write.
            found->second.primed = false;
            found->second.active = false;
        }
    }

    void DiscardDirectPose()
    {
        const std::scoped_lock lock(pose_mutex);
        bindings.clear();
        has_bindings.store(false);
        ClearPartner();
    }

    bool StartPairSignal(RE::PlayerCharacter& player)
    {
        RE::BSAnimationGraphManagerPtr manager;
        if (!DirectPoseAvailable() || !player.GetAnimationGraphManager(manager) || !manager) return false;
        auto* root = player.Get3D(false);
        if (!root) return false;
        const RE::BSSpinLockGuard graph_lock(manager->GetRuntimeData().updateLock);
        const std::scoped_lock lock(pose_mutex);
        if (HasActiveBinding(root) || (nudge.root.get() == root && nudge.last_slot)) return false;
        for (const auto& graph : manager->graphs) {
            if (!graph || graph->rootNode != root || graph->holder != &player) continue;
            const auto* skeleton = Skeleton(*graph);
            if (!skeleton) return false;
            const auto count = std::min(graph->boneNodes.size(), static_cast<std::uint32_t>(skeleton->bones.size()));
            for (std::uint32_t bone = 0; bone < count; ++bone) {
                if (BoneName(*skeleton, bone) != center_name) continue;
                const auto* center = BoneLocal(graph->boneNodes[bone]);
                if (!center) continue;
                const auto base = Pairing::CalibrateLoadTranslation({center->translate.y, center->translate.z});
                if (!base || !PoseMarker::CanMark(center->translate.x)) return false;
                nudge = {};
                nudge.root = RE::NiPointer<RE::NiAVObject>{root};
                nudge.graph = graph.get();
                nudge.skeleton = skeleton;
                nudge.center = bone;
                nudge.mark = false;
                nudge.initial_x = center->translate.x;
                {
                    nudge.load_center.emplace(LoadCenter{*base});
                    const auto indices = LoadBoneIndices(*graph, *skeleton);
                    for (std::size_t channel = 0; channel < indices.size(); ++channel) {
                        const auto index = indices[channel];
                        if (!index) continue;
                        if (const auto* local = BoneLocal(graph->boneNodes[*index])) {
                            nudge.load_bones.push_back({channel, *index, LoadRotationBasis(local->rotate, channel)});
                        }
                    }
                    nudge.load.rotations.fill(Pairing::NeutralRotation);
                    nudge.load.translation = Pairing::NeutralTranslation;
                }
                nudge_root.store(root);
                return true;
            }
        }
        return false;
    }

    bool SetSignalPayload(const Pairing::LoadPose& pose, bool mark, bool calibrating)
    {
        const std::scoped_lock lock(pose_mutex);
        if (!nudge.mark || nudge.load_bones.empty()) return false;
        nudge.mark = mark;
        nudge.calibrating = calibrating;
        nudge.load = pose;
        return true;
    }

    PoseMarker::Phase ReadPairMarker(RE::Actor& actor)
    {
        const auto* root = actor.Get3D(false);
        RE::BSAnimationGraphManagerPtr manager;
        if (!root || !actor.GetAnimationGraphManager(manager) || !manager) return PoseMarker::Phase::Idle;
        const RE::BSSpinLockGuard graph_lock(manager->GetRuntimeData().updateLock);
        for (const auto& graph : manager->graphs) {
            if (!graph || graph->rootNode != root || graph->holder != &actor) continue;
            const auto* skeleton = Skeleton(*graph);
            if (!skeleton) continue;
            const auto count = std::min(graph->boneNodes.size(), static_cast<std::uint32_t>(skeleton->bones.size()));
            for (std::uint32_t bone = 0; bone < count; ++bone) {
                if (BoneName(*skeleton, bone) != center_name) continue;
                if (const auto* local = BoneLocal(graph->boneNodes[bone])) return PoseMarker::Read(local->translate.x);
            }
        }
        return PoseMarker::Phase::Idle;
    }

    bool ReadSignalPose(RE::Actor& actor, SignalPose& pose)
    {
        const auto* root = actor.Get3D(false);
        RE::BSAnimationGraphManagerPtr manager;
        if (!root || !actor.GetAnimationGraphManager(manager) || !manager) return false;
        const RE::BSSpinLockGuard graph_lock(manager->GetRuntimeData().updateLock);
        for (const auto& graph : manager->graphs) {
            if (!graph || graph->rootNode != root || graph->holder != &actor) continue;
            const auto* skeleton = Skeleton(*graph);
            if (!skeleton) return false;
            pose = {};
            pose.graph = graph.get();
            pose.skeleton = skeleton;
            const auto indices = LoadBoneIndices(*graph, *skeleton);
            for (std::size_t channel = 0; channel < indices.size(); ++channel) {
                if (!indices[channel]) continue;
                const auto* local = BoneLocal(graph->boneNodes[*indices[channel]]);
                if (!local) continue;
                pose.rotations[channel] = local->rotate;
                if (channel == 0) pose.translation = Pairing::LoadTranslation{local->translate.y, local->translate.z};
            }
            return true;
        }
        return false;
    }

    Pairing::LoadPose DecodeSignalPose(const SignalPose& base, const SignalPose& sample)
    {
        Pairing::LoadPose result;
        result.rotations.fill(Pairing::Unreadable);
        if (base.graph != sample.graph || base.skeleton != sample.skeleton) return result;
        if (base.translation && sample.translation) {
            if (const auto calibrated = Pairing::CalibrateLoadTranslation(*base.translation)) {
                result.translation = Pairing::DecodeLoadTranslation(*calibrated, *sample.translation);
            }
        }
        for (std::size_t i = 0; i < result.rotations.size(); ++i) {
            if (!base.rotations[i] || !sample.rotations[i]) continue;
            const auto relative = base.rotations[i]->Transpose() * *sample.rotations[i];
            const auto group = Pairing::LoadRotationGroup(i);
            // Allow for wire quantization and discard blends far from an alphabet point.
            const auto tolerance = Pairing::LoadRotationDegrees[group] * std::numbers::pi_v<float> / 240.0F;
            auto best = 2.0F * tolerance * tolerance;
            const auto& offsets = LoadOffsets()[group];
            for (std::uint8_t code = 0; code < offsets.size(); ++code) {
                const auto distance = RotationDistance(relative, offsets[code]);
                if (distance >= best || !std::isfinite(distance)) continue;
                best = distance;
                result.rotations[i] = code;
            }
        }
        return result;
    }

    void StopPairSignal(RE::PlayerCharacter* player)
    {
        RE::BSAnimationGraphManagerPtr manager;
        const auto* root = nudge_root.load();
        if (root && player && player->Get3D(false) == root && player->GetAnimationGraphManager(manager) && manager) {
            const RE::BSSpinLockGuard graph_lock(manager->GetRuntimeData().updateLock);
            const std::scoped_lock lock(pose_mutex);
            for (const auto& graph : manager->graphs) {
                if (graph && graph.get() == nudge.graph && graph->rootNode == nudge.root.get()) {
                    RestoreNudge(*graph);
                    break;
                }
            }
            ClearNudge();
            return;
        }
        const std::scoped_lock lock(pose_mutex);
        ClearNudge();
    }
}
