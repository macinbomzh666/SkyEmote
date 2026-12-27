// SPDX-License-Identifier: MIT
#pragma once

#include "ActorTarget.h"
#include "Pack.h"
#include "PlayerHubPing.h"
#include "PoseClip.h"

#include <RE/N/NiPoint3.h>
#include <array>
#include <functional>

namespace RE { class Actor; template <class T> class NiPointer; }

namespace SkyEmote
{
    struct PlaybackView;

    struct LocalPairRole
    {
        ActorTarget target;
        PoseClip clip;
        PlaybackOptions options;
        bool draw = false;
    };

    struct LocalPairMark
    {
        RE::NiPoint3 position;
        float heading{};
    };
    using LocalPairPlacement = std::function<std::array<LocalPairMark, 2>(const RE::Actor&)>;

    // Called on the game thread under playback_state_mutex after dispatch.
    RE::NiPointer<RE::Actor> ResolvePlaybackActor(ActorTarget target);
    void PrepareLocalPair(std::string name, LocalPairRole first, LocalPairRole second,
        LocalPairPlacement placement, std::uint64_t request);
    void ReportLocalPairError(ActorTarget target, std::string message);
    void QueueLocalPairCommand(ActorTarget first, ActorTarget second, std::function<void(std::uint64_t)> command);

    void LoadPairedClips(const std::filesystem::path& data, std::vector<PackError>& errors);
    void SetPairingReady(bool ready);
    void QueuePairingUpdate();
    bool CancelPairing();
    bool PairedEmotesAvailable();
    bool IsPlayerHubPeer(RE::Actor& actor);
    void PlaceNpcInFrontOfPlayer(RE::Actor& npc, const RE::Actor& player);
    void DrawPairedEmotes(ActorTarget first, const PlaybackView& actors);
    bool PairInvitePopupVisible();
    bool RoutePairInviteKey(unsigned code);
    void ClearPairInviteKeys();
    bool PairInvitePopupsEnabled();
    void SetPairInvitePopupsEnabled(bool enabled);
    int PairRoundTripMs();
    double PairedUplinkSeconds();
    void SetPairRoundTripMs(int milliseconds);
    void DrawPairInvite();
    void DrawMenuPairInvite();
}
