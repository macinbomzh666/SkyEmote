// SPDX-License-Identifier: MIT
#pragma once

#include "Pack.h"
#include "SkyEmoteSelectionAPI.h"

namespace SkyEmote
{
    void PublishSelectionCatalogue(const PackCatalogue& catalogue, const std::filesystem::path& data,
        bool direct_available, bool (*queue_play)(const Emote&));
    const SkyEmoteSelectionAPI::InterfaceV2* GetSelectionAPI(std::uint32_t requested) noexcept;
}
