// SPDX-License-Identifier: MIT
#include "SelectionCatalogue.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <memory>
#include <string_view>
#include <unordered_map>

namespace SkyEmote
{
    namespace
    {
        using namespace SkyEmoteSelectionAPI;
        struct SelectionCatalogue
        {
            PackCatalogue catalogue;
            bool (*queue_play)(const Emote&);
        };
        std::atomic<std::shared_ptr<const SelectionCatalogue>> published;

        template <std::size_t N>
        std::string_view Read(const char (&buffer)[N])
        {
            const auto end = std::find(buffer, buffer + N, '\0');
            return end == buffer + N ? std::string_view{} : std::string_view(buffer, end);
        }

        template <std::size_t N>
        void Write(char (&buffer)[N], std::string_view source)
        {
            auto count = std::min(N - 1, source.size());
            // The pack parser validates UTF-8. If the next byte is a continuation,
            // drop the incomplete code point from the end of the copy.
            while (count > 0 && count < source.size() && (static_cast<unsigned char>(source[count]) & 0xC0) == 0x80) {
                --count;
            }
            std::memcpy(buffer, source.data(), count);
            buffer[count] = '\0';
        }

        Label DisplayLabel(const Pack& pack, const Emote& emote)
        {
            Label label;
            Write(label.name, emote.name);
            Write(label.pack, pack.name);
            return label;
        }

        EmoteLocation Resolve(const PackCatalogue& catalogue, const Key* key)
        {
            if (!key) return {};
            const auto pack = Read(key->pack);
            const auto emote = Read(key->emote);
            if (!ValidId(pack) || !ValidId(emote)) return {};
            return FindEmote(catalogue, {std::string(pack), std::string(emote)});
        }

        bool Ready() noexcept
        {
            return static_cast<bool>(published.load());
        }

        std::uint32_t List(Entry* out, std::uint32_t capacity) noexcept
        {
            const auto catalogue = published.load();
            if (!catalogue) return 0;
            std::uint32_t count = 0;
            for (const auto& pack : catalogue->catalogue.packs) {
                for (const auto& category : pack.categories) {
                    for (const auto& section : category.sections) {
                        for (const auto& emote : section.emotes) {
                            if (emote.hidden) continue;
                            if (count == std::numeric_limits<std::uint32_t>::max()) return count;
                            if (out && count < capacity) {
                                Entry entry;
                                Write(entry.key.pack, pack.id);
                                Write(entry.key.emote, emote.id);
                                entry.label = DisplayLabel(pack, emote);
                                out[count] = entry;
                            }
                            ++count;
                        }
                    }
                }
            }
            return count;
        }

        bool Describe(const Key* key, Label* out) noexcept
        {
            try {
                const auto catalogue = published.load();
                if (!catalogue || !out) return false;
                const auto found = Resolve(catalogue->catalogue, key);
                if (!found) return false;
                *out = DisplayLabel(*found.pack, *found.emote);
                return true;
            } catch (...) {
                return false;
            }
        }

        bool Queue(const Key* key) noexcept
        {
            try {
                const auto catalogue = published.load();
                if (!catalogue) return false;
                const auto found = Resolve(catalogue->catalogue, key);
                return found && catalogue->queue_play && catalogue->queue_play(*found.emote);
            } catch (...) {
                return false;
            }
        }
    }

    void PublishSelectionCatalogue(const PackCatalogue& catalogue, const std::filesystem::path& data,
        bool direct_available, bool (*queue_play)(const Emote&))
    {
        auto snapshot = std::make_shared<SelectionCatalogue>();
        snapshot->catalogue.packs = catalogue.packs;
        snapshot->queue_play = queue_play;
        std::unordered_map<std::string, bool> clip_files;
        const auto has_clip = [&](std::string_view pack, std::string_view clip) {
            const auto file = ClipPath(pack, clip);
            auto [entry, added] = clip_files.try_emplace(file, false);
            if (added) {
                std::error_code error;
                entry->second = std::filesystem::is_regular_file(data / file, error);
            }
            return entry->second;
        };
        auto& packs = snapshot->catalogue.packs;
        std::erase_if(packs, [](const Pack& pack) { return pack.id.size() >= sizeof(Key::pack); });
        for (auto& pack : packs) {
            for (auto& category : pack.categories) {
                for (auto& section : category.sections) {
                    std::erase_if(section.emotes, [&](const Emote& emote) {
                        if (emote.action != EmoteAction::Play || emote.id.size() >= sizeof(Key::emote)) return true;
                        const auto& options = emote.playback;
                        return !options.clip.empty() && (!direct_available || !has_clip(pack.id, options.clip) ||
                            (!options.loop_clip.empty() && !has_clip(pack.id, options.loop_clip)));
                    });
                }
            }
        }
        published.store(std::move(snapshot));
    }

    const SkyEmoteSelectionAPI::InterfaceV2* GetSelectionAPI(std::uint32_t requested) noexcept
    {
        static const InterfaceV2 api{sizeof(InterfaceV2), Ready, List, Describe, Queue};
        return requested == version ? &api : nullptr;
    }
}
