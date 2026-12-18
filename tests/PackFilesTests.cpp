// SPDX-License-Identifier: MIT
#include "Pack.h"
#include "PairSignal.h"

#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

#include <json.hpp>

namespace
{
    int checks = 0;

    void Check(bool condition, std::string_view message)
    {
        if (!condition) {
            throw std::runtime_error(std::string(message));
        }
        ++checks;
    }

    struct Directory
    {
        std::filesystem::path path = std::filesystem::temp_directory_path() /
            ("SkyEmote-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

        Directory()
        {
            Check(std::filesystem::create_directory(path), "Cannot create unique test directory");
        }

        ~Directory()
        {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }

        void Write(const std::filesystem::path& name, const std::string& text) const
        {
            std::ofstream file(path / name, std::ios::binary);
            file.write(text.data(), static_cast<std::streamsize>(text.size()));
            file.close();
            Check(!file.fail(), "Cannot write test manifest");
        }
    };

    std::string Role(float seconds, float x)
    {
        std::string bytes = "SEP1";
        const auto write = [&](const auto& value) {
            bytes.append(reinterpret_cast<const char*>(&value), sizeof(value));
        };
        write(1U);
        write(2U);
        write(seconds);
        write(std::uint8_t{14});
        write(1U);
        bytes += "NPC COM [COM ]";
        write(SkyEmote::PoseSample{{x, 0, 0}, {0, 0, 0, 1}});
        return bytes;
    }

    void CheckPairedPacks()
    {
        using namespace SkyEmote::Pairing;
        Directory data;
        std::vector<SkyEmote::PackError> errors;
        const auto load = [&] {
            errors.clear();
            return LoadPairedPacks(data.path, errors);
        };
        Check(load().entries.empty() && errors.empty(), "Paired packs are optional");
        const std::filesystem::path folder = "SKSE/Plugins/SkyEmote/PairedPacks";
        std::filesystem::create_directories(data.path / folder);
        std::filesystem::create_directories(data.path / "SKSE/Plugins/SkyEmote/Clips/demo");
        auto doc = nlohmann::json::parse(R"({
            "schema":1,"id":"demo","name":"Demo","dances":[
            {"id":"swing","name":"Swing","leader":"lead","follower":"follow",
             "right":-12,"forward":60,"turn":120,"loop":false}]})");
        data.Write(folder / "a.json", doc.dump());
        const auto follower = SkyEmote::ClipPath("demo", "follow");
        const auto leader = SkyEmote::ClipPath("demo", "lead");
        data.Write(leader, Role(2, 0));
        Check(load().entries.empty() && errors.size() == 1, "Missing second role accepted");
        data.Write(follower, Role(3, 1));
        Check(load().entries.empty() && errors.size() == 1, "Mismatched paired timing accepted");
        data.Write(follower, Role(2, 1));
        const auto valid = load();
        Check(valid.entries.size() == 1 && errors.empty(), "Valid pair failed to load");
        const auto& entry = valid.entries.front();
        Check(IsPackClip(entry.code) && !entry.loop && entry.right == -12 && entry.turn == 120 &&
            Invitation("Mira", entry, true) == "Join Mira for Demo / Swing as Follower?",
            "One-shot pair lost its formation or role");

        auto adjusted = doc;
        adjusted["height_fit"] = {{"leader", 1.03}, {"follower", 1}, {"range", .08}};
        data.Write(folder / "a.json", adjusted.dump());
        Check(load().entries.empty() && !errors.empty(), "Missing height variants accepted");
        for (const std::string role : {"lead", "follow"}) {
            data.Write(SkyEmote::ClipPath("demo", role + "-tall-leader"), Role(2, 10.8F));
            data.Write(SkyEmote::ClipPath("demo", role + "-tall-follower"), Role(2, 5.4F));
        }
        const auto fitted = load();
        Check(fitted.entries.size() == 1 && errors.empty(), "Height variants failed to load");
        const auto code = fitted.entries.front().code;
        const auto& fit = fitted.entries.front().height_fit.value();
        const auto& source = *fitted.clips.at(code)[0];
        const auto travel = [&](Formation form) {
            return FitRole(source, fit, form, 0).tracks.front().samples.front().translation[0];
        };
        const auto shared = MeasureFormation(fit, {2.06F, 2});
        Check(code == entry.code && shared.scale == 2 && travel(shared) == 0, "Changing the height fit changed the dance identity or reference pose");
        Check(std::abs(travel(MeasureFormation(fit, {1.5F, 1})) - 10) < .001F &&
            std::abs(travel(MeasureFormation(fit, {1.03F * .96F, 1.04F})) - 2.7F / .96F) < .001F &&
            source.tracks.front().samples.front().translation[0] == 0, "Incorrect height blend or shared pose mutated");
        data.Write(SkyEmote::ClipPath("demo", "lead-tall-leader"), Role(3, 1));
        Check(load().entries.empty() && !errors.empty(), "Wrong height variant duration accepted");

        // Side-by-side pairs can label the first and second tracks independently.
        auto& roles = doc["dances"][0]["roles"];
        roles = {"Right", "Right"};
        data.Write(folder / "a.json", doc.dump());
        Check(load().entries.empty() && errors.at(0).location == "/dances/0/roles", "Duplicate roles accepted");
        roles = {"Right", "Left"};
        data.Write(folder / "a.json", doc.dump());
        const auto named = load();
        Check(Invitation("Mira", named.entries.at(0), false) == "Join Mira for Demo / Swing as Right?" &&
            Invitation("Mira", named.entries.at(0), true) == "Join Mira for Demo / Swing as Left?",
            "Custom role order lost");

        // A partner can accept the invitation with different local animation and placement.
        doc["name"] = "Other label";
        auto& dance = doc["dances"][0];
        dance["right"] = 16;
        dance["loop"] = true;
        data.Write(leader, Role(3, 2));
        data.Write(follower, Role(3, 3));
        data.Write(folder / "z.json", doc.dump());
        std::filesystem::remove(data.path / folder / "a.json");
        data.Write(folder / "0.json", "{");
        const auto revised = load();
        const auto packet = DecodePairMessage(EncodePairMessage({PairKind::Invite, entry.code, 42, 7, 0, true}));
        Check(packet && revised.entries.at(0).code == packet->clip && errors.size() == 1,
            "A partner using a different revision could not match the invitation");
        const auto& local = revised.clips.at(packet->clip)[1];
        Check(local->seconds == 3 && local->tracks.front().samples.front().translation[0] == 3 &&
            revised.entries[0].right == 16 && revised.entries[0].loop && valid.clips.at(entry.code)[1]->seconds == 2,
            "Each revision must retain its local motion, duration and formation");

        dance["id"] = "other-dance";
        data.Write(folder / "z.json", doc.dump());
        Check(load().entries.at(0).code != entry.code, "Different dance IDs shared an invitation code");
        dance["id"] = "swing";
        data.Write(folder / "z.json", doc.dump());
        data.Write(folder / "0.json", doc.dump());
        Check(load().entries.empty() && errors.size() == 2, "Duplicate paired packs accepted");
        doc["id"] = "other";
        std::filesystem::create_directories(data.path / "SKSE/Plugins/SkyEmote/Clips/other");
        data.Write(SkyEmote::ClipPath("other", "lead"), Role(3, 2));
        data.Write(SkyEmote::ClipPath("other", "follow"), Role(3, 3));
        data.Write(folder / "0.json", doc.dump());
        const auto separate = load();
        Check(separate.entries.size() == 2 && separate.entries[0].code != separate.entries[1].code && errors.empty(),
            "The same dance ID in two packs should have distinct invitation codes");
        doc["dances"][0]["leader"] = "../lead";
        data.Write(folder / "0.json", doc.dump());
        Check(load().entries.size() == 1 && errors.size() == 1 && errors[0].location == "/dances/0/leader",
            "Unsafe paired path or missing error location");
    }
}

int main(int argc, char** argv)
{
    try {
        CheckPairedPacks();
        Check(argc == 2, "Expected bundled manifest path");
        std::ifstream input(argv[1], std::ios::binary);
        Check(input.is_open(), "Cannot read bundled manifest");
        const std::string text{std::istreambuf_iterator<char>(input), {}};
        const auto fixture = nlohmann::json::parse(text);
        const auto manifest = [&](const std::string& id) {
            auto document = fixture;
            document["id"] = id;
            return document.dump();
        };

        // Verify filename order, case-insensitive extensions, nonrecursive filtering and malformed-file isolation.
        Directory mixed;
        mixed.Write("z.JSON", manifest("last"));
        mixed.Write("a.json", manifest("first"));
        mixed.Write("broken.json", "{");
        mixed.Write("ignored.txt", "{");
        std::filesystem::create_directory(mixed.path / "nested");
        mixed.Write("nested/hidden.json", text);
        std::filesystem::create_directory(mixed.path / "folder.json");
        auto loaded = SkyEmote::LoadPacks(mixed.path);
        Check(loaded.packs.size() == 2 && loaded.errors.size() == 1,
            "Bad/ignored entries affected valid packs");
        Check(loaded.packs.at(0).id == "first" && loaded.packs.at(1).id == "last",
            "Pack order must follow filenames");
        Check(loaded.errors.at(0).file == "broken.json" &&
            loaded.errors.at(0).location.starts_with("byte ") && !loaded.errors.at(0).reason.empty(),
            "Malformed file diagnostic lost its context");
        // Keep the loaded packs and their errors available for the menu.
        SkyEmote::ReloadPacks(mixed.path);
        Check(SkyEmote::GetPacks().packs.size() == 2 && SkyEmote::GetPacks().errors.size() == 1,
            "Stored catalogue lost packs or errors");
        // Report missing directories and files passed as directories.
        loaded = SkyEmote::LoadPacks(mixed.path / "missing");
        Check(loaded.packs.empty() && loaded.errors.size() == 1 && loaded.errors[0].file == "missing",
            "Missing directory needs a diagnostic");
        loaded = SkyEmote::LoadPacks(mixed.path / "a.json");
        Check(loaded.packs.empty() && loaded.errors.size() == 1, "A file is not a pack directory");

        // Reject all files sharing a pack ID while retaining unrelated valid packs.
        Directory conflicts;
        conflicts.Write("one.json", manifest("same"));
        conflicts.Write("two.json", manifest("same"));
        conflicts.Write("valid.json", manifest("keep"));
        loaded = SkyEmote::LoadPacks(conflicts.path);
        Check(loaded.packs.size() == 1 && loaded.packs[0].id == "keep" && loaded.errors.size() == 2,
            "All conflicting pack IDs must be excluded");
        for (const auto& error : loaded.errors) {
            Check((error.file == "one.json" || error.file == "two.json") && error.location == "/id" &&
                error.reason.find("same") != std::string::npos, "Duplicate diagnostic missing identity");
        }

        // Load large valid manifests and retain Unicode names when reporting malformed files.
        Directory invalid;
        auto huge = fixture;
        huge["id"] = "huge";
        huge["name"] = std::string(2 * 1024 * 1024, 'A');
        invalid.Write("huge.json", huge.dump());
        invalid.Write(std::filesystem::path(u8"坏.json"), "{");
        invalid.Write("valid.json", text);
        loaded = SkyEmote::LoadPacks(invalid.path);
        Check(loaded.packs.size() == 2 && loaded.errors.size() == 1, "Large valid manifest was not loaded");
        Check(loaded.packs.at(0).id == "huge" && loaded.packs[0].name.size() == 2 * 1024 * 1024,
            "Large manifest was truncated");
        Check(loaded.errors.at(0).file == "坏.json", "Unicode diagnostic filename was not preserved");

        // Empty directories are valid. Large directories must retain every pack.
        Directory manyFiles;
        loaded = SkyEmote::LoadPacks(manyFiles.path);
        Check(loaded.packs.empty() && loaded.errors.empty(), "Empty directory should be valid");
        // Replacing the catalogue also removes old packs and error messages.
        SkyEmote::ReloadPacks(manyFiles.path);
        Check(SkyEmote::GetPacks().packs.empty() && SkyEmote::GetPacks().errors.empty(),
            "Reloading left a stale catalogue");
        for (int i = 0; i < 128; ++i) {
            manyFiles.Write(std::to_string(i) + ".json", manifest("p" + std::to_string(i)));
        }
        loaded = SkyEmote::LoadPacks(manyFiles.path);
        Check(loaded.packs.size() == 128 && loaded.errors.empty(), "128 manifests should load");
        manyFiles.Write("overflow.json", manifest("overflow"));
        loaded = SkyEmote::LoadPacks(manyFiles.path);
        Check(loaded.packs.size() == 129 && loaded.errors.empty(),
            "All manifests beyond the old 128 cap must load");
        std::cout << checks << " pack-file checks passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
