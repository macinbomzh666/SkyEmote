// SPDX-License-Identifier: MIT
#include "Favorites.h"
#include "UserData.h"
#include <json.hpp>
#include <algorithm>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>

namespace SkyEmote
{
    namespace
    {
        struct FavoriteData
        {
            std::vector<EmoteKey> items;
            std::map<EmoteKey, unsigned> bindings;
        };

        FavoriteData ParseFavorites(std::string_view text)
        {
            std::vector<std::set<std::string>> keys;
            const auto json = nlohmann::json::parse(text, [&](int depth, auto event, auto& value) {
                using Event = nlohmann::json::parse_event_t;
                // Favorites contain a root object, an array and flat key objects.
                if (depth > 3 || ((event == Event::object_start || event == Event::array_start) && depth >= 3)) {
                    throw std::runtime_error("Favorites nesting is invalid");
                }
                if (event == Event::object_start) keys.emplace_back();
                if (event == Event::object_end) keys.pop_back();
                if (event == Event::key && !keys.back().insert(value.template get<std::string>()).second) {
                    throw std::runtime_error("Duplicate favorites field");
                }
                return true;
            });
            if (!json.is_object() || json.size() != 2 || !json.contains("schema") ||
                json["schema"] != 1 || !json.contains("favorites") || !json["favorites"].is_array()) {
                throw std::runtime_error("Unsupported favorites format");
            }
            std::vector<EmoteKey> loaded;
            std::set<EmoteKey> seen;
            std::map<EmoteKey, unsigned> bindings;
            std::set<unsigned> used_hotkeys;
            for (const auto& item : json["favorites"]) {
                if (!item.is_object() || item.size() != (item.contains("hotkey") ? 3 : 2) || !item.contains("pack") ||
                    !item.contains("emote") || !item["pack"].is_string() || !item["emote"].is_string()) {
                    throw std::runtime_error("Invalid favorite key");
                }
                EmoteKey key{item["pack"].get<std::string>(), item["emote"].get<std::string>()};
                if (!ValidId(key.pack) || !ValidId(key.emote)) {
                    throw std::runtime_error("Invalid favorite ID");
                }
                unsigned hotkey = 0;
                if (item.contains("hotkey")) {
                    if (!item["hotkey"].is_number_integer() || item["hotkey"] < 2 || item["hotkey"] > 255) {
                        throw std::runtime_error("Invalid favorite hotkey");
                    }
                    hotkey = item["hotkey"].get<unsigned>();
                }
                if (seen.insert(key).second) {
                    if (hotkey && !used_hotkeys.insert(hotkey).second) {
                        throw std::runtime_error("Duplicate favorite hotkey");
                    }
                    loaded.push_back(key);
                    if (hotkey) bindings[key] = hotkey;
                }
            }
            return {std::move(loaded), std::move(bindings)};
        }
    }

    void Favorites::Load(const std::filesystem::path& path, const std::filesystem::path& legacy,
        const std::filesystem::path& original)
    {
        file = path;
        items.clear();
        hotkeys.clear();
        error.clear();
        writable = false;
        auto source = file;
        std::string operation = "load favorites";
        try {
            std::error_code probe_error;
            const bool current = !file.empty() && std::filesystem::exists(file, probe_error);
            if (!current) {
                auto backup = file;
                if (!file.empty()) backup += ".bak";
                for (const auto& candidate : {backup, legacy, original}) {
                    if (candidate.empty()) continue;
                    std::error_code ec;
                    if (std::filesystem::exists(candidate, ec)) {
                        source = candidate;
                        break;
                    }
                    if (ec) probe_error = ec;
                }
                if (source == file) {
                    if (probe_error) throw std::system_error(probe_error);
                    writable = Save({}, {});
                    return;
                }
            }
            std::ifstream input(source, std::ios::binary);
            if (!input) {
                throw std::runtime_error("Cannot open favorites");
            }
            const std::string text{std::istreambuf_iterator<char>(input), {}};
            if (input.bad()) {
                throw std::runtime_error("Cannot read favorites");
            }
            input.close();
            auto loaded = ParseFavorites(text);
            // Even a read-only installation can supply playable favorites.
            items = std::move(loaded.items);
            hotkeys = std::move(loaded.bindings);
            if (probe_error) throw std::system_error(probe_error);
            if (source != file) {
                operation = "copy favorites into user data";
                UserFile staging(file);
                std::filesystem::copy_file(source, staging.Temporary());
                std::filesystem::permissions(staging.Temporary(), std::filesystem::perms::owner_write,
                    std::filesystem::perm_options::add);
                staging.Commit(false);
            }
            writable = true;
        } catch (const std::exception& failure) {
            const auto utf8 = source.u8string();
            error = "Cannot " + operation + ": " + failure.what() + ". Favorites source: " +
                std::string(utf8.begin(), utf8.end()) +
                ". Repair the file or migration destination and restart Skyrim.";
        }
    }

    bool Favorites::Toggle(const EmoteKey& key)
    {
        if (!writable || !ValidId(key.pack) || !ValidId(key.emote)) return false;
        auto candidate = items;
        const auto found = std::find(candidate.begin(), candidate.end(), key);
        const bool removing = found != candidate.end();
        if (removing) candidate.erase(found);
        else candidate.push_back(key);
        auto bindings = hotkeys;
        if (removing) bindings.erase(key);
        return Save(candidate, bindings);
    }

    unsigned Favorites::Hotkey(const EmoteKey& key) const
    {
        const auto found = hotkeys.find(key);
        return found == hotkeys.end() ? 0 : found->second;
    }

    std::optional<EmoteKey> Favorites::FindHotkey(unsigned scan_code) const
    {
        for (const auto& [key, code] : hotkeys) if (code == scan_code) return key;
        return {};
    }

    bool Favorites::BindHotkey(const EmoteKey& key, unsigned scan_code)
    {
        if (!writable || scan_code == 1 || scan_code > 255 ||
            std::find(items.begin(), items.end(), key) == items.end()) return false;
        auto bindings = hotkeys;
        // Assigning an occupied key moves it to this favorite. One press can play only one emote.
        std::erase_if(bindings, [&](const auto& entry) { return entry.first == key || entry.second == scan_code; });
        if (scan_code) bindings[key] = scan_code;
        return Save(items, bindings);
    }

    bool Favorites::Save(const std::vector<EmoteKey>& candidate, const std::map<EmoteKey, unsigned>& bindings)
    {
        nlohmann::json json{{"schema", 1}, {"favorites", nlohmann::json::array()}};
        for (const auto& item : candidate) {
            nlohmann::json entry{{"pack", item.pack}, {"emote", item.emote}};
            if (const auto binding = bindings.find(item); binding != bindings.end()) entry["hotkey"] = binding->second;
            json["favorites"].push_back(entry);
        }
        try {
            UserFile staging(file);
            std::ofstream output(staging.Temporary(), std::ios::binary);
            output.exceptions(std::ios::badbit | std::ios::failbit);
            output << json.dump(2) << '\n';
            output.close();
            staging.Commit(writable);
        } catch (const std::exception& failure) {
            error = "Cannot save favorites: " + std::string(failure.what());
            return false;
        }
        items = candidate;
        hotkeys = bindings;
        error.clear();
        return true;
    }
    std::map<unsigned, std::optional<Emote>> Favorites::ResolveHotkeys(const PackCatalogue& catalogue) const
    {
        std::map<unsigned, std::optional<Emote>> resolved;
        for (const auto& [key, code] : hotkeys) {
            if (!code) continue;
            const auto found = FindEmote(catalogue, key);
            resolved.emplace(code, found ? std::optional<Emote>(*found.emote) : std::nullopt);
        }
        return resolved;
    }

}
