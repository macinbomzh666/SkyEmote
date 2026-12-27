// SPDX-License-Identifier: MIT
#include "PairSignal.h"
#include "PairClock.h"
#include "PlayerHubPing.h"
#include "PoseMarker.h"

#include <algorithm>

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace
{
    using namespace SkyEmote::Pairing;
    using namespace std::chrono_literals;

    void Check(bool condition, const char* description)
    {
        if (condition) return;
        std::cerr << description << '\n';
        std::exit(1);
    }

    using Marker = SkyEmote::PoseMarker;

    // Replay the same 20 Hz checkpoints, interpolated COM and 200 ms weight ramp as PlayerHub.
    bool RecoverShortBurst(std::chrono::milliseconds sender_phase, int omitted,
        std::chrono::milliseconds frame, std::chrono::milliseconds render_phase, float natural)
    {
        struct Checkpoint
        {
            std::chrono::milliseconds at;
            float x;
        };
        std::vector<Checkpoint> samples;
        int index = 0;
        for (auto at = sender_phase; at < PairBurstTime + 200ms; at += 50ms, ++index) {
            if (index == omitted) continue;
            const bool reference = at < PairCalibrationTime;
            const bool pulse = reference ? at / 50ms % 2 != 0 : (at - PairCalibrationTime) / 50ms % 2 == 0;
            const auto x = at < PairBurstTime ? Marker::Encode(natural, reference, pulse) : natural;
            samples.push_back({at, std::round(x * 16.0F) / 16.0F});
        }
        std::size_t replay = 0;
        float influence = 0.0F;
        bool acquired = false;
        Marker::Receiver receiver;
        for (auto now = render_phase; now < PairBurstTime; now += frame) {
            if (now < samples.front().at) continue;
            while (replay + 1 < samples.size() && samples[replay + 1].at <= now) ++replay;
            const auto& from = samples[replay];
            const auto& to = samples[replay + 1];
            influence = std::min(1.0F, influence + frame.count() / 200.0F);
            const auto blend = static_cast<float>((now - from.at).count()) / (to.at - from.at).count();
            const auto x = std::lerp(natural, std::lerp(from.x, to.x, blend), influence);
            const auto time = Clock::time_point{now};
            const auto phase = receiver.Observe(Marker::Read(x), time);
            if (phase == Marker::Phase::Reference) {
                if (influence < .999F || from.at >= PairCalibrationTime ||
                    (to.at >= PairCalibrationTime && blend > .01F)) return false;
                receiver.Captured(time + 2s);
                acquired = true;
            } else if (acquired && phase == Marker::Phase::Data && from.at >= PairCalibrationTime &&
                to.at < PairBurstTime) return true;
        }
        return false;
    }

    void CheckTiming()
    {
        // Failed automatic measurements expose the manual default without changing a chosen RTT.
        const SkyEmote::PairPing failed{70, SkyEmote::PingSource::Failed};
        Check(failed.Setting(-1) == 70 && failed.Setting(0) == 0 && failed.Setting(112) == 112,
            "Fallback clears automatic mode and respects manual ping");
        Check(SkyEmote::PairPing{}.Setting(-1) == -1 && SkyEmote::PairPing{}.milliseconds == 70,
            "Measurement uses the default only while pending");
        // Different pings still produce the same phase at a shared server arrival time.
        for (int ping : {0, 70, 100, 127, 400}) {
            const auto lead = PoseLeadSeconds(ping);
            Check(std::abs(lead * 1000.0 - ping / 2.0) < 1e-8, "Pose lead is half the round trip");
            Check(std::abs(PlaybackTime(1.0 - ping / 2000.0, lead).sample - 1.0) < 1e-8,
                "Observers receive the phase for the arrival time");
            Check(PlaybackTime(-.65, lead).sample == 0., "Preroll rests on frame zero");
            Check(PlaybackTime(0., lead).sample == lead, "The first pose covers half of RTT");
            const auto last = PlaybackTime(2.49, lead);
            Check(last.elapsed < 2.5 && last.sample == last.elapsed + lead, "Latency cannot finish a clip early");
            Check(AdjustLead(lead, .4, .5) <= lead + .01 && AdjustLead(lead, 0., .5) >= lead - .01,
                "A ping spike changes playback smoothly");
        }
    }

    void CheckPairClock()
    {
        using namespace SkyEmote::PairClock;
        using std::chrono::abs;
        // Unix epoch plus half a second in NTP's unsigned 32.32 wire format.
        const auto request = Request(500ms);
        const std::array<std::uint8_t, 8> expected{0x83, 0xaa, 0x7e, 0x80, 0x80, 0, 0, 0};
        Check(request[0] == 0x23 && std::equal(expected.begin(), expected.end(), request.begin() + 40),
            "Incorrect SNTP epoch, fraction or byte order");

        // A 40 ms outbound trip, 5 ms processing and 40 ms return straddle the 2036 rollover.
        const Reading sent{2085978496s - 60ms, Clock::time_point{}};
        const Reading received{sent.utc + 85ms, sent.steady + 85ms};
        auto reply = [&](Micros offset) {
            Packet bytes{};
            bytes[0] = 0x24;
            bytes[1] = 2;
            const auto put = [&](int at, Micros time) {
                const auto stamp = Request(time);
                std::copy_n(stamp.begin() + 40, 8, bytes.begin() + at);
            };
            put(24, sent.utc);
            put(32, sent.utc + 40ms + offset);
            put(40, sent.utc + 45ms + offset);
            return bytes;
        };
        for (auto skew : {0ms, -22345ms, 11123ms}) {
            auto sample = Decode(reply(skew), sent, received);
            Check(sample && abs(sample->offset - skew) <= 1us && abs(sample->delay - 80ms) <= 1us,
                "SNTP must subtract processing time and preserve the offset sign");
        }
        const auto valid = reply(0ms);
        const auto asymmetric = Decode(valid, sent, {received.utc + 20ms, received.steady + 20ms});
        Check(asymmetric && abs(asymmetric->offset + 10ms) <= 1us, "Asymmetric travel time uses the midpoint");
        for (auto [index, value] : {std::pair{0, 0xe4}, {0, 0x23}, {1, 0}, {1, 16}, {24, 1}, {32, 1}, {40, 1}}) {
            auto invalid = valid;
            invalid[index] = static_cast<std::uint8_t>(value);
            Check(!Decode(invalid, sent, received), "Invalid server reply was accepted");
        }
        Check(!Decode(std::span(valid).first(47), sent, received) &&
            !Decode(reply(25h), sent, received) && !Decode(valid, sent, {received.utc + 1s, received.steady}) &&
            !Decode(valid, sent, {received.utc + 1s, received.steady + 1s}),
            "Reject truncated packets, implausible offsets, clock steps and slow replies");

        // Only fresh, consistent samples can affect an upcoming start.
        const auto later = [&](Micros elapsed) {
            return Reading{received.utc + elapsed, received.steady + elapsed};
        };
        Correction correction;
        correction.Observe({Sample{received, -3s, 5ms}});
        Check(!correction.Offset(received), "One sample cannot change the clock");
        correction.Observe({Sample{later(16s), 2020ms, 85ms}});
        Check(!correction.Offset(later(16s)), "Contradictory offsets must not be applied");
        correction.Observe({Sample{later(32s), 2s, 40ms}});
        Check(correction.Offset(later(33s)) == 2s && !correction.Offset(later(31min)) &&
            !correction.Offset({received.utc + 35s, received.steady + 33s}),
            "Prefer the faster sample and discard stale or stepped clocks");

        Correction fallback;
        fallback.Observe({std::nullopt, std::nullopt, Sample{received, 240ms, 15ms}});
        fallback.Observe({Sample{later(16s), 239ms, 2ms}});
        Check(!fallback.Offset(later(16s)), "Do not mix providers when confirming the clock");
        fallback.Observe({std::nullopt, std::nullopt, Sample{later(32s), 242ms, 26ms}});
        Check(fallback.Offset(later(32s)) == 240ms, "Two agreeing fallback replies survive a middle outlier");

        Correction multiple;
        multiple.Observe({Sample{received, -240ms, 150ms}, Sample{received, -251ms, 12ms}});
        multiple.Observe({Sample{later(16s), -242ms, 145ms}, Sample{later(16s), -249ms, 16ms}});
        Check(multiple.Offset(later(16s)) == -251ms, "Prefer the fastest confirmed provider without averaging");

        // 1.6.1 reads UTC directly. Correct the other PC's two-second error in either role.
        const auto corrected = std::chrono::floor<std::chrono::milliseconds>(*correction.Offset(later(33s)));
        constexpr auto utc = 655353ms;
        for (bool corrected_inviter : {false, true}) {
            const auto host = corrected_inviter ? utc - 2s + corrected : utc;
            const auto guest = corrected_inviter ? utc : utc - 2s + corrected;
            const auto tick = PairStartTick(host + PairStartLead);
            const PairMessage proposal{PairKind::Start, Clip::Waltz, 123, 456, tick};
            const auto decoded = DecodePairMessage(EncodePairMessage(proposal));
            Check(decoded == proposal, "Cross-version proposal changed on the wire");
            const auto plan = PlanStart(decoded->start_tick, guest + 900ms, 1800ms);
            Check(!plan.estimated && plan.delay + 900ms == PairStartLead - host % 10ms,
                "Mixed versions chose different deadlines across tick rollover");
        }
    }

    void CheckPairedMessages()
    {
        constexpr std::uint32_t invite = 0x01234567;
        constexpr std::uint32_t accept = 0xF19A3824;
        const PairMessage messages[]{
            {PairKind::Invite, Clip::Flamenco, invite, PairRecipientTag("Dancer", invite), 0, true},
            {PairKind::Accept, Clip::HighFive, invite, accept, 0},
            {PairKind::Start, Clip::FistBump, invite, accept, 0x005A},
            {PairKind::Receipt, Clip::DoTheTwist, invite, accept, 0xFFFD, true},
            {PairKind::Accept, Clip::HeartDote, invite, 0, 0, true},
            {PairKind::Accept, Clip::Salsa, invite, 0, static_cast<std::uint16_t>(PairDecline::Unavailable), true},
            {PairKind::Accept, Clip::Waltz, invite, 0, static_cast<std::uint16_t>(PairDecline::InviterMoved), false},
            {PairKind::Accept, Clip::Tango, invite, 0, static_cast<std::uint16_t>(PairDecline::MissingClip), true},
            {PairKind::Start, Clip::TogetherNow, invite, accept, 0x1234},
            {PairKind::Receipt, Clip::Samba, invite, accept, 0xFFFE, true},
            {PairKind::Invite, Clip::Feed, invite, PairRecipientTag("Dancer", invite), 0, true},
            {PairKind::Start, Clip::UnarmedFinisher, invite, accept, 0x1234}};
        for (const auto& message : messages) {
            const auto pose = EncodePairMessage(message);
            Check(DecodePairMessage(pose) == message, "Paired message codec round trips");
            auto unreadable = pose;
            unreadable.rotations[0] = Unreadable;
            unreadable.rotations[37] = Unreadable;
            Check(DecodePairMessage(unreadable) == message, "A paired message recovers erasures across both copies");
            unreadable.rotations[34] = Unreadable;
            Check(!DecodePairMessage(unreadable), "The same missing byte in both copies rejects the message");
            auto wrong = pose;
            wrong.translation ^= 1U;
            Check(!DecodePairMessage(wrong), "A conflicting COM checksum rejects the paired message");
            wrong.translation = Unreadable;
            Check(DecodePairMessage(wrong) == message, "The packet CRC covers a missing COM checksum");
        }
        Check(static_cast<unsigned>(Clip::Feed) == 11 && static_cast<unsigned>(Clip::UnarmedFinisher) == 12,
            "Vanilla actions have stable paired IDs");
        Check(!DecodePairMessage(EncodePairMessage({PairKind::Start, static_cast<Clip>(candidates.size()), invite, accept, 0x1234})),
            "An unassigned paired ID is rejected");
        for (const bool alternate : {false, true}) {
            for (const auto kind : {PairKind::Invite, PairKind::Accept, PairKind::Start, PairKind::Receipt}) {
                for (const auto id : {PackBit, 0x1AC82B93U, 0x1FFFFFFFU}) {
                    const PairMessage dance{kind, static_cast<Clip>(id), 0xFFFFFU, 0x78ABCU, 0, alternate};
                    Check(DecodePairMessage(EncodePairMessage(dance)) == dance,
                        "Optional dances preserve both roles through every handshake stage");
                }
            }
        }
        const auto packed = static_cast<Clip>(0x1C154B83U);
        const auto tag = PairRecipientTag("Mira", 17, packed);
        Check(tag && tag <= TokenMask(packed), "Packed invitation recipient tag overflows");
        const PairMessage missing{PairKind::Accept, packed, 17, 0, static_cast<std::uint16_t>(PairDecline::MissingClip)};
        Check(DecodePairMessage(EncodePairMessage(missing)) == missing, "Missing pack decline lost its ID");
        Check(!DecodePairMessage(EncodePairMessage({PairKind::Invite, packed, 0x100000U, tag, 0})),
            "Oversized exchange token changed the pack ID");
        for (const auto single : {Clip::Hug, Clip::HighFive, Clip::FistBump}) {
            Check(!DecodePairMessage(EncodePairMessage({PairKind::Invite, single, invite, accept, 0, true})),
                "Invalid role requests cannot send an optional dance");
        }
        // Both sides agree on the receiver even when the inviter swaps roles.
        for (const bool swap : {false, true}) {
            auto message = DecodePairMessage(EncodePairMessage(
                {PairKind::Invite, Clip::UnarmedFinisher, invite, PairRecipientTag("Dancer", invite), 0, swap}));
            Check(message && (message->LocalPart(true) == Part::FinisherReceiver) == swap &&
                    (message->LocalPart(false) == Part::FinisherReceiver) != swap,
                "Only the receiver of the unarmed finisher falls");
            const PairMessage feed{PairKind::Invite, Clip::Feed, invite, PairRecipientTag("Dancer", invite), 0, swap};
            Check(feed.LocalPart(true) == Part::VanillaAction && feed.LocalPart(false) == Part::VanillaAction, "Neither Feed role falls");
        }
        // All four finishers fit in the original four-bit selector.
        for (const auto& candidate : candidates) {
            Check(candidate.pack_name == "Base" && candidate.pack == "playerhub-paired",
                "The Base pack must keep its installed clip path");
            for (const bool alternate : {false, true}) {
                if (alternate && candidate.other.empty()) continue;
                const PairMessage offer{PairKind::Invite, candidate.code, invite, accept, 0, alternate};
                Check(DecodePairMessage(EncodePairMessage(offer)) == offer, "Every role survives the wire");
                if (IsFinisher(candidate.code)) {
                    Check(offer.LocalPart(alternate) == Part::FinisherReceiver, "Only the receiver falls");
                    Check(ReadyEquippedWeapon(offer.LocalPart(!alternate), true) == (candidate.code != Clip::UnarmedFinisher),
                        "Only armed performers ready their equipped weapon");
                    Check(!ReadyEquippedWeapon(offer.LocalPart(!alternate), false),
                        "An armed finisher also works with empty hands");
                    Check(!ReadyEquippedWeapon(offer.LocalPart(alternate), true),
                        "The receiver does not draw a weapon");
                }
            }
        }
        Check(Invitation("Mira", candidates[8], true) == "Join Mira for Tango as Follower?" &&
              Invitation("Mira", candidates[9], true) == "Join Mira for Waltz as Leader?" &&
              Invitation("Mira", candidates[1], false) == "Join Mira for High Five?" &&
              Invitation("Mira", candidates[15], true) == "Join Mira for Dual-Blade Combo as Receiver?",
              "Use one question with the local role");
        auto damaged = EncodePairMessage(messages[1]);
        const auto different = EncodePairMessage({PairKind::Accept, Clip::HighFive, invite ^ 1U, accept, 0});
        for (const auto bone : {8, 9, 42, 43}) damaged.rotations[bone] = different.rotations[bone];
        Check(!DecodePairMessage(damaged), "Parity-valid corruption still fails the packet checksum");
        Check(!DecodePairMessage(EncodePairMessage({PairKind::Invite, Clip::Flamenco, invite, 0, 0})),
            "An invitation needs a recipient tag");
        PairMessage salsa{PairKind::Invite, Clip::Salsa, invite, PairRecipientTag("Dancer", invite), 0, true};
        Check(DecodePairMessage(EncodePairMessage(salsa)) == salsa, "Salsa preserves the selected role");
        salsa.start_tick = 0x6764;
        Check(!DecodePairMessage(EncodePairMessage(salsa)), "Invitations reserve the start tick for synchronization");
        Check(PairRecipientTag("Dancer", invite) == PairRecipientTag("dancer", invite) &&
            PairRecipientTag("OtherDancer", invite) != PairRecipientTag("Dancer", invite) &&
            PairRecipientTag("Dancer", invite + 1) != PairRecipientTag("Dancer", invite),
            "Invitations are addressed to the selected PlayerHub name and tied to the nonce");
        Check(!DecodePairMessage(EncodePairMessage({PairKind::Start, Clip::Flamenco, invite, 0, 90, true})) &&
            !DecodePairMessage(EncodePairMessage({PairKind::Accept, Clip::FistBump, invite, accept, 0, true})),
            "Starts need consent and single-part clips reject role overrides");
        Check(!DecodePairMessage(EncodePairMessage({PairKind::Accept, Clip::Salsa, invite, accept, 2})) &&
            !DecodePairMessage(EncodePairMessage({PairKind::Accept, Clip::Salsa, invite, 0, 99})),
            "Decline reasons are validated and cannot be sent with consent");
        constexpr auto first = 655353ms;
        constexpr auto second = first + 421ms;
        const auto tick = PairStartTick(first + 4s);
        Check(PairStartDelay(tick, first) == 3997ms &&
            PairStartDelay(tick, second) == 3576ms &&
            PairStartDelay(tick, first - 4s) == 7997ms && PairStartDelay(tick, first + 4s) == -3ms,
            "shared UTC deadline across tick rollover and different receive times");
        const auto later = PairStartTick(first + 6500ms);
        const auto commit = PairCommitTick(later);
        Check(PairStartDelay(later, first) == 6497ms && PairStartDelay(commit, first) < 0ms && PairCommitTick(commit) == later,
            "Repeated proposals and final confirmations have distinct wire timestamps");
        // Simulate both clock directions and delivery after the first proposal is lost.
        const auto normal = PlanStart(later, first + 900ms, 1800ms);
        const auto repeated = PlanStart(later, first + 2750ms, 3650ms);
        Check(!normal.estimated && normal.delay == 5597ms && !repeated.estimated && repeated.delay == 3747ms,
            "A repeated start must keep the original shared time");
        for (const auto skew : {22s, -22s}) {
            const auto estimated = PlanStart(later, first + 900ms + skew, 1800ms);
            Check(estimated.estimated && estimated.delay == 5600ms, "Clock skew blocked the relative countdown");
        }
        const auto delayed = PlanStart(later, first + 25s, 6s);
        Check(delayed.estimated && delayed.delay == PairStartLead - PairBurstTime,
            "Slow acceptance exhausted the estimate");

        // Only the current answer can suppress a retry or authorize the next stage.
        const PairMessage request{PairKind::Invite, Clip::Waltz, invite, 123, 0};
        const PairMessage reply{PairKind::Accept, Clip::Waltz, invite, accept, 0};
        const PairMessage start{PairKind::Start, Clip::Waltz, invite, accept, later};
        const PairMessage aligned{PairKind::Receipt, Clip::Waltz, invite, accept, later};
        const PairMessage confirmed{PairKind::Start, Clip::Waltz, invite, accept, commit};
        Check(ExpectedReply(request, reply) && ExpectedReply(reply, start) &&
            ExpectedReply(start, aligned) && ExpectedReply(aligned, confirmed), "Handshake stalled");
        Check(!ExpectedReply(start, reply) && !ExpectedReply(aligned, start) &&
            !ExpectedReply(start, {PairKind::Receipt, Clip::Waltz, invite, accept, tick}) &&
            !ExpectedReply(reply, {PairKind::Start, Clip::Waltz, invite, accept + 1, later}) &&
            !ExpectedReply(reply, {PairKind::Start, Clip::Waltz, invite, accept, later, true}),
            "Stale, wrong-role or unrelated packet blocked a retry");
        for (auto source_phase = 0ms; source_phase < 50ms; source_phase += 1ms) {
            for (const auto frame : {16ms, 33ms, 50ms}) {
                for (auto render_phase = 0ms; render_phase < frame; render_phase += 1ms) {
                    for (int omitted = -1; omitted < PairBurstTime / 50ms; ++omitted) {
                        for (auto x : {0.0F, -1.01F, 1.68F}) {
                            Check(RecoverShortBurst(source_phase, omitted, frame, render_phase, x),
                                "A full reference and payload survive any one missed checkpoint");
                        }
                    }
                }
            }
        }
    }

    void CheckTranslation()
    {
        const auto origin = CalibrateLoadTranslation({0.03F, -1.24F});
        Check(origin && *origin == LoadTranslation{0.0F, -1.25F}, "Calibration finds the COM wire grid");
        for (std::uint8_t word = 0; word < NeutralTranslation; ++word) {
            const auto sample = EncodeLoadTranslation(*origin, word);
            Check(DecodeLoadTranslation(*origin, sample) == word, "All eight translation words round trip");
            Check(std::abs(sample[0] - (*origin)[0]) <= LoadTranslationStep &&
                std::abs(sample[1] - (*origin)[1]) <= LoadTranslationStep,
                "Both translation axes stay within one wire step");
        }
        Check(EncodeLoadTranslation(*origin, NeutralTranslation) == *origin &&
            DecodeLoadTranslation(*origin, *origin) == Unreadable, "The center is reserved for calibration");
        Check(DecodeLoadTranslation(*origin, {(*origin)[0] + LoadTranslationStep / 2, (*origin)[1]}) == Unreadable,
            "A half-step interpolation is erased");
        Check(!CalibrateLoadTranslation({2048.0F, 0.0F}), "Calibration needs room for one step in both directions");
    }

    void CheckMarkers()
    {
        Check(!Marker::CanMark(NAN) && Marker::Read(INFINITY) == Marker::Phase::Idle &&
            Marker::Read(-INFINITY) == Marker::Phase::Idle, "Invalid transforms never signal a phase");
        for (int i = -8192; i <= 8192; ++i) {
            const auto before = static_cast<float>(i) / 257.0F;
            for (const bool reference : {false, true}) {
                const auto first = Marker::Encode(before, reference, false);
                const auto next = Marker::Encode(before, reference, true);
                Check(std::abs(first - before) <= .625F && std::abs(next - before) <= .625F,
                    "Markers stay within ten quantization steps of the starting pose");
                Check(next - first == .0625F, "Each pulse moves one PlayerHub translation step");
                for (int substep = 0; substep <= 10; ++substep) {
                    const auto x = std::lerp(first, next, substep * .1F);
                    Check(Marker::Read(x) == (reference ? Marker::Phase::Reference : Marker::Phase::Data),
                        "Interpolating between pulses keeps the phase");
                }
            }
        }
    }
}

int main()
{
    CheckMarkers();
    CheckTranslation();
    CheckTiming();
    CheckPairClock();
    CheckPairedMessages();
    Check(!PlaysAlternatePart(false, true) && PlaysAlternatePart(false, false) &&
        PlaysAlternatePart(true, true) && !PlaysAlternatePart(true, false),
        "The inviter plays the selected part and the invitee plays its counterpart");
    const auto motion = Clock::time_point{10s};
    Check(!MayShowPartnerPose(false, true, {}, motion), "A matching still frame cannot activate the partner override");
    Check(MayShowPartnerPose(true, false, motion, motion + 400ms), "Short network stalls keep the existing override");
    Check(!MayShowPartnerPose(true, true, motion, motion + 900ms), "A matching frozen frame cannot keep the override alive");
    Check(MayShowPartnerPose(false, true, motion + 1s, motion + 1s), "New matching motion can recover");
    std::cout << "Pair probe signal checks passed\n";
}
