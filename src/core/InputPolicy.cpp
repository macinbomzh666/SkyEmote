// SPDX-License-Identifier: MIT
#include "InputPolicy.h"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace SkyEmote
{
    std::size_t GestureWheel::Pages(std::size_t count)
    {
        return count ? (count - 1) / sectors + 1 : 0;
    }

    void GestureWheel::Move(float dx, float dy)
    {
        // Clamp to the rim so a long flick never needs equally long travel back.
        const float distance = std::hypot(x + dx, y + dy);
        if (!std::isfinite(distance)) {
            x = y = 0.0F;
            return;
        }
        const float radius = std::max(1.0F, distance);
        x = (x + dx) / radius;
        y = (y + dy) / radius;
    }

    void GestureWheel::Scroll(std::size_t count, bool next)
    {
        const auto pages = Pages(count);
        if (pages < 2) return;
        page = next ? (page + 1) % pages : (page ? page - 1 : pages - 1);
    }

    void GestureWheel::Key(unsigned code, bool pressed, unsigned activation)
    {
        // Escape wins even when release and cancellation arrive in one dispatch.
        if (code == 1 && pressed) exit = Exit::Cancel;
        if (code == activation && !pressed && exit == Exit::None) exit = Exit::Release;
    }

    std::optional<std::size_t> GestureWheel::Selection(std::size_t count) const
    {
        if (exit == Exit::Cancel || page >= Pages(count) || x*x + y*y <= dead_zone * dead_zone) return {};
        // Center the first slice at twelve o'clock and advance clockwise.
        constexpr float step = 2.0F * std::numbers::pi_v<float> / sectors;
        const auto sector = static_cast<std::size_t>(std::atan2(x, -y) / step + sectors + 0.5F) % sectors;
        const auto index = page * sectors + sector;
        if (index >= count) return {};
        return index;
    }

    InputCommand ChooseInputCommand(unsigned code, const InputBindings& keys, const KeyContext& context)
    {
        if (context.mode == InputMode::Wheel) return InputCommand::None;
        if (context.mode == InputMode::Quick) return code == 1 ? InputCommand::EndQuick : InputCommand::QuickFavorite;
        if (context.mode == InputMode::Menu && context.binding != KeyCapture::None) return InputCommand::Bind;
        if (context.menu_hotkey_enabled && code == keys.menu && !context.typing &&
            (context.mode == InputMode::Menu || context.can_open)) {
            return InputCommand::ToggleMenu;
        }
        if (context.mode == InputMode::None && !context.typing && context.gameplay_bindings) {
            if (context.can_open && keys.wheel && code == keys.wheel) return InputCommand::BeginWheel;
            if (keys.quick && code == keys.quick) return InputCommand::BeginQuick;
            if (keys.stop && code == keys.stop) return InputCommand::Stop;
        }
        if (context.mode == InputMode::Menu && code == 1) return InputCommand::CloseMenu;
        return InputCommand::None;
    }

    bool ValidInputBinding(unsigned code, KeyCapture target, const InputBindings& keys)
    {
        if (target != KeyCapture::Menu && target != KeyCapture::Stop &&
            target != KeyCapture::Quick && target != KeyCapture::Wheel) return false;
        if (code > 255 || code == 1 || (target == KeyCapture::Menu && !code)) return false;
        return !code || ((target == KeyCapture::Menu || code != keys.menu) &&
            (target == KeyCapture::Stop || code != keys.stop) &&
            (target == KeyCapture::Quick || code != keys.quick) &&
            (target == KeyCapture::Wheel || code != keys.wheel));
    }

    std::optional<BindingChange> RebindInputKey(unsigned code, KeyCapture target, InputBindings keys)
    {
        if (!code || code > 255) return {};
        const bool restoring_menu = target == KeyCapture::Menu && code == 1;
        const auto replacement = code == 1 ? (restoring_menu ? 26u : 0u) : code;
        if (restoring_menu) {
            if (keys.stop == 26) keys.stop = 0;
            if (keys.quick == 26) keys.quick = 0;
            if (keys.wheel == 26) keys.wheel = 0;
        }
        unsigned* binding = nullptr;
        switch (target) {
        case KeyCapture::Menu: binding = &keys.menu; break;
        case KeyCapture::Stop: binding = &keys.stop; break;
        case KeyCapture::Quick: binding = &keys.quick; break;
        case KeyCapture::Wheel: binding = &keys.wheel; break;
        default: return {};
        }
        if (!ValidInputBinding(replacement, target, keys)) return BindingChange{keys, true};
        *binding = replacement;
        return BindingChange{keys, false};
    }

    bool ConsumeInputButton(std::unordered_set<std::uint64_t>& owned, std::uint64_t identity,
        bool pressed, bool capture)
    {
        const bool consume = capture || owned.contains(identity);
        if (consume) {
            if (pressed) owned.insert(identity);
            else owned.erase(identity);
        }
        return consume;
    }

    ContextPosition LocateInputContext(std::span<const std::uint32_t> captured,
        std::span<const std::uint32_t> current)
    {
        if (captured.empty() || current.size() < captured.size() ||
            !std::equal(captured.begin(), captured.end(), current.begin())) return ContextPosition::Replaced;
        return current.size() == captured.size() ? ContextPosition::Current : ContextPosition::Covered;
    }

    CaptureExit CheckCapture(InputMode mode, const CaptureConditions& conditions)
    {
        if (mode == InputMode::None) return CaptureExit::None;
        if (!conditions.focused) return CaptureExit::FocusLost;
        if (!conditions.gameplay) return CaptureExit::GameUnavailable;
        if (mode != InputMode::Quick && !conditions.renderer) return CaptureExit::RendererUnavailable;
        if (mode == InputMode::Menu) return CaptureExit::None;
        if (conditions.context != ContextPosition::Current || conditions.foreign_typing) return CaptureExit::InputTaken;
        return mode == InputMode::Quick && conditions.timed_out ? CaptureExit::Timeout : CaptureExit::None;
    }
}
