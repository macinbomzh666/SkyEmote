// SPDX-License-Identifier: MIT
#pragma once

#include "Menu.h"
#include "Pack.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace SkyEmote
{
    inline void DrawGestureWheel(const GestureWheelView& view)
    {
        // Capture can end between the renderer's visibility check and its read.
        if (!view.slots) return;
        const auto& slots = *view.slots;
        const auto& cursor = view.cursor;
        const auto selected = cursor.Selection(slots.size());
        const auto pages = GestureWheel::Pages(slots.size());
        const auto* viewport = ImGui::GetMainViewport();
        const auto size = viewport->WorkSize;
        if (size.x < 1.0F || size.y < 1.0F) return;
        auto center = viewport->GetWorkCenter();
        center.y -= size.y * 0.05F;
        const auto radius = std::min({size.x * 0.43F, size.y * 0.34F,
            std::max(size.y * 0.25F, ImGui::GetFontSize() * 15.5F)});
        const auto em = std::clamp(ImGui::GetFontSize(), radius * 0.055F, radius * 0.08F);
        const auto inner = radius * GestureWheel::dead_zone;
        const auto text = ImGui::GetColorU32(ImGuiCol_Text);
        constexpr auto faint = IM_COL32(171, 177, 188, 232);
        constexpr auto accent = IM_COL32(227, 214, 255, 255);
        auto* draw = ImGui::GetForegroundDrawList();
        auto* font = ImGui::GetFont();

        // Center up to two lines. ImGui returns the byte boundary of the next
        // glyph, so fitting a long name never splits a UTF-8 character.
        const auto label = [&](ImVec2 at, std::string_view value, float height, float width, ImU32 color) {
            const auto* begin = value.data();
            const auto* end = begin + value.size();
            const auto* split = font->CalcWordWrapPosition(height, begin, end, width);
            const auto line = [&](const char* first, const char* last, float y) {
                if (first == last) return;
                const char* fit{};
                auto length = font->CalcTextSizeA(height, width, 0, first, last, &fit).x;
                std::string shortened;
                if (fit < last) {
                    const auto dots = font->CalcTextSizeA(height, width, 0, "...").x;
                    length = font->CalcTextSizeA(height, width - dots, 0, first, last, &fit).x + dots;
                    shortened.assign(first, fit).append("...");
                    first = shortened.data();
                    last = first + shortened.size();
                }
                const auto x = at.x - 0.5F * length;
                draw->AddText(font, height, {x + 1, y + 1}, IM_COL32(0, 0, 0, 210), first, last);
                draw->AddText(font, height, {x, y}, color, first, last);
            };
            line(begin, split, at.y - height * (split == end ? 0.5F : 1.0F));
            while (split < end && *split == ' ') ++split;
            line(split, end, at.y);
        };

        constexpr auto pi = std::numbers::pi_v<float>;
        constexpr auto step = 2.0F * pi / GestureWheel::sectors;
        for (std::size_t i = 0; i < GestureWheel::sectors; ++i) {
            const auto index = cursor.page * GestureWheel::sectors + i;
            const bool available = index < slots.size() && slots[index];
            const bool active = available && selected == index;
            const auto angle = step * static_cast<float>(i) - 0.5F * pi;
            const auto start = angle - 0.5F * step + 0.009F;
            const auto end = angle + 0.5F * step - 0.009F;
            draw->PathArcTo(center, radius, start, end, 20);
            draw->PathArcTo(center, inner + radius * 0.012F, end, start, 12);
            draw->PathFillConcave(active ? IM_COL32(77, 69, 108, 232) :
                available ? IM_COL32(24, 28, 38, 222) : IM_COL32(18, 22, 30, 152));
            draw->PathArcTo(center, radius - 1.0F, start, end, 20);
            draw->PathStroke(active ? accent : IM_COL32(183, 190, 203, 92), active ? em * 0.14F : 1.0F);
            if (index >= slots.size()) continue;
            const ImVec2 pos{center.x + std::cos(angle) * radius * 0.665F,
                center.y + std::sin(angle) * radius * 0.665F};
            const std::string_view name = available ? std::string_view(slots[index].emote->name) : "Unavailable";
            label(pos, name, em, radius * (i % 4 == 2 ? 0.55F : 0.43F), active ? accent : available ? text : faint);
        }

        draw->AddCircleFilled(center, inner, IM_COL32(14, 17, 24, 236));
        draw->AddCircle(center, inner, IM_COL32(183, 190, 203, 150));
        const auto title = slots.empty() ? "No favorites" : "Favorites";
        label({center.x, center.y - (pages > 1 ? em * 0.6F : 0.0F)}, title, em, inner * 1.8F, text);
        if (pages > 1) {
            const auto page = std::to_string(cursor.page + 1) + " / " + std::to_string(pages);
            label({center.x, center.y + em * 0.65F}, page, em * 0.86F, inner * 1.7F, accent);
        }
        if (cursor.x || cursor.y) {
            const ImVec2 pointer{center.x + cursor.x * radius, center.y + cursor.y * radius};
            draw->AddCircleFilled(pointer, em * 0.27F, IM_COL32(8, 9, 12, 194));
            draw->AddCircle(pointer, em * 0.23F, selected ? accent : text, 0, em * 0.09F);
        }

        std::string caption = slots.empty() ? "Use + in SkyEmote to add favorites" : "Move the mouse to select";
        std::string hint = "Release to cancel";
        if (selected) {
            const auto& slot = slots[*selected];
            if (slot) {
                caption = slot.emote->name + " (" + slot.pack->name + " / " + slot.category->name + ")";
                hint = "Release to play";
            } else {
                caption = "Favorite unavailable";
            }
        }
        if (pages > 1) hint += "     Scroll to change page";
        const auto bottom = center.y + radius;
        label({center.x, bottom + em * 1.8F}, caption, em * 1.22F, size.x * 0.88F, text);
        label({center.x, bottom + em * 3.9F}, hint, em * 0.95F, size.x * 0.88F, accent);
    }
}
