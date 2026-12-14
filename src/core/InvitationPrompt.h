// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <windows.h>

namespace PlayerMods
{
    // One instance per independently answerable invitation. The board is scoped
    // to Skyrim's process and contains no addresses, offer IDs or prompt text.
    class InvitationPrompt
    {
    public:
        using Ticket = std::uint32_t;
        enum class Answer { Accept, Decline };

        InvitationPrompt() = default;
        InvitationPrompt(const InvitationPrompt&) = delete;
        InvitationPrompt& operator=(const InvitationPrompt&) = delete;

        ~InvitationPrompt()
        {
            {
                // Static instances may be destroyed while the loader lock is held.
                const BoardLock guard(gate, 0);
                if (guard) Release(Tick());
            }
            if (board) UnmapViewOfFile(board);
            if (mapping) CloseHandle(mapping);
            if (gate) CloseHandle(gate);
        }

        // Refresh once per game update with a stable, nonzero offer ID.
        // Zero withdraws the offer, including on timeout and before a load.
        Ticket Publish(std::uint64_t offer)
        {
            const Access guard(*this, offer != 0);
            if (!guard) {
                // Temporary contention must preserve an in-flight reply to
                // this offer. A changed or withdrawn offer is invalid locally.
                if (offer && offer == request) return ticket;
                request = 0;
                return 0;
            }
            const auto now = Tick();
            if (!offer || offer != request || (Own(ticket) && Expired(*slot, now))) Release(now);
            if (!offer) return 0;
            if (auto* entry = Own(ticket)) {
                if (retryPending) Reopen(*entry);
                entry->refreshed = now;
                return ticket;
            }
            for (auto& entry : board->slots) {
                if (entry.ticket && Expired(entry, now)) Retire(entry, now);
                if (entry.ticket) continue;
                do {
                    ticket = ++board->sequence;
                } while (!ticket);
                entry = Slot{.refreshed = now, .ticket = ticket};
                retryPending = false;
                request = offer;
                slot = &entry;
                return ticket;
            }
            return 0;
        }

        bool Visible(Ticket expected)
        {
            if (!expected) return false;
            const Access guard(*this);
            return guard && Current(expected, Tick());
        }

        // Call only while drawing the question, including menu buttons. Zero
        // bindings allow mouse replies only. Supply scan codes from 1 to 255.
        bool Presented(Ticket expected, unsigned acceptKey = 0, unsigned declineKey = 0)
        {
            if (!expected) return false;
            const Access guard(*this);
            if (!guard) return false;
            const auto now = Tick();
            auto* entry = Current(expected, now);
            if (!entry) return false;
            const auto accept = ValidKey(acceptKey) && acceptKey != declineKey ? acceptKey : 0;
            const auto decline = ValidKey(declineKey) && acceptKey != declineKey ? declineKey : 0;
            if (!RecentlyShown(*entry, now) || entry->accept != accept || entry->decline != decline)
                Disarm(*entry);
            entry->accept = static_cast<std::uint8_t>(accept);
            entry->decline = static_cast<std::uint8_t>(decline);
            entry->shown = now;
            if (entry->reply == Reply::Unpresented) entry->reply = Reply::Open;
            return true;
        }

        // Call before starting a key binding and on each displayed capture
        // frame. Other input hooks can run before the binding owner's hook.
        // The guard outlives the input poll and expires if the menu stalls.
        bool GuardKeyCapture()
        {
            const Access guard(*this, true);
            if (!guard) return false;
            const auto until = static_cast<std::uint32_t>(Tick() + CaptureMs);
            board->captureUntil = until ? until : 1;
            return true;
        }

        // Call for a fresh keyboard down edge before consuming the input poll.
        // Any participant can route the visible queue head, even without an offer.
        bool RouteKey(unsigned scanCode)
        {
            if (!ValidKey(scanCode)) return false;
            const Access guard(*this, true);
            if (!guard) return false;
            const auto now = Tick();
            // Unsigned subtraction covers the low tick word wrapping.
            if (board->captureUntil && board->captureUntil - static_cast<std::uint32_t>(now) <= CaptureMs + 1)
                return false;
            board->captureUntil = 0;
            auto* entry = Front(now);
            if (!entry || entry->reply != Reply::Open || !RecentlyShown(*entry, now)) return false;
            if (scanCode == entry->accept) entry->reply = Reply::Accept;
            else if (scanCode == entry->decline) entry->reply = Reply::Decline;
            else return false;
            return true;
        }

        // Drain the queued key on the owner's update after validating the offer
        // and checking that the owner's shortcuts are still enabled.
        std::optional<Answer> TakeKeyReply(Ticket expected)
        {
            if (!expected) return {};
            const Access guard(*this);
            if (!guard) return {};
            const auto now = Tick();
            auto* entry = Current(expected, now);
            if (!entry || !RecentlyShown(*entry, now)) return {};
            const auto reply = entry->reply;
            if (reply != Reply::Accept && reply != Reply::Decline) return {};
            entry->reply = Reply::Claimed;
            return reply == Reply::Accept ? Answer::Accept : Answer::Decline;
        }

        // Claim a mouse reply. The first input, including a routed key, wins.
        bool TryReply(Ticket expected)
        {
            if (!expected) return false;
            const Access guard(*this);
            if (!guard) return false;
            const auto now = Tick();
            auto* entry = Current(expected, now);
            if (!entry || entry->reply != Reply::Open || !RecentlyShown(*entry, now)) return false;
            entry->reply = Reply::Claimed;
            return true;
        }

        // Drop keys and any pending keyboard reply when shortcuts become unusable.
        // The same visibly presented question can still take a mouse reply.
        void ClearKeys(Ticket expected)
        {
            if (!expected) return;
            const Access guard(*this);
            if (guard) {
                if (auto* entry = Own(expected)) Disarm(*entry);
            }
        }

        // Use only if the local command failed and the same offer remains open.
        void Retry(Ticket expected)
        {
            if (!expected) return;
            const Access guard(*this);
            if (expected != ticket || !request) return;
            if (!guard) {
                // The local lock is still held. Retry on the next refresh
                // of this offer instead of hiding a claimed head forever.
                retryPending = true;
                return;
            }
            if (auto* entry = Own(expected)) Reopen(*entry);
        }

    private:
        using Word = std::uint64_t;
        enum class Reply : std::uint8_t { Unpresented, Open, Accept, Decline, Claimed };

        // Fixed v2 layout. The named mutex guards every shared access across DLLs.
        struct alignas(8) Slot
        {
            Word refreshed, shown;
            Ticket ticket;
            std::uint8_t accept, decline;
            Reply reply;
            std::uint8_t reserved;
        };
        struct alignas(8) Board
        {
            Word resumeAt;
            Ticket sequence;
            std::uint32_t captureUntil;
            Slot slots[64];
        };
        static_assert(sizeof(Slot) == 24 && sizeof(Board) == 16 + 64 * sizeof(Slot));

        static constexpr Word LeaseMs = 3000;
        static constexpr Word HandoffMs = 180;
        static constexpr std::uint32_t CaptureMs = 750;

        class BoardLock
        {
        public:
            explicit BoardLock(HANDLE handle, DWORD timeout = 8)
            {
                if (!handle) return;
                const auto result = WaitForSingleObject(handle, timeout);
                if (result == WAIT_OBJECT_0 || result == WAIT_ABANDONED) owned = handle;
            }
            ~BoardLock() { if (owned) ReleaseMutex(owned); }
            BoardLock(const BoardLock&) = delete;
            BoardLock& operator=(const BoardLock&) = delete;
            explicit operator bool() const { return owned != nullptr; }

        private:
            HANDLE owned{};
        };

        class Access
        {
        public:
            explicit Access(InvitationPrompt& owner, bool wantBoard = false) :
                local(owner.lock), shared(Handle(owner, wantBoard))
            {}
            explicit operator bool() const { return static_cast<bool>(shared); }

        private:
            static HANDLE Handle(InvitationPrompt& owner, bool wantBoard)
            {
                if (owner.ticket || (wantBoard && (owner.board || owner.Connect()))) return owner.gate;
                return nullptr;
            }

            std::lock_guard<std::mutex> local;
            BoardLock shared;
        };

        static bool ValidKey(unsigned code) { return code > 0 && code <= 255; }
        static Word Tick() { return GetTickCount64() + 1; }
        static bool Expired(const Slot& entry, Word now) { return now - entry.refreshed > LeaseMs; }
        static bool RecentlyShown(const Slot& entry, Word now) { return entry.shown && now - entry.shown <= 500; }

        bool Connect()
        {
            const auto name = L"Local\\PlayerMods.InvitationPrompt.v2." + std::to_wstring(GetCurrentProcessId());
            gate = CreateMutexW(nullptr, FALSE, (name + L".Mutex").c_str());
            if (!gate) return false;
            mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Board),
                (name + L".Map").c_str());
            if (mapping) board = static_cast<Board*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(Board)));
            if (!board) {
                if (mapping) CloseHandle(mapping);
                CloseHandle(gate);
                mapping = gate = nullptr;
            }
            return board != nullptr;
        }

        static void Disarm(Slot& entry)
        {
            entry.accept = entry.decline = 0;
            if (entry.reply == Reply::Accept || entry.reply == Reply::Decline) entry.reply = Reply::Open;
        }

        void Reopen(Slot& entry)
        {
            retryPending = false;
            if (entry.reply != Reply::Claimed) return;
            entry.reply = Reply::Unpresented;
            Disarm(entry);
        }

        Slot* Own(Ticket expected) const
        {
            return expected && expected == ticket && slot && slot->ticket == expected ? slot : nullptr;
        }

        Slot* Current(Ticket expected, Word now)
        {
            auto* entry = request ? Own(expected) : nullptr;
            return entry && entry->reply != Reply::Claimed && Front(now) == entry ? entry : nullptr;
        }

        Slot* Front(Word now)
        {
            Slot* head{};
            for (auto& entry : board->slots) {
                if (!entry.ticket) continue;
                if (Expired(entry, now)) {
                    Retire(entry, now);
                    continue;
                }
                if (!head || static_cast<std::int32_t>(entry.ticket - head->ticket) < 0) head = &entry;
            }
            return now >= board->resumeAt ? head : nullptr;
        }

        void Retire(Slot& entry, Word now)
        {
            if (entry.shown) {
                // Separate consecutive prompts across the chained input and render hooks.
                const auto ended = (std::min)(now, entry.refreshed + LeaseMs);
                board->resumeAt = (std::max)(board->resumeAt, ended + HandoffMs);
            }
            entry = {};
        }

        void Release(Word now)
        {
            if (auto* entry = Own(ticket)) Retire(*entry, now);
            slot = nullptr;
            retryPending = false;
            request = 0;
            ticket = 0;
        }

        std::mutex lock;
        HANDLE mapping{}, gate{};
        Board* board{};
        Slot* slot{};
        std::uint64_t request{};
        Ticket ticket{};
        bool retryPending{};
    };
}
