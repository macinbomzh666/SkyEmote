// SPDX-License-Identifier: MIT
#include "PairClock.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <algorithm>
#include <bit>
#include <future>
#include <memory>
#include <thread>

#pragma comment(lib, "ws2_32.lib")

namespace SkyEmote::PairClock
{
    namespace
    {
        using namespace std::chrono;
        using namespace std::chrono_literals;

        Reading Now()
        {
            return {floor<Micros>(system_clock::now().time_since_epoch()), steady_clock::now()};
        }

        std::uint64_t Timestamp(Micros utc)
        {
            constexpr auto epoch = 2208988800ULL;
            const auto whole = floor<seconds>(utc);
            const auto fraction = static_cast<std::uint64_t>((utc - whole).count());
            return ((epoch + whole.count()) << 32) | ((fraction << 32) / 1000000);
        }

        std::uint64_t ReadStamp(std::span<const std::uint8_t> bytes, std::size_t offset)
        {
            std::uint64_t stamp{};
            for (const auto byte : bytes.subspan(offset, 8)) stamp = (stamp << 8) | byte;
            return stamp;
        }

        // Subtract in unsigned 32.32 fixed point before interpreting the sign.
        // This also handles replies spanning the NTP seconds rollover in 2036.
        Micros Difference(std::uint64_t a, std::uint64_t b)
        {
            const auto ticks = std::bit_cast<std::int64_t>(a - b);
            return Micros{static_cast<std::int64_t>(static_cast<double>(ticks) * (1000000.0 / 4294967296.0))};
        }

        bool Continuous(Reading before, Reading after, Micros tolerance)
        {
            const auto elapsed = duration_cast<Micros>(after.steady - before.steady);
            return elapsed >= 0us && abs(after.utc - before.utc - elapsed) <= tolerance;
        }

        std::optional<Sample> Query(const char* host, const char* service, unsigned attempt)
        {
            addrinfo hints{};
            hints.ai_socktype = SOCK_DGRAM;
            hints.ai_protocol = IPPROTO_UDP;
            hints.ai_flags = AI_NUMERICSERV;
            addrinfo* addresses{};
            if (getaddrinfo(host, service, &hints, &addresses)) return {};
            const std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> list(addresses, freeaddrinfo);
            // UDP connect can succeed on an unreachable route. Rotate the first
            // address on later probes even when DNS keeps returning the same list.
            auto* address = list.get();
            if (!address) return {};
            const auto next = [&] { return address->ai_next ? address->ai_next : list.get(); };
            for (unsigned i = 0; i < attempt; ++i) address = next();
            const auto* first = address;
            do {
                const auto handle = socket(address->ai_family, SOCK_DGRAM, IPPROTO_UDP);
                if (handle == INVALID_SOCKET) continue;
                struct CloseSocket
                {
                    SOCKET handle;
                    ~CloseSocket() { closesocket(handle); }
                } close{handle};
                // A connected UDP socket accepts replies only from this time server.
                if (connect(handle, address->ai_addr, static_cast<int>(address->ai_addrlen))) continue;
                const DWORD timeout_ms = 1200;
                if (setsockopt(handle, SOL_SOCKET, SO_RCVTIMEO,
                    reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms))) continue;
                const auto sent = Now();
                const auto packet = Request(sent.utc);
                if (send(handle, reinterpret_cast<const char*>(packet.data()), sizeof(packet), 0) != sizeof(packet))
                    return {};
                Packet reply{};
                const auto length = recv(handle, reinterpret_cast<char*>(reply.data()), sizeof(reply), 0);
                const auto received = Now();
                if (length != sizeof(reply)) return {};
                return Decode(reply, sent, received);
            } while ((address = next()) != first);
            return {};
        }

        Replies Probe(unsigned attempt)
        {
            WSADATA data{};
            if (WSAStartup(MAKEWORD(2, 2), &data)) return {};
            struct Cleanup { ~Cleanup() { WSACleanup(); } } cleanup;
            // Each index identifies one provider across all three rounds.
            return {Query("time.google.com", "123", attempt),
                    Query("time.cloudflare.com", "123", attempt),
                    Query("ntp.tencent.com", "123", attempt)};
        }

        // Only the game thread owns this state. The worker returns plain sample data.
        Correction correction;
        std::future<Replies> pending;
        steady_clock::time_point next_check{};
        unsigned attempts{};
    }

    Packet Request(Micros utc)
    {
        Packet request{};
        request[0] = 0x23; // NTPv4 client
        const auto timestamp = Timestamp(utc);
        for (unsigned i = 0; i < 8; ++i)
            request[47 - i] = static_cast<std::uint8_t>(timestamp >> (i * 8));
        return request;
    }

    std::optional<Sample> Decode(std::span<const std::uint8_t> reply, Reading sent, Reading received)
    {
        if (reply.size() != Packet{}.size() || (reply[0] >> 6) == 3 || (reply[0] & 0x3f) != 0x24 ||
            reply[1] == 0 || reply[1] > 15 || !Continuous(sent, received, 20ms)) return {};
        const auto origin = ReadStamp(reply, 24);
        const auto arrival = ReadStamp(reply, 32);
        const auto departure = ReadStamp(reply, 40);
        if (origin != Timestamp(sent.utc) || !arrival || !departure) return {};
        const auto processing = Difference(departure, arrival);
        const auto elapsed = duration_cast<Micros>(received.steady - sent.steady);
        if (processing < 0us || processing > elapsed + 1ms || elapsed > 1s) return {};
        const auto delay = std::max(0us, elapsed - processing);
        const auto offset = (Difference(arrival, origin) + Difference(departure, Timestamp(received.utc))) / 2;
        if (abs(offset) > 24h) return {};
        return Sample{received, offset, delay};
    }

    void Correction::Observe(const Replies& replies)
    {
        // Confirm two of three per provider. Choose one fast exchange without
        // averaging providers that may handle leap seconds differently.
        std::optional<Sample> best;
        for (std::size_t i = 0; i < replies.size(); ++i) {
            const auto& sample = replies[i];
            if (!sample) continue;
            for (const auto& round : previous) {
                const auto& prior = round[i];
                if (!prior || sample->received.steady - prior->received.steady > 2min ||
                    !Continuous(prior->received, sample->received, 50ms) ||
                    abs(prior->offset - sample->offset) > 50ms) continue;
                const auto& faster = sample->delay <= prior->delay ? sample : prior;
                if (!best || faster->delay < best->delay) best = faster;
            }
        }
        if (best) confirmed = best;
        previous[1] = previous[0];
        previous[0] = replies;
    }

    std::optional<Micros> Correction::Offset(Reading now) const
    {
        if (!confirmed || now.steady - confirmed->received.steady > 30min ||
            !Continuous(confirmed->received, now, 50ms)) return {};
        return confirmed->offset;
    }

    std::optional<Micros> Poll()
    {
        const auto now = Now();
        if (pending.valid()) {
            if (pending.wait_for(0s) != std::future_status::ready) return correction.Offset(now);
            Replies replies{};
            try {
                replies = pending.get();
            } catch (const std::exception&) {
                // A failed worker has the same effect as an unanswered request.
            }
            if (++attempts == 3) {
                attempts = 0;
                next_check = now.steady + 15min;
            } else {
                next_check = now.steady + 16s;
            }
            for (auto& sample : replies) {
                if (sample && now.steady - sample->received.steady > 10s) sample.reset();
            }
            correction.Observe(replies);
            return correction.Offset(now);
        }
        if (now.steady < next_check) return correction.Offset(now);
        try {
            std::packaged_task<Replies()> task([attempt = attempts] { return Probe(attempt); });
            auto result = task.get_future();
            std::thread(std::move(task)).detach();
            pending = std::move(result);
        } catch (const std::exception&) {
            next_check = now.steady + 15min;
        }
        return correction.Offset(now);
    }

    milliseconds UtcMilliseconds()
    {
        const auto now = Now();
        return floor<milliseconds>(now.utc + correction.Offset(now).value_or(0us));
    }
}
