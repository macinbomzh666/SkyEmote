// SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
#include <cstdint>
#include <unordered_set>
#include <utility>
#include <vector>

namespace SkyEmote
{
    enum class InputMode { None, Menu, Quick, Wheel };
    enum class KeyCapture { None, Menu, Stop, Quick, Favorite, Wheel };
    enum class InputCommand { None, Bind, QuickFavorite, EndQuick, ToggleMenu, BeginQuick, BeginWheel, Stop, CloseMenu };

    // Overlay clicks can still have an attack binding at raw dispatch. Only
    // interrupt for attacks that reach Skyrim's gameplay handler.
    constexpr bool InterruptsEmote(std::string_view action, bool attack_handler)
    {
        if (attack_handler) return action == "Left Attack/Block" || action == "Right Attack/Block";
        return action == "Forward" || action == "Back" || action == "Strafe Left" ||
            action == "Strafe Right" || action == "Jump" || action == "Ready Weapon" ||
            action == "Activate" || action == "Shout" || action == "Sneak" || action == "Auto-Move";
    }

    struct InputBindings
    {
        unsigned menu = 26;
        unsigned stop = 0;
        unsigned quick = 0;
        unsigned wheel = 0;
    };

    // Mouse coordinates are relative to the wheel radius, with positive Y down.
    struct GestureWheel
    {
        static constexpr std::size_t sectors = 8;
        static constexpr float dead_zone = 0.31F;
        enum class Exit { None, Release, Cancel };
        float x{}, y{};
        std::size_t page{};
        Exit exit{};

        static std::size_t Pages(std::size_t count);
        void Move(float dx, float dy);
        void Scroll(std::size_t count, bool next);
        void Key(unsigned code, bool pressed, unsigned activation);
        std::optional<std::size_t> Selection(std::size_t count) const;
    };

    struct KeyContext
    {
        InputMode mode;
        KeyCapture binding;
        bool typing;
        bool can_open;
        bool gameplay_bindings;
        bool menu_hotkey_enabled = true;
    };

    // The adapter checks capture validity before routing each press.
    InputCommand ChooseInputCommand(unsigned code, const InputBindings& keys, const KeyContext& context);
    bool ValidInputBinding(unsigned code, KeyCapture target, const InputBindings& keys);
    // Invalid scan codes return no change. Conflicts preserve the bindings and capture.
    struct BindingChange { InputBindings keys; bool conflict; };
    std::optional<BindingChange> RebindInputKey(unsigned code, KeyCapture target, InputBindings keys);

    // The adapter combines device and code into an identity. Ownership lasts
    // through release even if capture ends while the button is still pressed.
    bool ConsumeInputButton(std::unordered_set<std::uint64_t>& owned, std::uint64_t identity,
        bool pressed, bool capture);

    // Borrow the engine's nodes for one dispatch. Restore our link edits when
    // the downstream chain returns, without changing the caller's head.
    template <class Event, class Consume, class Dispatch>
    void DispatchFilteredInput(Event* const* events, Consume&& consume, Dispatch&& dispatch)
    {
        if (!events) {
            dispatch(events);
            return;
        }
        struct RestoreLinks
        {
            std::vector<std::pair<Event*, Event*>> changed;

            void SetNext(Event* event, Event* next)
            {
                if (event->next == next) return;
                changed.emplace_back(event, event->next);
                event->next = next;
            }

            ~RestoreLinks()
            {
                for (const auto& [event, next] : changed) event->next = next;
            }
        } links;
        Event* head = nullptr;
        Event* tail = nullptr;
        for (auto* event = *events; event;) {
            auto* next = event->next;
            if (!consume(*event)) {
                if (tail) links.SetNext(tail, event);
                else head = event;
                tail = event;
            }
            event = next;
        }
        if (tail) links.SetNext(tail, nullptr);
        dispatch(&head);
    }

    // A newer context can cover ours. Wait for it to leave before popping our
    // reference. A replaced stack gives us no reference that is safe to pop.
    enum class ContextPosition { Current, Covered, Replaced };
    ContextPosition LocateInputContext(std::span<const std::uint32_t> captured,
        std::span<const std::uint32_t> current);

    enum class CaptureExit { None, FocusLost, GameUnavailable, RendererUnavailable, InputTaken, Timeout };
    struct CaptureConditions
    {
        bool focused;
        bool gameplay;
        bool renderer;
        ContextPosition context;
        bool foreign_typing;
        bool timed_out;
    };
    CaptureExit CheckCapture(InputMode mode, const CaptureConditions& conditions);
}
