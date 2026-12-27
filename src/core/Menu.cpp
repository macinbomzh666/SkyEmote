// SPDX-License-Identifier: MIT
#include "Menu.h"
#include "MenuSelection.h"

#include "FacePresets.h"
#include "Playback.h"
#include "Favorites.h"
#include "PackWarnings.h"
#include "PairedEmotes.h"
#include "Input.h"
#include <SKSE/SKSE.h>
#include <set>
#include <map>
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>
#include <atomic>
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <format>

namespace SkyEmote
{
    namespace
    {
        // Explicit navigation can show results without selecting any browsing tab.
        MenuNavigation navigation;
        // In-menu actions capture the selection. The wheel and Quick Emote still target the player.
        std::atomic<ActorTarget> selected_actor{PlayerTarget};
        // Loaded before the menu can open. After startup only the render thread edits favorites.
        Favorites favorites;
        std::set<EmoteKey> favorite_keys;
        // Render-thread edits publish copies. Quick Emote reads them on the input
        // thread without racing favorite edits or touching ImGui's private context.
        using Hotkeys = std::map<unsigned, std::optional<Emote>>;
        std::atomic<std::shared_ptr<const Hotkeys>> quick_hotkeys{std::make_shared<const Hotkeys>()};
        using WheelSlots = std::vector<EmoteLocation>;
        std::atomic<std::shared_ptr<const WheelSlots>> wheel_slots{std::make_shared<const WheelSlots>()};

        void IndexFavorites()
        {
            if (!favorites.Error().empty()) SKSE::log::error("Favorites: {}", favorites.Error());
            favorite_keys.clear();
            // The catalogue lives for the session. Retain its exact variants and
            // leave unavailable entries in place so other favorites don't shift.
            auto slots = std::make_shared<WheelSlots>();
            slots->reserve(favorites.Items().size());
            for (const auto& key : favorites.Items()) {
                const auto found = FindEmote(GetPacks(), key);
                slots->push_back(found);
                favorite_keys.insert(found ? EmoteKey{found.pack->id, found.emote->id} : key);
            }
            wheel_slots.store(std::move(slots));
            quick_hotkeys.store(std::make_shared<const Hotkeys>(favorites.ResolveHotkeys(GetPacks())));
        }

        void ToggleFavorite(const EmoteKey& key)
        {
            // Remove the saved alias as well when its current emote is unfavorited.
            auto saved = key;
            for (const auto& item : favorites.Items()) {
                const auto found = FindEmote(GetPacks(), item);
                if (found && found.pack->id == key.pack && found.emote->id == key.emote) {
                    saved = item;
                    break;
                }
            }
            favorites.Toggle(saved);
            IndexFavorites();
        }

        std::string search;
        std::string folded_search;
        // Catalogue entries load once. Rebuild search rows when the query, variant
        // choice or held pose changes, rather than scanning every pack each frame.
        bool search_dirty = true;
        // Picker choices survive tab switches but never change a variant's saved ID.
        VariantChoices selected_variants;
        // Binding targets are edited on the render thread.
        std::optional<EmoteKey> binding_favorite;
        std::string hotkey_notice;

        std::string DisplayLabel(std::string text)
        {
            // Tabs and separators interpret ## as hidden text. Separate literal hash pairs.
            for (std::size_t at = 0; (at = text.find("##", at)) != std::string::npos; at += 2) {
                text.insert(at + 1, " ");
            }
            return text;
        }

        void DrawItemLabel(const std::string& label)
        {
            // Labels are literal text. They must not become ImGui IDs or hide text after ##.
            auto minimum = ImGui::GetItemRectMin();
            auto maximum = ImGui::GetItemRectMax();
            const auto padding = ImGui::GetStyle().FramePadding;
            minimum.x += padding.x;
            minimum.y += padding.y;
            maximum.x -= padding.x;
            ImGui::GetWindowDrawList()->PushClipRect(minimum, maximum, true);
            ImGui::GetWindowDrawList()->AddText(minimum, ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
            ImGui::GetWindowDrawList()->PopClipRect();
        }

        bool PlayButton(const std::string& label, float width)
        {
            const bool clicked = ImGui::Button("##play", ImVec2(std::max(width, 1.0F), 0.0F));
            DrawItemLabel(label);
            return clicked;
        }

        void QueueEmote(const Emote& emote, ActorTarget target = PlayerTarget)
        {
            if (emote.action == EmoteAction::Stop) QueueStop(target);
            else QueuePlay(emote.event, emote.name, emote.playback, target);
        }

        float FavoriteHotkeyWidth(const EmoteKey& key)
        {
            const auto code = favorites.Hotkey(key);
            const auto label = code ? MenuKeyLabel(code) : "...";
            return std::max(ImGui::GetFrameHeight(), ImGui::CalcTextSize(label.c_str()).x + ImGui::GetStyle().FramePadding.x * 2.0F);
        }

        void DrawFavoriteHotkey(const EmoteKey& key)
        {
            const auto code = favorites.Hotkey(key);
            const auto label = code ? MenuKeyLabel(code) : "...";
            if (ImGui::Button((DisplayLabel(label) + "###favorite-key").c_str(), ImVec2(FavoriteHotkeyWidth(key), 0.0F))) {
                binding_favorite = key;
                hotkey_notice.clear();
                CaptureFavoriteKey(true);
            }
            if (ImGui::IsItemHovered() && !IsCapturingFavoriteKey()) {
                ImGui::SetTooltip("Hotkey: %s (menu or Quick Emote). Click then press Escape to clear. Right-click also clears.", code ? label.c_str() : "None");
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                favorites.BindHotkey(key, 0);
                IndexFavorites();
                binding_favorite.reset();
                hotkey_notice.clear();
                CaptureFavoriteKey(false);
            }
        }

        void DrawEmoteTooltip(const Emote& emote, const std::string& label)
        {
            if (!ImGui::IsItemHovered() || !ImGui::BeginTooltip()) return;
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetFontSize() * 32.0F);
            ImGui::TextUnformatted(label.c_str());
            ImGui::TextDisabled("%s", emote.action == EmoteAction::Stop ? "Stop animation" :
                emote.playback.mode == PlaybackMode::Loop ? "Looping" : "One shot");
            const auto settings = GetFaceOverrideSettings();
            const auto custom = CustomExpressionPresets();
            const auto* preset = settings->enabled && emote.action == EmoteAction::Play ?
                FindExpressionPreset(*custom, settings->preset) : nullptr;
            const auto* description = preset ? preset->label.c_str() : emote.description.c_str();
            if (*description) {
                ImGui::Spacing();
                ImGui::TextUnformatted(description);
            }
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }

        void DrawRow(const Pack& pack, const Category& category, const MenuRow& row,
            const EmoteKey* saved_key = nullptr, bool show_source = false)
        {
            const auto& primary = *row.primary;
            const auto* chosen = row.chosen;
            const auto& family = row.variants;
            const bool favorite = saved_key != nullptr;
            ImGui::PushID(pack.id.c_str());
            ImGui::PushID(primary.id.c_str());
            // A dropdown always identifies its current variant, including the default.
            const auto variant_label = [&](const Emote& item) {
                if (family.size() < 2 || item.name.ends_with(")")) return item.name;
                if (item.id == primary.id) return item.name + " (Default)";
                for (std::size_t i = 1; i < family.size(); ++i) {
                    if (family[i]->id == item.id) return item.name + " (Variant " + std::to_string(i + 1) + ")";
                }
                return item.name + " (Variant)";
            };
            const EmoteKey family_key{pack.id, primary.id};
            const EmoteKey key{pack.id, chosen->id};
            const bool selected = favorite || favorite_keys.contains(key);
            if (ImGui::Button(selected ? "-" : "+", ImVec2(ImGui::GetFrameHeight(), 0.0F))) {
                if (saved_key) {
                    favorites.Toggle(*saved_key);
                    IndexFavorites();
                } else ToggleFavorite(key);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip(selected ? "Remove from favorites" : "Add to favorites");
            ImGui::SameLine();
            const auto indicator_x = ImGui::GetCursorPosX();
            ImGui::TextUnformatted(chosen->playback.mode == PlaybackMode::Loop ? "L" : " ");
            if (ImGui::IsItemHovered() && chosen->playback.mode == PlaybackMode::Loop) ImGui::SetTooltip("Looping");
            ImGui::SameLine();
            ImGui::SetCursorPosX(indicator_x + ImGui::CalcTextSize("L").x + ImGui::GetStyle().ItemSpacing.x);
            const auto picker_width = favorite && saved_key ? FavoriteHotkeyWidth(*saved_key) : ImGui::GetFrameHeight();
            const auto button_width = ImGui::GetContentRegionAvail().x - picker_width - ImGui::GetStyle().ItemSpacing.x;
            const auto label = favorite || show_source ? chosen->name + " (" + pack.name + " -> " + category.name + ")" : variant_label(*chosen);
            if (PlayButton(label, button_width)) {
                hotkey_notice.clear();
                QueueEmote(*chosen, selected_actor.load());
            }
            DrawEmoteTooltip(*chosen, label);
            ImGui::SameLine();
            if (family.size() > 1) {
                if (ImGui::ArrowButton("variants", ImGuiDir_Down)) ImGui::OpenPopup("Variants");
                if (ImGui::BeginPopup("Variants")) {
                    const auto& style = ImGui::GetStyle();
                    const auto max_width = std::max(1.0F, ImGui::GetMainViewport()->WorkSize.x - style.WindowPadding.x * 2.0F);
                    for (const auto* item : family) {
                        ImGui::PushID(item->id.c_str());
                        const auto variant_name = variant_label(*item);
                        const auto width = std::max(250.0F * style.FontScaleMain,
                            ImGui::CalcTextSize(variant_name.c_str()).x + style.FramePadding.x * 2.0F);
                        if (PlayButton(variant_name, std::min(width, max_width))) {
                            selected_variants[family_key] = item->id;
                            search_dirty = true;
                            hotkey_notice.clear();
                            QueueEmote(*item, selected_actor.load());
                            ImGui::CloseCurrentPopup();
                        }
                        DrawEmoteTooltip(*item, variant_name);
                        ImGui::PopID();
                    }
                    ImGui::EndPopup();
                }
            } else if (favorite && saved_key) DrawFavoriteHotkey(*saved_key);
            else ImGui::Dummy(ImVec2(picker_width, ImGui::GetFrameHeight()));
            ImGui::PopID();
            ImGui::PopID();
        }

        void DrawFavorites(const PlaybackStatus& status)
        {
            const auto saved = favorites.Items();
            bool visible = false;
            const auto columns = ImGui::GetContentRegionAvail().x >= ImGui::GetFontSize() * 48.0F ? 2 : 1;
            if (!ImGui::BeginTable("Favorite columns", columns, ImGuiTableFlags_SizingStretchSame)) return;
            for (const auto& key : saved) {
                const auto found = FindEmote(GetPacks(), key);
                if (found) {
                    const auto row = ResolveMenuRow(*found.pack, *found.section,
                        *found.emote, {}, {}, status, true);
                    if (!row.matches) continue;
                    ImGui::TableNextColumn();
                    ImGui::PushID(key.emote.c_str());
                    DrawRow(*found.pack, *found.category, row, &key);
                    ImGui::PopID();
                } else {
                    ImGui::TableNextColumn();
                    ImGui::PushID(key.pack.c_str());
                    ImGui::PushID(key.emote.c_str());
                    if (ImGui::Button("-", ImVec2(ImGui::GetFrameHeight(), 0.0F))) ToggleFavorite(key);
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Remove from favorites");
                    ImGui::SameLine();
                    ImGui::Dummy(ImVec2(ImGui::CalcTextSize("L").x, ImGui::GetFrameHeight()));
                    ImGui::SameLine();
                    ImGui::BeginDisabled();
                    PlayButton(key.emote + " (" + key.pack + ", unavailable)",
                        ImGui::GetContentRegionAvail().x - FavoriteHotkeyWidth(key) - ImGui::GetStyle().ItemSpacing.x);
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    DrawFavoriteHotkey(key);
                    ImGui::PopID();
                    ImGui::PopID();
                }
                visible = true;
            }
            ImGui::EndTable();
            if (!visible) ImGui::TextUnformatted("Use + beside an emote to add a favorite.");
        }

        void DrawGroups(const std::vector<MenuGroup>& groups)
        {
            const auto columns = groups.size() > 1 && ImGui::GetContentRegionAvail().x >= ImGui::GetFontSize() * 48.0F ? 2 : 1;
            std::array<std::vector<std::size_t>, 2> stacks;
            std::array<float, 2> heights{};
            const auto& style = ImGui::GetStyle();
            const auto header = ImGui::GetTextLineHeight() + style.SeparatorTextPadding.y * 2.0F + style.ItemSpacing.y;
            // Keep each section whole and place it in the shorter column. Each column gets
            // one table cell, so a tall neighbor never inserts an empty row below a short section.
            // Manifest order is preserved within each column, including after search filtering.
            for (std::size_t i = 0; i < groups.size(); ++i) {
                const auto column = columns == 2 && heights[1] < heights[0] ? 1 : 0;
                stacks[column].push_back(i);
                heights[column] += header + static_cast<float>(groups[i].rows.size()) * ImGui::GetFrameHeightWithSpacing();
            }
            if (!ImGui::BeginTable("Section columns", columns, ImGuiTableFlags_SizingStretchSame)) return;
            for (int column = 0; column < columns; ++column) {
                ImGui::TableNextColumn();
                for (const auto index : stacks[column]) {
                    const auto& group = groups[index];
                    ImGui::SeparatorText(DisplayLabel(group.section->name).c_str());
                    for (const auto& row : group.rows) DrawRow(*group.pack, *group.category, row);
                }
            }
            ImGui::EndTable();
        }

        void DrawSearch(const PlaybackStatus& status)
        {
            static std::vector<MenuGroup> groups;
            static std::string state, scope;
            if (std::exchange(search_dirty, false) || state != status.state || scope != status.state_scope) {
                groups = SearchMenu(GetPacks(), folded_search, status, selected_variants);
                state = status.state;
                scope = status.state_scope;
            }
            if (groups.empty()) ImGui::TextUnformatted("No matching emotes.");
            else {
                const auto columns = ImGui::GetContentRegionAvail().x >= ImGui::GetFontSize() * 48.0F ? 2 : 1;
                if (ImGui::BeginTable("Search columns", columns, ImGuiTableFlags_SizingStretchSame)) {
                    for (const auto& group : groups) for (const auto& row : group.rows) {
                        ImGui::TableNextColumn();
                        DrawRow(*group.pack, *group.category, row, nullptr, true);
                    }
                    ImGui::EndTable();
                }
            }
        }

        void DrawAnimationControls(const ActorPlaybackView& actor)
        {
            const auto rate = actor.animation_rate;
            const auto support = actor.status.rate_support;
            float speed = static_cast<float>(std::abs(rate)) / NormalAnimationRate;
            bool reverse = rate < 0;
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Solo animation speed");
            ImGui::SameLine();
            const auto& style = ImGui::GetStyle();
            const float reverse_width = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x +
                ImGui::CalcTextSize("Reverse").x + style.ItemSpacing.x;
            ImGui::SetNextItemWidth(std::max(1.0F, std::min(240.0F * style.FontScaleMain,
                ImGui::GetContentRegionAvail().x - reverse_width)));
            const bool speed_changed = ImGui::SliderFloat("##animation-speed", &speed,
                static_cast<float>(MinAnimationRate) / NormalAnimationRate,
                static_cast<float>(MaxAnimationRate) / NormalAnimationRate, "%.1fx",
                ImGuiSliderFlags_AlwaysClamp);
            ImGui::SetItemTooltip("%s", support == AnimationRateSupport::Paired ?
                "Paired emotes play at their authored speed. This sets the speed for your next solo emote." :
                support == AnimationRateSupport::NoMatchingClip ? "SkyEmote couldn't find a clip it can retime for this emote." :
                "Adjust solo playback immediately, including during an emote.");
            ImGui::SameLine();
            const bool reverse_changed = ImGui::Checkbox("Reverse", &reverse);
            ImGui::SetItemTooltip("%s", support == AnimationRateSupport::Paired ?
                "Reverse applies to solo emotes." :
                support == AnimationRateSupport::NoMatchingClip ? "SkyEmote couldn't find a clip it can reverse for this emote." :
                support == AnimationRateSupport::ForwardOnly ? "This animation step plays forward." :
                "Reverse a supported solo clip from its current pose. Setups and state exits play forward.");
            if (speed_changed || reverse_changed) {
                const auto tenths = static_cast<int>(std::lround(speed * NormalAnimationRate));
                SetAnimationRate(actor.target, reverse ? -tenths : tenths);
            }
        }

        void DrawSettings(const ActorPlaybackView& actor)
        {
            const auto settings = GetInputSettings();
            const auto size_field = [](const char* label) {
                const auto& style = ImGui::GetStyle();
                const auto available = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(label).x - style.ItemInnerSpacing.x;
                ImGui::SetNextItemWidth(std::clamp(available, 1.0F, 400.0F * style.FontScaleMain));
            };
            ImGui::SeparatorText("Display");
            auto scale = static_cast<int>(MenuScalePercent());
            size_field("UI scale");
            if (ImGui::SliderInt("UI scale", &scale, MinMenuScalePercent, MaxMenuScalePercent,
                    "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
                SetMenuScalePercent(static_cast<unsigned>(scale));
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) SaveInputSettings();
            ImGui::Spacing();
            ImGui::SeparatorText("Playback");
            ImGui::PushID(static_cast<int>(actor.target));
            DrawAnimationControls(actor);
            ImGui::PopID();
            auto intensity = static_cast<int>(FacePlaybackIntensity());
            size_field("Facial expression intensity");
            if (ImGui::SliderInt("Facial expression intensity", &intensity, 0, MaxFacePlaybackIntensity,
                    "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
                SetMenuFacePlaybackIntensity(static_cast<unsigned>(intensity));
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) SaveInputSettings();
            auto expression = *GetFaceOverrideSettings();
            if (ImGui::Checkbox("Use one expression for all emotes", &expression.enabled)) {
                SetMenuFaceOverrideSettings(expression);
            }
            const auto custom = CustomExpressionPresets();
            const auto* preset = FindExpressionPreset(*custom, expression.preset);
            constexpr auto test_label = "Test expression (5 seconds)###test-expression";
            constexpr auto restart_label = "Restart test (5 seconds)###test-expression";
            const auto& style = ImGui::GetStyle();
            const auto test_width = std::max(ImGui::CalcTextSize(test_label, nullptr, true).x,
                ImGui::CalcTextSize(restart_label, nullptr, true).x) + style.FramePadding.x * 2.0F;
            const auto preset_width = ImGui::GetContentRegionAvail().x - test_width - style.ItemSpacing.x;
            ImGui::SetNextItemWidth(std::clamp(preset_width, 1.0F, 400.0F * style.FontScaleMain));
            const auto preset_label = preset ? DisplayLabel(preset->label) : "Preset unavailable";
            if (ImGui::BeginCombo("##expression-preset", preset_label.c_str())) {
                std::map<std::pair<bool, std::string>, std::vector<const ExpressionPreset*>> groups;
                const auto collect = [&](std::span<const ExpressionPreset> choices) {
                    for (const auto& choice : choices) {
                        const auto group = choice.premade ? "Premade" :
                            choice.source.empty() ? "Custom" : choice.source + " - Custom";
                        groups[{choice.premade, group}].push_back(&choice);
                    }
                };
                collect(*custom);
                collect(BuiltInExpressionPresets());
                const bool has_custom = !groups.empty() && !groups.begin()->first.first;
                if (has_custom && ImGui::IsWindowAppearing()) ImGui::SetScrollY(0.0F);
                for (const auto& [group, choices] : groups) {
                    ImGui::SeparatorText(DisplayLabel(group.second).c_str());
                    for (const auto* choice : choices) {
                        const bool selected = choice == preset;
                        ImGui::PushID(choice);
                        if (ImGui::Selectable(DisplayLabel(choice->label).c_str(), selected)) {
                            preset = choice;
                            expression.preset = choice->key;
                            SetMenuFaceOverrideSettings(expression);
                        }
                        if (selected && !has_custom) ImGui::SetItemDefaultFocus();
                        ImGui::PopID();
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(!preset);
            if (ImGui::Button(FacePreviewActive() ? restart_label : test_label, ImVec2(test_width, 0.0F))) {
                QueueFacePreview(preset->pose);
            }
            ImGui::EndDisabled();
            ImGui::Spacing();
            auto sensitivity = settings.mouse_sensitivity;
            ImGui::SeparatorText("Input");
            size_field("Mouse sensitivity");
            ImGui::BeginDisabled(!settings.sensitivity_limits_available);
            if (ImGui::SliderFloat("Mouse sensitivity", &sensitivity, settings.sensitivity_min, settings.sensitivity_max, "%.2fx",
                ImGuiSliderFlags_AlwaysClamp)) {
                SetMenuMouseSensitivity(sensitivity);
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) SaveInputSettings();
            ImGui::EndDisabled();
            ImGui::TextWrapped("1.0 follows Skyrim's menu cursor. Resolution is handled by the game. Changes apply immediately.");
            if (!settings.sensitivity_limits_available) ImGui::TextWrapped("Skyrim's sensitivity limits are unavailable.");
            ImGui::Spacing();
            if (const auto launcher = LauncherKey(); !launcher.empty()) {
                ImGui::Text("Risa menu key    %s", launcher.c_str());
                ImGui::TextWrapped("Change this key in Risa. Escape also closes SkyEmote.");
            } else {
                const auto key = settings.capturing_key ? std::string("Press a key...") : MenuKeyLabel(settings.menu_key);
                if (ImGui::Button((key + "###menu-key").c_str())) CaptureMenuKey(!settings.capturing_key);
                ImGui::SameLine();
                ImGui::TextUnformatted("Open menu key");
                ImGui::TextWrapped(settings.capturing_key ? "Press a keyboard key. Escape restores [." :
                    "Click the binding to change it. Escape always closes the menu.");
            }
            ImGui::Spacing();
            const auto stop = settings.capturing_stop_key ? std::string("Press a key...") :
                settings.stop_key ? MenuKeyLabel(settings.stop_key) : "...";
            if (ImGui::Button((stop + "###stop-key").c_str())) CaptureStopKey(!settings.capturing_stop_key);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) ClearStopKey();
            ImGui::SameLine();
            ImGui::TextUnformatted("Stop animation key");
            ImGui::TextWrapped(settings.capturing_stop_key ? "Press a keyboard key. Escape clears the binding." :
                "Click then press Escape, or right-click, to unbind.");
            ImGui::TextDisabled("Only works outside the menu, Quick Emote and gesture wheel.");
            ImGui::Spacing();
            const auto quick = settings.capturing_quick_emote_key ? std::string("Press a key...") :
                settings.quick_emote_key ? MenuKeyLabel(settings.quick_emote_key) : "...";
            if (ImGui::Button((quick + "###quick-emote-key").c_str())) CaptureQuickEmoteKey(!settings.capturing_quick_emote_key);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) ClearQuickEmoteKey();
            ImGui::SameLine();
            ImGui::TextUnformatted("Quick Emote key");
            ImGui::TextWrapped("Use favorite hotkeys without opening the menu. Controls stay blocked until you select a favorite, press Escape, or %g seconds pass.", settings.quick_emote_timeout);
            if (settings.capturing_quick_emote_key) ImGui::TextWrapped("Press a keyboard key. Escape clears the binding.");
            ImGui::Spacing();
            const auto wheel = settings.capturing_gesture_wheel_key ? std::string("Press a key...") :
                settings.gesture_wheel_key ? MenuKeyLabel(settings.gesture_wheel_key) : "...";
            if (ImGui::Button((wheel + "###gesture-wheel-key").c_str())) CaptureGestureWheelKey(!settings.capturing_gesture_wheel_key);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) ClearGestureWheelKey();
            ImGui::SameLine();
            ImGui::TextUnformatted("Gesture wheel key");
            ImGui::TextWrapped(settings.capturing_gesture_wheel_key ? "Press a keyboard key. Escape clears the binding." :
                "Hold to show favorites. Move the mouse to select, scroll to change pages and release to play. Center or Escape cancels.");
            if (settings.binding_conflict) ImGui::TextWrapped("That key is already used by another global binding. Choose another.");
            ImGui::Spacing();
            if (ImGui::Button("Reset input settings")) ResetInputSettings();
            ImGui::TextWrapped("Changes are saved automatically to SkyEmote.ini.");
            if (favorites.FindHotkey(settings.menu_key)) {
                ImGui::TextWrapped("The menu key is also assigned to a favorite. Rebind that favorite to use its shortcut.");
            }
        }

        void DrawBrowseTab(const char* label, std::string_view id, ImGuiTabItemFlags flags = 0)
        {
            const bool selected = navigation.page == id;
            if (selected) {
                ImGui::PushStyleColor(ImGuiCol_Tab, ImGui::GetStyleColorVec4(ImGuiCol_TabSelected));
                ImGui::PushStyleColor(ImGuiCol_TabDimmed, ImGui::GetStyleColorVec4(ImGuiCol_TabDimmedSelected));
            }
            // Regular tab items always select a page. Tab buttons let the search
            // view leave every tab unselected without touching ImGui internals.
            const bool clicked = ImGui::TabItemButton(label, flags);
            if (selected) ImGui::PopStyleColor(2);
            if (clicked) navigation.SelectPage(id);
        }

        void DrawCatalogue(const ActorPlaybackView& actor, const PlaybackView& roster, bool search_edited)
        {
            const auto& status = actor.status;
            if (search_edited) navigation.EditSearch(!search.empty());
            const bool paired_available = PairedEmotesAvailable();
            if (!paired_available && navigation.page == "@playerhub") navigation.SelectPage("@favorites");
            if (ImGui::BeginTabBar("Packs", ImGuiTabBarFlags_FittingPolicyScroll)) {
                DrawBrowseTab("Settings###settings", "@settings", ImGuiTabItemFlags_Leading);
                DrawBrowseTab("Favorites###favorites", "@favorites");
                if (paired_available) DrawBrowseTab("Paired###playerhub", "@playerhub");
                // Vanilla precedes addons, which retain the loader's filename order.
                std::vector<const Pack*> ordered;
                for (const auto& pack : GetPacks().packs) {
                    if (pack.id == "vanilla") ordered.insert(ordered.begin(), &pack);
                    else ordered.push_back(&pack);
                }
                for (const auto* item : ordered) {
                    const auto label = DisplayLabel(item->name) + "###pack-" + item->id;
                    DrawBrowseTab(label.c_str(), item->id);
                }
                ImGui::EndTabBar();
            }
            const bool search_active = navigation.page.empty();
            const bool settings_active = navigation.page == "@settings";
            const bool favorites_active = navigation.page == "@favorites";
            const bool paired_active = navigation.page == "@playerhub";
            const Pack* selected_pack = nullptr;
            const Category* selected_category = nullptr;
            for (const auto& pack : GetPacks().packs) {
                if (pack.id == navigation.page) selected_pack = &pack;
            }
            if (!settings_active) {
                CaptureMenuKey(false);
                CaptureStopKey(false);
                CaptureQuickEmoteKey(false);
                CaptureGestureWheelKey(false);
            }
            if (!favorites_active) {
                CaptureFavoriteKey(false);
                binding_favorite.reset();
            }
            if (selected_pack) {
                ImGui::PushID(selected_pack->id.c_str());
                if (ImGui::BeginTabBar("Categories", ImGuiTabBarFlags_FittingPolicyScroll)) {
                    for (const auto& category : selected_pack->categories) {
                        const auto name = DisplayLabel(category.name) + "###" + category.id;
                        if (ImGui::BeginTabItem(name.c_str())) {
                            selected_category = &category;
                            ImGui::EndTabItem();
                        }
                    }
                    ImGui::EndTabBar();
                }
                ImGui::PopID();
            }
            // Only the list scrolls. Tabs stay in the parent window, and each page keeps
            // its own scroll position through the child ID.
            ImGui::PushID(search_active ? "@search" : navigation.page.c_str());
            ImGui::PushID(selected_category ? selected_category->id.c_str() : "");
            const auto footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2.0F + 1.0F;
            const auto height = std::max(1.0F, ImGui::GetContentRegionAvail().y - footer);
            if (search_active && search_edited) ImGui::SetNextWindowScroll(ImVec2(0.0F, 0.0F));
            if (ImGui::BeginChild("Emotes", ImVec2(0.0F, height))) {
                if (settings_active) DrawSettings(actor);
                else if (GetPacks().packs.empty()) ImGui::TextUnformatted("No valid packs loaded. See SkyEmote.log.");
                if (search_active) DrawSearch(status);
                else if (favorites_active) DrawFavorites(status);
                else if (paired_active) DrawPairedEmotes(actor.target, roster);
                else if (selected_pack && selected_category) {
                    const auto groups = CollectMenuGroups(*selected_pack, *selected_category, {}, status, selected_variants);
                    if (groups.empty()) ImGui::TextUnformatted("No emotes in this category.");
                    else DrawGroups(groups);
                }
            }
            ImGui::EndChild();
            ImGui::PopID();
            ImGui::PopID();
        }

        std::string DisplayState(const PlaybackStatus& status)
        {
            if (status.state.empty()) return "None";
            // Built-in states already have human-readable names. Addon state tokens
            // stay private to playback. Resolve their display text through the catalogue.
            if (status.state_scope != "vanilla") {
                for (const auto& pack : GetPacks().packs) if (pack.id == status.state_scope) {
                    for (const auto& category : pack.categories) for (const auto& section : category.sections) {
                        for (const auto& emote : section.emotes) {
                            if (emote.playback.state == status.state) return emote.name;
                        }
                    }
                }
            }
            return status.state;
        }

        const ActorPlaybackView& DrawActorSelector(const PlaybackView& roster)
        {
            static std::uint64_t previous_session{};
            if (std::exchange(previous_session, roster.session) != roster.session) selected_actor.store(PlayerTarget);
            const auto target = selected_actor.load();
            const auto selected = std::ranges::find(roster.npcs, target, &ActorPlaybackView::target);
            const auto* actor = selected == roster.npcs.end() ? &roster.player : &*selected;
            selected_actor.store(actor->target);
            const auto label = [](const ActorPlaybackView& entry) {
                const bool local = entry.target == PlayerTarget;
                auto text = entry.name.empty() ? (local ? std::string("Player") : std::string("Unnamed NPC")) :
                    DisplayLabel(entry.name) + (local ? " (Player)" : "");
                if (entry.playing) text += " *";
                return text;
            };
            ImGui::SetNextItemWidth(std::max(1.0F,
                std::min(360.0F * ImGui::GetStyle().FontScaleMain,
                    ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize("Actor").x - ImGui::GetStyle().ItemInnerSpacing.x)));
            if (ImGui::BeginCombo("Actor", label(*actor).c_str())) {
                const auto draw = [&](const ActorPlaybackView& entry) {
                    ImGui::PushID(static_cast<int>(entry.target));
                    if (ImGui::Selectable((label(entry) + "###actor").c_str(), actor->target == entry.target)) actor = &entry;
                    ImGui::PopID();
                };
                draw(roster.player);
                for (const auto& entry : roster.npcs) draw(entry);
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("Choose which actor to control. * marks an actor playing a SkyEmote animation.");
            selected_actor.store(actor->target);
            return *actor;
        }

        void DrawPlaybackControls(const ActorPlaybackView& actor)
        {
            const auto& style = ImGui::GetStyle();
            const float spacing = style.ItemSpacing.x;
            const float height = ImGui::GetFrameHeight() * 1.25F;
            const float available = ImGui::GetContentRegionAvail().x;
            const auto button_width = [&](const char* text) {
                return ImGui::CalcTextSize(text).x + style.FramePadding.x * 4.0F;
            };
            const float stop = button_width("Stop animation");
            const float all = button_width("Stop all animations");
            const float unstuck = button_width("Unstuck");
            const float state_width = available - stop - all - unstuck - spacing * 3.0F;
            const bool inline_state = state_width >= ImGui::CalcTextSize("State: Playing").x;
            const auto label = "State: " + DisplayState(actor.status) +
                (actor.status.transitioning ? " (transitioning)" : "");
            ImGui::InvisibleButton("##state", ImVec2(inline_state ? state_width : std::max(1.0F, available), height));
            DrawItemLabel(label);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", label.c_str());

            if (inline_state) ImGui::SameLine();
            if (ImGui::Button("Stop animation", ImVec2(stop, height))) QueueStop(actor.target);
            const bool both_stops_fit = stop + spacing + all <= available;
            if (both_stops_fit) ImGui::SameLine();
            if (ImGui::Button("Stop all animations", ImVec2(all, height))) QueueStopAll(actor.target);
            ImGui::SetItemTooltip("Stop SkyEmote playback for all actors.");

            const float used = both_stops_fit ? stop + spacing + all : all;
            if (used + spacing + unstuck <= available) ImGui::SameLine();
            const bool player = actor.target == PlayerTarget;
            ImGui::BeginDisabled(!player);
            if (ImGui::Button("Unstuck", ImVec2(unstuck, height))) QueueUnstuck();
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("%s", player ?
                    "Stop your emote and briefly ragdoll to recover from a frozen pose. Use on level ground." :
                    "Select your character to use Unstuck.");
            }
        }

        void DrawFooter(const CommandResult& result)
        {
            const auto warnings = GetPackWarnings();
            const auto settings_error = GetInputSettings().save_error;
            const auto errors = GetPacks().errors.size() + (favorites.Error().empty() ? 0 : 1);
            std::string summary;
            if (!hotkey_notice.empty()) summary += hotkey_notice + " ";
            if (!settings_error.empty()) summary += "Settings not saved. ";
            if (errors) summary += std::to_string(errors) + " loading error(s). ";
            if (!warnings->empty()) summary += std::to_string(warnings->size()) + " pack warning(s). ";
            if (errors || !settings_error.empty() || !warnings->empty() || result.error) summary += "See SkyEmote.log. ";
            summary += !result.message.empty() ? result.message : "Ready.";
            std::replace(summary.begin(), summary.end(), '\n', ' ');
            std::replace(summary.begin(), summary.end(), '\r', ' ');
            const bool error = errors || !settings_error.empty() || !hotkey_notice.empty() || result.error;
            const auto color = error ? ImVec4(1.0F, 0.35F, 0.35F, 1.0F) :
                !warnings->empty() ? ImVec4(1.0F, 0.8F, 0.3F, 1.0F) : ImGui::GetStyleColorVec4(ImGuiCol_Text);
            const auto text_width = ImGui::GetContentRegionAvail().x;
            ImGui::InvisibleButton("##feedback", ImVec2(std::max(1.0F, text_width), ImGui::GetFrameHeight()));
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            DrawItemLabel(summary);
            ImGui::PopStyleColor();
        }

    }

    void LoadMenuFavorites(const std::filesystem::path& file, const std::filesystem::path& legacy,
        const std::filesystem::path& original)
    {
        favorites.Load(file, legacy, original);
        IndexFavorites();
    }

    bool PlayQuickFavoriteHotkey(unsigned scan_code)
    {
        const auto snapshot = quick_hotkeys.load();
        const auto found = snapshot->find(scan_code);
        if (found == snapshot->end()) return false;
        if (!found->second) {
            SKSE::log::warn("Quick Emote favorite unavailable: scan={}", scan_code);
        } else {
            const auto& emote = *found->second;
            SKSE::log::info("Quick Emote favorite selected: scan={} event={}", scan_code, emote.event);
            QueueEmote(emote);
        }
        return true;
    }

    GestureWheelView BeginGestureWheel()
    {
        return {{}, wheel_slots.load()};
    }

    void PlayWheelFavorite(const GestureWheelView& view)
    {
        const auto selection = view.cursor.Selection(view.slots->size());
        if (selection) {
            const auto& slot = (*view.slots)[*selection];
            if (slot) QueueEmote(*slot.emote);
        }
    }

    bool HandleFavoriteHotkey(unsigned scan_code)
    {
        if (!IsMenuOpen()) return false;
        if (!IsCapturingFavoriteKey()) binding_favorite.reset();
        const auto settings = GetInputSettings();
        if (binding_favorite) {
            if (scan_code == settings.menu_key) {
                hotkey_notice = "That key opens the menu. Choose another key.";
            } else if (scan_code > 0 && scan_code <= 255) {
                favorites.BindHotkey(*binding_favorite, (scan_code == 1 || scan_code == 14) ? 0 : scan_code);
                IndexFavorites();
                CaptureFavoriteKey(false);
                binding_favorite.reset();
                hotkey_notice.clear();
            }
            return true;
        }
        // Typing and rebinding take priority over favorite shortcuts.
        if (ImGui::GetIO().WantTextInput || settings.capturing_key || settings.capturing_stop_key ||
            settings.capturing_quick_emote_key || settings.capturing_gesture_wheel_key) return false;
        const auto key = favorites.FindHotkey(scan_code);
        if (!key) return false;
        const auto found = FindEmote(GetPacks(), *key);
        if (!found) {
            hotkey_notice = "That favorite's pack or emote is unavailable.";
            return true;
        }
        hotkey_notice.clear();
        QueueEmote(*found.emote, selected_actor.load());
        CloseMenu();
        return true;
    }

    void DrawMenu()
    {
        const auto* viewport = ImGui::GetMainViewport();
        const auto maximum = ImVec2(viewport->WorkSize.x * 0.95F, viewport->WorkSize.y * 0.95F);
        const auto scale = ImGui::GetStyle().FontScaleMain;
        ImGui::SetNextWindowSize(ImVec2(viewport->WorkSize.x * 0.85F, viewport->WorkSize.y * 0.8F), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(440.0F * scale, maximum.x), std::min(360.0F * scale, maximum.y)), maximum);
        ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5F, 0.5F));
        static const auto version = SKSE::GetPluginVersion();
        // A stable ImGui ID keeps window/tab state independent of the visible version.
        static const auto title = std::format("SkyEmote v{}.{}.{}###SkyEmote", version.major(), version.minor(), version.patch());
        bool open = true;
        if (ImGui::Begin(title.c_str(), &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            DrawMenuPairInvite();
            const auto roster = GetPlaybackView();
            const auto& actor = DrawActorSelector(*roster);
            DrawPlaybackControls(actor);
            ImGui::Separator();
            ImGui::SetNextItemWidth(-1.0F);
            const bool search_edited = ImGui::InputTextWithHint("##search", "Search emotes across all packs", &search);
            if (search_edited) {
                folded_search = FoldMenuSearch(search);
                search_dirty = true;
            }
            DrawCatalogue(actor, *roster, search_edited);
            ImGui::Separator();
            DrawFooter(actor.result);
            if (binding_favorite && IsCapturingFavoriteKey()) {
                ImGui::SetTooltip("Press a key to bind. Escape clears the binding.");
            }
        }
        ImGui::End();
        if (!open) CloseMenu();
    }
}
