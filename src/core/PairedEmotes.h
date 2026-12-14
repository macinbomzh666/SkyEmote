// SPDX-License-Identifier: MIT
#pragma once

#include <filesystem>

namespace SkyEmote
{
    void LoadPairedClips(const std::filesystem::path& data);
    void SetPairingReady(bool ready);
    void QueuePairingUpdate();
    void CancelPairing();
    bool PairedEmotesAvailable();
    void DrawPairedEmotes();
    bool PairInvitePopupVisible();
    bool RoutePairInviteKey(unsigned code);
    void ClearPairInviteKeys();
    bool PairInvitePopupsEnabled();
    void SetPairInvitePopupsEnabled(bool enabled);
    inline constexpr int AutomaticPairRoundTripMs = -1;
    inline constexpr int MaxPairRoundTripMs = 400;
    int PairRoundTripMs();
    double PairedUplinkSeconds();
    void SetPairRoundTripMs(int milliseconds);
    void DrawPairInvite();
    void DrawMenuPairInvite();
}
