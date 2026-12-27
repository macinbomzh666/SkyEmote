// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <map>
#include <optional>

namespace SkyEmote
{
    using ActorTarget = std::uint32_t;
    inline constexpr ActorTarget PlayerTarget = 0;

    // The caller serializes access. A pair issues one request for both targets.
    class ActorRequests
    {
    public:
        std::uint64_t Issue(ActorTarget target, std::optional<ActorTarget> partner = {})
        {
            const auto request = ++sequence_;
            latest_[target] = request;
            if (partner) latest_[*partner] = request;
            return request;
        }

        bool Current(ActorTarget target, std::uint64_t request, std::optional<ActorTarget> partner = {}) const
        {
            const auto found = latest_.find(target);
            return found != latest_.end() && found->second == request && (!partner || Current(*partner, request));
        }

        std::uint64_t CancelAll()
        {
            latest_.clear();
            return ++sequence_;
        }

        void Retire(ActorTarget target) { latest_.erase(target); }

    private:
        std::uint64_t sequence_{};
        std::map<ActorTarget, std::uint64_t> latest_;
    };
}
