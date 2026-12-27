// SPDX-License-Identifier: MIT
#include "StateSequence.h"
#include "PlaybackWindow.h"
#include "ActorTarget.h"
#include "NpcMovement.h"
#include <iostream>
#include <stdexcept>

namespace RE { class Actor {}; class NiAVObject {}; class TESPackage {}; }

namespace
{
    int checks = 0;
    void Check(bool condition, const char* message)
    {
        if (!condition) {
            throw std::runtime_error(message);
        }
        ++checks;
    }
}

int main()
{
    using namespace SkyEmote;
    try {
        // Solo selections and stops supersede commands only for the same actor.
        ActorRequests requests;
        constexpr ActorTarget actor_a = 41;
        constexpr ActorTarget actor_b = 42;
        const auto player_play = requests.Issue(PlayerTarget);
        const auto npc_play = requests.Issue(actor_a);
        const auto npc_stop = requests.Issue(actor_a);
        Check(requests.Current(PlayerTarget, player_play) && !requests.Current(actor_a, npc_play) &&
            requests.Current(actor_a, npc_stop), "Stopping an NPC changed the player's command");

        // A pair is current only while both participants still want it.
        const auto pair = requests.Issue(actor_a, actor_b);
        Check(requests.Current(actor_a, pair, actor_b), "Local pair did not reserve both actors");
        const auto other_pair = requests.Issue(PlayerTarget, actor_b);
        Check(!requests.Current(actor_a, pair, actor_b) && requests.Current(PlayerTarget, other_pair, actor_b),
            "A replacement pair left an obsolete pair current");
        requests.Retire(actor_b);
        Check(!requests.Current(PlayerTarget, other_pair, actor_b), "A pair survived its NPC leaving the roster");
        const auto stop_all = requests.CancelAll();
        Check(stop_all > other_pair && !requests.Current(actor_a, pair) && !requests.Current(PlayerTarget, other_pair),
            "Stop all left earlier commands current");
        const auto after_stop = requests.Issue(actor_b);
        Check(after_stop > stop_all && requests.Current(actor_b, after_stop), "Stop all invalidated a later command");

        // Holds are scoped to the current actor and model, even if an address is reused.
        NpcMovementHolds holds;
        const RE::Actor first, second;
        const RE::NiAVObject first_model, second_model;
        holds.Add(&first, actor_a, &first_model);
        holds.Add(&second, actor_b, &second_model);
        Check(holds.Contains(&first, actor_a, &first_model) &&
            !holds.Contains(&first, actor_b, &first_model) && !holds.Contains(&first, actor_a, &second_model),
            "An old hold applied to a different actor or rebuilt model");
        holds.Remove(&first);
        Check(!holds.Contains(&first, actor_a, &first_model) && holds.Contains(&second, actor_b, &second_model),
            "Releasing one hold affected another actor");
        holds.Clear();
        Check(holds.Empty() && !holds.Contains(&second, actor_b, &second_model), "A hold survived the reload reset");

        // A replaced package or model immediately stops filtering native actions.
        const RE::TESPackage owned, foreign;
        NpcActionHold hold{actor_a, &first_model, &owned, false};
        Check(hold.Blocks(actor_a, &first_model, &owned, {}) &&
            hold.Blocks(actor_a, &first_model, &owned, true) && !hold.Blocks(actor_a, &first_model, &owned, false),
            "A sheathed actor must reject dialogue and drawing but allow sheathing");
        Check(!hold.Blocks(actor_b, &first_model, &owned, {}) && !hold.Blocks(actor_a, &second_model, &owned, {}) &&
            !hold.Blocks(actor_a, &first_model, &foreign, {}) && !hold.Blocks(actor_a, &first_model, nullptr, true),
            "NPC filtering survived replacement or save detachment");
        hold.drawn = true;
        Check(hold.Blocks(actor_a, &first_model, &owned, false) && !hold.Blocks(actor_a, &first_model, &owned, true),
            "Drawn pair role allowed sheathing");
        hold.drawn.reset();
        Check(!hold.Blocks(actor_a, &first_model, &owned, true) && hold.Blocks(actor_a, &first_model, &owned, {}),
            "Native idle prop drawing was filtered");

        // Renew only the short delay we add. Stop must preserve longer native cooldowns.
        NpcTalkDelay talk;
        float timer = 0.2F;
        talk.Hold(timer);
        Check(timer == 0.5F, "Imminent proximity greeting was allowed");
        timer -= 0.1F;
        talk.Hold(timer);
        talk.Release(timer);
        Check(timer > 0.09F && timer < 0.11F, "Release lost the original remaining greeting delay");
        timer = -0.2F;
        talk.Hold(timer);
        talk.Release(timer);
        Check(timer == 0.0F, "An expired greeting stayed blocked after Stop");
        talk.Hold(timer);
        timer = 5.0F;
        talk.Release(timer);
        Check(timer == 5.0F, "Release overwrote a new engine cooldown");
        Check(WithinPairMark(24.000168F, 0, 128, 0) && !WithinPairMark(25, 0, 128, 0),
            "Pair collision rounding or real displacement was handled incorrectly");

        Check(WithinPairMark(24.064783F, 0, 17, 0) && WithinPairMark(0, -42, 0, -17) &&
            WithinPairMark(-30, -30, -11, -13) && WithinPairMark(33, 0, 0, 0),
            "Controller separation interrupted a close pair");
        Check(!WithinPairMark(48, 0, 17, 0) && !WithinPairMark(-25, 0, 17, 0) &&
            !WithinPairMark(2, 25, 17, 0) && !WithinPairMark(100, 0, 0, 0),
            "A displaced actor stayed in a close pair");

        // A pending or repeated transition must neither spam commands nor end a pose immediately.
        NpcStance stance;
        using Step = NpcStance::Result;
        Check(stance.Update(false, false, 0.25) == Step::Wait &&
            stance.Update(false, true, 0.25) == Step::Request &&
            stance.Update(false, true, 0.25) == Step::Wait &&
            stance.Update(false, true, 0.25) == Step::Request, "Incorrect weapon transition retry");
        Check(stance.Update(true, true, 0.1) == Step::Ready &&
            stance.Update(false, true, 0.1) == Step::Request, "A second stance change was ignored");
        Check(stance.Update(false, false, 3.9) == Step::Timeout, "A stalled NPC weapon transition never timed out");

        struct TestHub
        {
            unsigned grant{}, opened{}, closed{}, last{};
            unsigned OpenPoseWindow(const char*) { ++opened; return grant; }
            void ClosePoseWindow(unsigned hold) { ++closed; last = hold; }
        } hub;
        PlaybackWindow<TestHub> window;
        window.Open(nullptr);
        window.Close();
        Check(!hub.opened && !hub.closed, "Solo playback needs no PlayerHub");
        window.Open(&hub);
        window.Close();
        Check(hub.opened == 1 && !hub.closed, "A refused hold must not be released");
        hub.grant = 91;
        window.Open(&hub);
        window.Open(&hub);
        window.Open(&hub);
        Check(hub.opened == 2 && !hub.closed, "Setup, entry and main should share a window");
        window.Close();
        window.Close();
        Check(hub.closed == 1 && hub.last == 91, "Stop and preload should release exactly once");
        hub.grant = 102;
        window.Open(&hub);
        window.Close();
        Check(hub.opened == 3 && hub.closed == 2 && hub.last == 102, "Replacement needs its own hold");
        PlaybackOptions page;
        page.mode = PlaybackMode::Loop;
        page.state_scope = "vanilla";
        page.state = page.requires_state = "Reading";
        page.setup = {{"Read", 3.0, "Reading"}};

        // Quickstart enters from standing. An achieved state skips entry entirely.
        auto plan = PlanStateSequence("Page", page, {});
        Check(!plan.reuse && plan.steps.size() == 2 && plan.steps[0].event == "Read", "Missing quickstart entry");
        HeldState reading{"vanilla", "Reading", {}};
        plan = PlanStateSequence("Page", page, reading);
        Check(plan.reuse && plan.steps.size() == 1 && plan.steps[0].event == "Page", "Reading replayed its entry");
        Check(PlanStateSequence("Page", page, {}).steps.front().event == "Read",
            "A standing actor skipped setup while another actor was reading");

        // Matching labels/events in another pack must not share graph state.
        plan = PlanStateSequence("Page", page, {"other", "Reading", EnteringState{{"Read", 3.0, "Reading"}, 1.0, true}});
        Check(!plan.reuse && !plan.preserve_first && plan.steps.size() == 2, "State leaked between packs");

        // Preserve an accepted entry's elapsed time and duration when selecting its follow-up.
        HeldState entering{"vanilla", "", EnteringState{{"Read", 3.0, "Reading"}, 1.25, true}};
        page.setup[0].seconds = 4.0;
        plan = PlanStateSequence("Page", page, entering);
        Check(plan.reuse && plan.preserve_first && plan.first_elapsed == 1.25 &&
            plan.steps[0].seconds == 3.0 && plan.steps[1].event == "Page", "Entry clock was restarted or reinterpreted");

        // State-only buttons do nothing for an achieved state or their own running primary entry.
        PlaybackOptions read;
        read.mode = PlaybackMode::Loop;
        read.state_scope = "vanilla";
        read.state = "Reading";
        read.state_only = true;
        read.entry_seconds = 3.0;
        Check(PlanStateSequence("Read", read, reading).no_op, "Achieved state was restarted");
        Check(PlanStateSequence("Read", read, entering).no_op, "Running primary entry was restarted");
        Check(PlanStateSequence("Read", read,
            {"vanilla", "Reading", EnteringState{{"Page", 3.5, "Reading"}, 1.0, true}}).no_op,
            "An action within reading caused the parent reading entry to replay");

        // Selecting the entry alone cancels a pending follow-up without replaying that entry.
        entering.entering->main_event = false;
        plan = PlanStateSequence("Read", read, entering);
        Check(!plan.no_op && plan.preserve_first && plan.steps.size() == 1 && plan.first_elapsed == 1.25,
            "Pending page survived selection of the entry alone");

        // An exit is a no-op outside its own state, but completes an in-flight entry before exiting.
        PlaybackOptions end;
        end.state_scope = "vanilla";
        end.requires_state = "Reading";
        Check(PlanStateSequence("EndRead", end, {}).no_op, "Inactive exit started a new entry");
        Check(PlanStateSequence("EndRead", end, {"other", "Reading", {}}).no_op, "Exit affected another pack");
        plan = PlanStateSequence("EndRead", end, reading);
        Check(plan.reuse && plan.steps.size() == 1 && plan.steps[0].event == "EndRead", "Exit reset an achieved state");
        plan = PlanStateSequence("EndRead", end, entering);
        Check(plan.reuse && plan.preserve_first && plan.steps.size() == 2 && plan.steps[1].event == "EndRead",
            "Exit discarded an accepted entry");

        // Multi-stage quickstart resumes after an achieved intermediate state or within its next entry.
        PlaybackOptions float_action;
        float_action.mode = PlaybackMode::Loop;
        float_action.state_scope = "vanilla";
        float_action.state = float_action.requires_state = "Floating";
        float_action.setup = {{"Hover", 2.0, "Hovering"}, {"Rise", 3.0, "Floating"}};
        plan = PlanStateSequence("FloatAction", float_action, {"vanilla", "Hovering", {}});
        Check(plan.reuse && plan.steps.size() == 2 && plan.steps[0].event == "Rise", "Intermediate state was lost");
        plan = PlanStateSequence("FloatAction", float_action,
            {"vanilla", "Hovering", EnteringState{{"Rise", 3.0, "Floating"}, 2.0, true}});
        Check(plan.preserve_first && plan.first_elapsed == 2.0 && plan.steps.size() == 2 && plan.steps[0].event == "Rise",
            "In-flight rise was restarted");
        plan = PlanStateSequence("FloatAction", float_action, {"vanilla", "Floating", {}});
        Check(plan.reuse && plan.steps.size() == 1, "Achieved floating state ran quickstart again");
        // A previous state is no longer safely idle once a different transition has started.
        PlaybackOptions hover = read;
        hover.state = "Hovering";
        plan = PlanStateSequence("Hover", hover,
            {"vanilla", "Hovering", EnteringState{{"Rise", 3.0, "Floating"}, 1.0, true}});
        Check(!plan.no_op && !plan.reuse, "Selecting a prior state preserved an unwanted pending rise");
        // Lowering is a related transition without quickstart, not a reset to standing.
        PlaybackOptions lower;
        lower.mode = PlaybackMode::Loop;
        lower.state_scope = "vanilla";
        lower.requires_state = "Floating (raised)";
        lower.state = "Floating";
        lower.entry_seconds = 5.2;
        lower.state_only = true;
        Check(PlanStateSequence("Lower", lower, {}).no_op, "Lowering quickstarted from standing");
        plan = PlanStateSequence("Lower", lower, {"vanilla", "Floating (raised)", {}});
        Check(plan.reuse && plan.steps.size() == 1 && plan.steps[0].state_after == "Floating",
            "Lowering should retain the lower state without reset");
        plan = PlanStateSequence("Lower", lower,
            {"vanilla", "Floating", EnteringState{{"Rise", 5.2, "Floating (raised)"}, 2.0, true}});
        Check(plan.preserve_first && plan.first_elapsed == 2.0 && plan.steps.size() == 2,
            "Lowering lost an accepted rise");
        // The native exit's lowered pose is not the original entry state that accepts Rise.
        plan = PlanStateSequence("FloatAction", float_action, {"vanilla", "Floating (lowered)", {}});
        Check(!plan.reuse && plan.steps.size() == 3 && plan.steps[0].event == "Hover",
            "A lowered exit pose incorrectly skipped re-entry before rising");
        std::cout << checks << " state-sequence checks passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
