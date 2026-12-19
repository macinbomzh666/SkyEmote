// SPDX-License-Identifier: MIT
#pragma once

#include "Pack.h"
#include "PlayerHubPing.h"

namespace SkyEmote
{
    void LoadPairedClips(const std::filesystem::path& data, std::vector<PackError>& errors);
    void SetPairingReady(bool ready);
    void QueuePairingUpdate();
    bool CancelPairing();
    bool PairedEmotesAvailable();
    void DrawPairedEmotes();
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
