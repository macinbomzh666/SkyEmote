// SPDX-License-Identifier: MIT
#include "PlayerHubPing.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")

namespace SkyEmote
{
    namespace
    {
        using namespace std::chrono_literals;
        using Clock = std::chrono::steady_clock;
        using Bytes = std::span<const std::uint8_t>;

        struct Section
        {
            std::uintptr_t address{};
            std::size_t size{};

            bool Contains(std::uintptr_t pointer, std::size_t length) const
            {
                return pointer >= address && length <= size && pointer - address <= size - length;
            }

            std::vector<std::uint8_t> Copy() const
            {
                std::vector<std::uint8_t> bytes(size);
                if (!size || !ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
                        bytes.data(), size, nullptr)) return {};
                return bytes;
            }
        };

        Section FindSection(const char* name)
        {
            const auto module = GetModuleHandleW(L"PlayerHub.dll");
            if (!module) return {};
            const auto base = reinterpret_cast<std::uintptr_t>(module);
            const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
            const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
            const auto sections = IMAGE_FIRST_SECTION(nt);
            for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
                const auto& section = sections[i];
                if (std::strncmp(reinterpret_cast<const char*>(section.Name), name, IMAGE_SIZEOF_SHORT_NAME) == 0)
                    return {base + section.VirtualAddress, section.Misc.VirtualSize};
            }
            return {};
        }

        struct LatencySlots
        {
            std::uintptr_t milliseconds{};
            std::uintptr_t connected{};
        };

        // PlayerHub API v1 only exposes pose holds. Match Network::GetLatency's
        // missing-value check and IsConnected call, allowing both addresses to move.
        LatencySlots FindLatency(Section text, Bytes code, Section data)
        {
            constexpr std::array<std::uint8_t, 3> load{0x48, 0x8b, 0x3d};
            constexpr std::array<std::uint8_t, 10> check{
                0x48, 0x8b, 0xd9, 0x48, 0x83, 0xff, 0xff, 0x74, 0x1e, 0xe8};
            constexpr std::array<std::uint8_t, 14> result{
                0x84, 0xc0, 0x74, 0x15, 0x48, 0x89, 0x3b, 0x48, 0x8b, 0xc3, 0xc6, 0x43, 0x08, 0x01};
            const auto target = [&](std::size_t offset) {
                std::int32_t displacement;
                std::memcpy(&displacement, code.data() + offset, sizeof(displacement));
                return text.address + offset + sizeof(displacement) + displacement;
            };
            LatencySlots found;
            for (std::size_t i = 0; i + 21 + result.size() <= code.size(); ++i) {
                if (!std::ranges::equal(code.subspan(i, load.size()), load) ||
                    !std::ranges::equal(code.subspan(i + 7, check.size()), check) ||
                    !std::ranges::equal(code.subspan(i + 21, result.size()), result)) continue;
                const auto latency = target(i + 3);
                const auto call = target(i + 17);
                if (latency % 8 || !data.Contains(latency, 8) || !text.Contains(call, 8)) continue;
                const auto offset = call - text.address;
                if (code[offset] != 0x0f || code[offset + 1] != 0xb6 ||
                    code[offset + 2] != 0x05 || code[offset + 7] != 0xc3) continue;
                const auto connected = target(offset + 3);
                if (!data.Contains(connected, 1)) continue;
                if (found.milliseconds) return {};
                found = {latency, connected};
            }
            return found;
        }

        template <class T>
        bool Read(std::uintptr_t address, T& value)
        {
            return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
                &value, sizeof(value), nullptr) != 0;
        }

        PairPing ReadLatency()
        {
            static const auto slots = [] {
                const auto text = FindSection(".text");
                return FindLatency(text, text.Copy(), FindSection(".data"));
            }();
            std::int64_t latency{};
            std::uint8_t connected{};
            if (!slots.milliseconds || !Read(slots.milliseconds, latency) || !Read(slots.connected, connected)) return {};
            if (!connected) return {DefaultPairRoundTripMs, PingSource::Offline};
            if (connected != 1 || latency < 0 || latency > 5000) return {};
            return {static_cast<int>(latency), PingSource::PlayerHub};
        }

        struct Endpoint
        {
            std::string host;
            std::string port;
            bool operator==(const Endpoint&) const = default;
        };

        std::optional<Endpoint> ParseEndpoint(std::string_view address)
        {
            const auto colon = address.find(':');
            const auto host = address.substr(0, colon);
            if (host.empty() || host.size() > 253 ||
                host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != host.npos)
                return {};
            const auto port = colon == address.npos ? std::string_view{"14201"} : address.substr(colon + 1);
            if (port.empty() || port.size() > 5) return {};
            unsigned short number{};
            const auto end = port.data() + port.size();
            const auto parsed = std::from_chars(port.data(), end, number);
            if (parsed.ec != std::errc{} || parsed.ptr != end || !number) return {};
            return Endpoint{std::string(host), std::to_string(number)};
        }

        using Gateways = std::array<Endpoint, 3>;

        // The three official addresses are build options. Accept only a unique
        // Config::kGatewayAddresses array of host:port views into read-only data.
        std::optional<Gateways> FindGateways(Section section, Bytes bytes)
        {
            struct View { std::uintptr_t address; std::size_t length; };
            std::optional<Gateways> found;
            Gateways gateways;
            for (std::size_t i = 0; i + gateways.size() * sizeof(View) <= bytes.size(); i += sizeof(void*)) {
                std::size_t index = 0;
                for (; index < gateways.size(); ++index) {
                    View view;
                    std::memcpy(&view, bytes.data() + i + index * sizeof(View), sizeof(View));
                    if (view.length > 259 || !section.Contains(view.address, view.length + 1)) break;
                    const auto start = reinterpret_cast<const char*>(bytes.data() + (view.address - section.address));
                    const std::string_view address(start, view.length);
                    if (start[view.length] || !address.contains(':')) break;
                    const auto endpoint = ParseEndpoint(address);
                    if (!endpoint) break;
                    gateways[index] = *endpoint;
                }
                if (index != gateways.size()) continue;
                if (found) return {};
                found = gateways;
            }
            return found;
        }

        std::optional<Endpoint> ConfiguredEndpoint(const std::filesystem::path& ini)
        {
            wchar_t value[262]{};
            GetPrivateProfileStringW(L"Connection", L"CustomServer", L"false", value, std::size(value), ini.c_str());
            if (!_wcsicmp(value, L"true") || !_wcsicmp(value, L"yes") ||
                !_wcsicmp(value, L"on") || !_wcsicmp(value, L"1")) {
                const auto length = GetPrivateProfileStringW(L"Connection", L"ServerAddress", L"", value,
                    std::size(value), ini.c_str());
                std::string address;
                for (const auto c : std::wstring_view(value, length)) {
                    if (c > 127) return {};
                    address.push_back(static_cast<char>(c));
                }
                return ParseEndpoint(address);
            }
            static const auto gateways = [] {
                const auto section = FindSection(".rdata");
                return FindGateways(section, section.Copy());
            }();
            if (!gateways) return {};
            GetPrivateProfileStringW(L"Advanced", L"Gateway", L"Primary", value, std::size(value), ini.c_str());
            if (!_wcsicmp(value, L"Primary")) return (*gateways)[0];
            if (!_wcsicmp(value, L"Secondary")) return (*gateways)[1];
            if (!_wcsicmp(value, L"Cloudflare")) return (*gateways)[2];
            return {};
        }

        // A gateway setting can change before PlayerHub reconnects. Only probe a
        // resolved endpoint where this game already has an established connection.
        bool InUse(const sockaddr& address)
        {
            const auto family = address.sa_family;
            DWORD size{};
            if (GetExtendedTcpTable(nullptr, &size, FALSE, family, TCP_TABLE_OWNER_PID_CONNECTIONS, 0)
                != ERROR_INSUFFICIENT_BUFFER) return false;
            std::vector<std::uint8_t> buffer(size);
            if (GetExtendedTcpTable(buffer.data(), &size, FALSE, family, TCP_TABLE_OWNER_PID_CONNECTIONS, 0)
                != NO_ERROR) return false;
            const auto pid = GetCurrentProcessId();
            if (family == AF_INET) {
                const auto& remote = reinterpret_cast<const sockaddr_in&>(address);
                const auto table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buffer.data());
                for (DWORD i = 0; i < table->dwNumEntries; ++i) {
                    const auto& row = table->table[i];
                    if (row.dwOwningPid == pid && row.dwState == MIB_TCP_STATE_ESTAB &&
                        row.dwRemoteAddr == remote.sin_addr.s_addr && row.dwRemotePort == remote.sin_port) return true;
                }
            } else if (family == AF_INET6) {
                const auto& remote = reinterpret_cast<const sockaddr_in6&>(address);
                const auto table = reinterpret_cast<const MIB_TCP6TABLE_OWNER_PID*>(buffer.data());
                for (DWORD i = 0; i < table->dwNumEntries; ++i) {
                    const auto& row = table->table[i];
                    if (row.dwOwningPid == pid && row.dwState == MIB_TCP_STATE_ESTAB &&
                        row.dwRemotePort == remote.sin6_port &&
                        !std::memcmp(row.ucRemoteAddr, &remote.sin6_addr, sizeof(remote.sin6_addr))) return true;
                }
            }
            return false;
        }

        std::optional<int> ConnectTime(const addrinfo& address)
        {
            const auto socket_handle = socket(address.ai_family, SOCK_STREAM, IPPROTO_TCP);
            if (socket_handle == INVALID_SOCKET) return {};
            struct CloseSocket
            {
                SOCKET handle;
                ~CloseSocket() { closesocket(handle); }
            } close{socket_handle};
            u_long nonblocking = 1;
            if (ioctlsocket(socket_handle, FIONBIO, &nonblocking)) return {};
            const auto start = Clock::now();
            if (connect(socket_handle, address.ai_addr, static_cast<int>(address.ai_addrlen))) {
                if (WSAGetLastError() != WSAEWOULDBLOCK) return {};
                fd_set writable{}, failed{};
                FD_SET(socket_handle, &writable);
                FD_SET(socket_handle, &failed);
                timeval timeout{1, 0};
                if (select(0, nullptr, &writable, &failed, &timeout) <= 0 || FD_ISSET(socket_handle, &failed)) return {};
                int error{}, length = sizeof(error);
                if (getsockopt(socket_handle, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) || error)
                    return {};
            }
            const auto elapsed = std::chrono::round<std::chrono::milliseconds>(Clock::now() - start);
            return static_cast<int>(elapsed.count());
        }

        std::optional<int> Probe(const Endpoint& endpoint)
        {
            WSADATA data{};
            if (WSAStartup(MAKEWORD(2, 2), &data)) return {};
            struct Cleanup { ~Cleanup() { WSACleanup(); } } cleanup;
            addrinfo hints{};
            hints.ai_socktype = SOCK_STREAM;
            hints.ai_protocol = IPPROTO_TCP;
            hints.ai_flags = AI_NUMERICSERV;
            addrinfo* addresses{};
            if (getaddrinfo(endpoint.host.c_str(), endpoint.port.c_str(), &hints, &addresses)) return {};
            const std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> list(addresses, freeaddrinfo);
            for (auto* address = list.get(); address; address = address->ai_next) {
                if (InUse(*address->ai_addr)) return ConnectTime(*address);
            }
            return {};
        }

        std::atomic<PairPing> published{};
        std::optional<Endpoint> route;
        std::future<std::optional<int>> pending;
        Clock::time_point next_probe{};
        Clock::time_point accept_until{};
        Clock::time_point expires{};
        Clock::time_point check_after{};

        void MeasurementFailed()
        {
            published.store({DefaultPairRoundTripMs, PingSource::Failed});
        }

        void ClearEstimate()
        {
            route.reset();
            check_after = {};
            accept_until = {};
            expires = {};
        }
    }

    void ResetPlayerHubPing()
    {
        ClearEstimate();
        published.store(PairPing{});
    }

    void RetryPlayerHubPing()
    {
        PairPing failed{DefaultPairRoundTripMs, PingSource::Failed};
        published.compare_exchange_strong(failed, PairPing{});
    }

    PairPing AutomaticPing()
    {
        return published.load();
    }

    void UpdatePlayerHubPing(const std::filesystem::path& ini, bool need_estimate)
    {
        // A failed automatic attempt leaves the slider in manual mode for this session.
        if (AutomaticPing().source == PingSource::Failed) return;
        const auto direct = ReadLatency();
        if (direct.source != PingSource::Pending || !need_estimate) {
            ClearEstimate();
            published.store(direct);
            return;
        }
        const auto now = Clock::now();
        const auto endpoint = ConfiguredEndpoint(ini);
        if (endpoint != route || check_after == Clock::time_point{}) {
            ClearEstimate();
            route = endpoint;
            // Give PlayerHub two of its one-second ping intervals first.
            check_after = now + 2s;
            published.store(PairPing{});
        }
        if (now < check_after) return;
        if (!route) {
            MeasurementFailed();
            return;
        }
        if (pending.valid()) {
            const bool done = pending.wait_for(0s) == std::future_status::ready;
            if (!done && now < accept_until) return;
            // A reset or route change invalidates a worker still resolving DNS.
            const auto result = done ? pending.get() : std::nullopt;
            if (accept_until != Clock::time_point{}) {
                const bool timely = now < accept_until;
                accept_until = {};
                if (result && timely) {
                    published.store({*result, PingSource::Gateway});
                    expires = now + 45s;
                } else if (now >= expires) {
                    MeasurementFailed();
                    return;
                }
            }
            if (!done) return;
        }
        if (now < next_probe) {
            if (expires != Clock::time_point{} && now >= expires) MeasurementFailed();
            return;
        }
        next_probe = now + 30s;
        std::packaged_task<std::optional<int>()> task([endpoint = *route] {
            try {
                return Probe(endpoint);
            } catch (...) {
                return std::optional<int>{};
            }
        });
        auto result = task.get_future();
        try {
            std::thread(std::move(task)).detach();
            pending = std::move(result);
            accept_until = now + 10s;
        } catch (const std::system_error&) {
            if (now >= expires) MeasurementFailed();
        }
    }
}
