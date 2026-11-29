// SPDX-License-Identifier: MIT
#include "DirectPose.h"
#include "PoseClip.h"
#include "PlayerHubAPI.h"

#include <RE/Skyrim.h>
#include <REX/W32/KERNEL32.h>
#include <SKSE/SKSE.h>

#include <atomic>
#include <cstring>
#include <mutex>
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
        std::atomic<const RE::NiAVObject*> observed_root{nullptr};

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
            const RE::BShkbAnimationGraph* graph{};
            const RE::hkaSkeleton* skeleton{};
            std::uint32_t bone_count{};
            std::vector<BoundBone> bones;
            std::vector<PoseSample> sampled;
            bool active{};
        };

        // The two animation copy sites can run on animation workers.
        std::mutex pose_mutex;
        PoseBinding binding;
        PlayerHubAPI::PoseWindowHold stream_hold{};

        void CloseStream()
        {
            if (stream_hold) PlayerHubAPI::Get()->ClosePoseWindow(std::exchange(stream_hold, 0));
        }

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

        bool BelowCenter(const RE::hkaSkeleton& skeleton, std::int32_t bone, std::int32_t center)
        {
            while (bone > center && bone < skeleton.parentIndices.size()) {
                const auto parent = skeleton.parentIndices[bone];
                if (parent >= bone) return false;
                bone = parent;
            }
            return bone == center;
        }

        void ClearBinding()
        {
            observed_root.store(nullptr);
            binding = {};
        }

        bool SameGraph(const RE::BShkbAnimationGraph& graph)
        {
            return binding.graph == &graph && binding.skeleton == Skeleton(graph) &&
                binding.bone_count == graph.boneNodes.size();
        }

        void ApplyPose(RE::BShkbAnimationGraph& graph)
        {
            if (graph.rootNode != observed_root.load() || GetPoseEditorState() != PoseEditorState::Closed) return;
            std::scoped_lock lock(pose_mutex);
            if (graph.rootNode != binding.root.get()) return;
            if (!SameGraph(graph)) {
                // Another graph can share the root while Skyrim is rebuilding the manager.
                if (&graph == binding.graph) ClearBinding();
                return;
            }
            for (auto& bone : binding.bones) {
                auto* local = BoneLocal(graph.boneNodes[bone.index]);
                if (local && local == bone.previous_slot && *local == bone.applied) *local = bone.previous;
                bone.previous_slot = nullptr;
                if (!local || !binding.active || !bone.track) continue;
                bone.previous = *local;
                bone.previous_slot = local;
                const auto& pose = binding.sampled[*bone.track];
                const auto& q = pose.rotation;
                local->translate = {pose.translation[0], pose.translation[1], pose.translation[2]};
                local->rotate = RE::NiQuaternion(q[3], q[0], q[1], q[2]).ToRotation();
                bone.applied = *local;
            }
            if (!binding.active) ClearBinding();
        }

        template <unsigned Site>
        struct PoseCopy
        {
            using Function = void(RE::BShkbAnimationGraph*, const std::uint8_t*);
            static inline std::atomic<Function*> original{};

            static void Copy(RE::BShkbAnimationGraph* graph, const std::uint8_t* flags)
            {
                original.load()(graph, flags);
                if (graph && observed_root.load()) ApplyPose(*graph);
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
        if (runtime != SKSE::RUNTIME_SSE_1_5_97 && runtime != SKSE::RUNTIME_SSE_1_6_1170 &&
            runtime != SKSE::RUNTIME_SSE_1_6_1179 && runtime != SKSE::RUNTIME_SSE_1_7_104) return false;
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

    bool StartDirectPose(RE::PlayerCharacter& player, const PoseClip& clip)
    {
        RE::BSAnimationGraphManagerPtr manager;
        if (!DirectPoseAvailable() || !player.GetAnimationGraphManager(manager) || !manager) return false;
        auto* root = player.Get3D(false);
        const RE::BSSpinLockGuard graph_lock(manager->GetRuntimeData().updateLock);
        const std::scoped_lock lock(pose_mutex);
        for (const auto& graph : manager->graphs) {
            if (!root || !graph || graph->rootNode != root || graph->holder != &player) continue;
            const auto* skeleton = Skeleton(*graph);
            if (!skeleton) return false;
            const auto count = std::min(graph->boneNodes.size(), static_cast<std::uint32_t>(skeleton->bones.size()));
            std::uint32_t center = 0;
            while (center < count && BoneName(*skeleton, center) != center_name) ++center;
            if (center == count || !BoneLocal(graph->boneNodes[center])) return false;
            if (!SameGraph(*graph) || binding.root.get() != root) {
                ClearBinding();
                binding.root.reset(root);
                binding.graph = graph.get();
                binding.skeleton = skeleton;
                binding.bone_count = graph->boneNodes.size();
                for (auto i = center; i < count; ++i) {
                    if (BelowCenter(*skeleton, static_cast<std::int32_t>(i), static_cast<std::int32_t>(center)))
                        binding.bones.push_back({i, std::nullopt});
                }
            }
            std::unordered_map<std::string_view, std::size_t> tracks;
            for (std::size_t i = 0; i < clip.tracks.size(); ++i) tracks.emplace(clip.tracks[i].bone, i);
            bool mapped = false;
            for (auto& bone : binding.bones) {
                const auto track = tracks.find(BoneName(*skeleton, bone.index));
                const bool found = track != tracks.end() && BoneLocal(graph->boneNodes[bone.index]);
                bone.track = found ? std::optional{track->second} : std::nullopt;
                mapped |= found;
            }
            if (!mapped) return false;
            binding.sampled.resize(clip.tracks.size());
            clip.Sample(0.0, false, binding.sampled);
            binding.active = true;
            observed_root.store(root);
            if (!stream_hold) {
                if (auto* hub = PlayerHubAPI::Get()) stream_hold = hub->OpenPoseWindow("SkyEmote");
            }
            return true;
        }
        return false;
    }

    bool UpdateDirectPose(const PoseClip& clip, double elapsed, bool loop)
    {
        const std::scoped_lock lock(pose_mutex);
        if (!binding.active) return false;
        clip.Sample(elapsed, loop, binding.sampled);
        return true;
    }

    void StopDirectPose()
    {
        const std::scoped_lock lock(pose_mutex);
        // The next copy restores a retained local only if it still matches our last write.
        binding.active = false;
        CloseStream();
    }

    void DiscardDirectPose()
    {
        const std::scoped_lock lock(pose_mutex);
        ClearBinding();
        CloseStream();
    }
}
