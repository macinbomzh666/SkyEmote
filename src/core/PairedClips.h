// SPDX-License-Identifier: MIT
#pragma once

#include "Pack.h"
#include "PoseClip.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace SkyEmote::Pairing
{
    constexpr bool PlaysAlternatePart(bool inviter_picked_alternate, bool is_inviter)
    {
        return is_inviter ? inviter_picked_alternate : !inviter_picked_alternate;
    }

    enum class Clip : std::uint32_t {
        Hug, HighFive, FistBump, Flamenco, TogetherNow, DoTheTwist, HeartDote, Salsa, Tango, Waltz, Samba,
        Feed = 11, UnarmedFinisher = 12, OneHandedFinisher, TwoHandedFinisher, DualWieldFinisher
    };

    inline constexpr float PairRadius = 600.0F;
    inline constexpr unsigned PackBit = 0x10000000U;
    constexpr bool IsPackClip(Clip clip)
    {
        return (static_cast<unsigned>(clip) & 0xF0000000U) == PackBit;
    }

    constexpr bool IsFinisher(Clip clip)
    {
        return clip >= Clip::UnarmedFinisher && clip <= Clip::DualWieldFinisher;
    }

    enum class Part { Emote, VanillaAction, FinisherReceiver, ArmedFinisher };

    constexpr Part PlaybackPart(Clip clip, bool alternate)
    {
        if (IsFinisher(clip) && alternate) return Part::FinisherReceiver;
        switch (clip) {
        case Clip::Feed:
        case Clip::UnarmedFinisher: return Part::VanillaAction;
        case Clip::OneHandedFinisher:
        case Clip::TwoHandedFinisher:
        case Clip::DualWieldFinisher: return Part::ArmedFinisher;
        default: return Part::Emote;
        }
    }

    constexpr bool ReadyEquippedWeapon(Part part, bool equipped)
    {
        return part == Part::ArmedFinisher && equipped;
    }

    using Parts = std::array<std::shared_ptr<const PoseClip>, 2>;

    struct HeightFit
    {
        std::array<float, 2> reference;
        float range;
        std::array<Parts, 2> variants{};
    };

    struct Formation
    {
        float scale;
        float difference;
    };

    Formation MeasureFormation(const HeightFit& fit, std::array<float, 2> scales);
    PoseClip FitRole(const PoseClip& source, const HeightFit& fit, Formation formation, unsigned role);

    struct Candidate
    {
        Clip code;
        std::string name;
        std::string id;
        std::string other;
        float right;
        float forward;
        float turn = 180.0F;
        bool loop = false;
        bool alternate_leads = false;
        std::string pack = "playerhub-paired";
        std::string pack_name = "PlayerHub";
        std::array<std::string, 2> roles{};
        std::optional<HeightFit> height_fit{};
    };

    inline const std::array candidates{
        Candidate{Clip::Hug, "Hug", {}, {}, 0.0F, 52.0F},
        Candidate{Clip::HighFive, "High Five", "high-five", {}, -16.0F, 110.0F},
        Candidate{Clip::FistBump, "Fist Bump", "fist-bump", {}, 22.7F, 112.0F},
        Candidate{Clip::Flamenco, "Flamenco", "flamenco-m", "flamenco-f", 0.0F, 120.0F, 180.0F, true},
        Candidate{Clip::TogetherNow, "Together Now!", "together-now-m", "together-now-f", -80.0F, 0.0F, 0.0F, true},
        Candidate{Clip::DoTheTwist, "Do the Twist", "do-the-twist-m", "do-the-twist-f", 0.0F, 92.0F, 180.0F, true},
        Candidate{Clip::HeartDote, "Love Heart / Dote", "love-heart", "dote", 0.0F, 88.0F},
        // Starting formation measured from the shared motion capture tracks.
        Candidate{Clip::Salsa, "Salsa", "salsa-leader", "salsa-follower", -73.00F, 105.83F, 95.40F, true},
        Candidate{Clip::Tango, "Tango", "tango-leader", "tango-follower", 17.53F, 8.51F, -113.43F, true},
        Candidate{Clip::Waltz, "Waltz", "waltz-leader", "waltz-follower", 11.14F, 13.32F, 164.72F, true, true},
        Candidate{Clip::Samba, "Samba", "samba-leader", "samba-follower", 47.36F, -42.01F, -8.67F, true},
        // Initial separation from the vanilla PairedRoot role transforms.
        Candidate{Clip::Feed, "Feed", "vampire-feed", "vampire-feed-partner", 1.98F, 52.83F},
        Candidate{Clip::UnarmedFinisher, "Unarmed Finisher", "unarmed-finisher", "unarmed-finisher-receiver", 1.98F, 55.85F},
        Candidate{Clip::OneHandedFinisher, "One-Handed Finisher", "one-handed-finisher", "one-handed-finisher-receiver", 0.0F, 72.81F},
        Candidate{Clip::TwoHandedFinisher, "Two-Handed Overhead Crush", "two-handed-finisher", "two-handed-finisher-receiver", 0.0F, 90.72F},
        Candidate{Clip::DualWieldFinisher, "Dual-Blade Combo", "dual-wield-finisher", "dual-wield-finisher-receiver", 0.0F, 77.70F}
    };

    struct PairedCatalogue
    {
        std::vector<Candidate> entries;
        std::map<Clip, Parts> clips;
    };

    PairedCatalogue LoadPairedPacks(const std::filesystem::path& data, std::vector<PackError>& errors);

    constexpr bool UsesVanillaPair(Clip clip)
    {
        return clip == Clip::Feed || IsFinisher(clip);
    }

    constexpr std::array<const char*, 2> PartNames(const Candidate& candidate)
    {
        if (candidate.code == Clip::Feed) return {"Feeder", "Partner"};
        if (IsFinisher(candidate.code)) return {"Performer", "Receiver"};
        if (!candidate.roles[0].empty()) return {candidate.roles[0].c_str(), candidate.roles[1].c_str()};
        if (candidate.other.empty()) return {"", ""};
        if (candidate.alternate_leads) return {"Follower", "Leader"};
        if (candidate.loop || IsPackClip(candidate.code)) return {"Leader", "Follower"};
        return {"Love Heart", "Dote"};
    }

    inline std::string Invitation(std::string_view peer, const Candidate& candidate, bool alternate)
    {
        const auto role = PartNames(candidate)[alternate];
        std::string question = "Join ";
        question += peer;
        question += " for ";
        if (IsPackClip(candidate.code) && candidate.pack_name != candidate.name) question += candidate.pack_name + " / ";
        question += candidate.name;
        if (*role) {
            question += " as ";
            question += role;
        }
        return question + '?';
    }
}
