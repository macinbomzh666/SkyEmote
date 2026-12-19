// SPDX-License-Identifier: MIT
#include "UserData.h"

#include <Windows.h>
#include <atomic>
#include <stdexcept>
#include <system_error>
#include <vector>

namespace SkyEmote
{
    namespace
    {
        namespace fs = std::filesystem;
        const Setting defaults[]{
            {L"Input", L"MenuKey", L"26"},
            {L"Input", L"StopKey", L"0"},
            {L"Input", L"QuickEmoteKey", L"0"},
            {L"Input", L"QuickEmoteTimeoutSeconds", L"5"},
            {L"Input", L"GestureWheelKey", L"27"},
            {L"Input", L"MouseSensitivity", L"1.0"},
            {L"Display", L"UIScalePercent", L"100"},
            {L"Display", L"PairInvitePopups", L"1"},
            {L"Playback", L"PairRoundTripMs", L"-1"},
            {L"Playback", L"FacialExpressionIntensity", L"85"},
            {L"Playback", L"OverrideFacialExpression", L"0"},
            {L"Playback", L"FacialExpressionPreset", L"smile"}
        };

        void CheckWindows(BOOL success)
        {
            if (!success) throw std::system_error(static_cast<int>(GetLastError()), std::system_category());
        }

        void WriteIni(const fs::path& file, const fs::path& source, std::span<const Setting> values)
        {
            UserFile staging(file);
            const auto& path = staging.Temporary();
            if (!source.empty()) {
                fs::copy_file(source, path);
                CheckWindows(SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL));
            }
            for (const auto& entry : values) {
                CheckWindows(WritePrivateProfileStringW(entry.section, entry.key, entry.value.c_str(), path.c_str()));
            }
            staging.Commit(source == file);
        }
    }

    UserFile::UserFile(const fs::path& destination) : file(destination), temporary(destination)
    {
        if (file.empty()) throw std::runtime_error("Missing user data path");
        if (!file.parent_path().empty()) fs::create_directories(file.parent_path());
        static std::atomic<unsigned> serial{};
        // A previous process with the same PID may have left a staged file behind.
        do {
            temporary = file;
            temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(++serial) + L".tmp";
        } while (fs::exists(temporary));
    }

    UserFile::~UserFile()
    {
        std::error_code ignored;
        fs::remove(temporary, ignored);
    }

    void UserFile::Commit(bool replace)
    {
        if (replace && fs::exists(file)) {
            auto backup = file;
            backup += ".bak";
            UserFile staged_backup(backup);
            fs::copy_file(file, staged_backup.Temporary());
            CheckWindows(MoveFileExW(staged_backup.Temporary().c_str(), backup.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
        }
        const auto flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
        CheckWindows(MoveFileExW(temporary.c_str(), file.c_str(), flags));
    }

    SettingsFile PrepareSettings(const fs::path& destination, const fs::path& legacy)
    {
        fs::path source;
        try {
            if (destination.empty()) throw std::runtime_error("Missing user data directory");
            auto backup = destination;
            backup += ".bak";
            for (const auto& candidate : {destination, backup, legacy}) {
                if (!candidate.empty() && fs::exists(candidate)) {
                    source = candidate;
                    break;
                }
            }

            std::vector<Setting> missing;
            for (const auto& entry : defaults) {
                wchar_t value[8]{};
                if (source.empty() || !GetPrivateProfileStringW(entry.section, entry.key, L"", value,
                    static_cast<DWORD>(std::size(value)), source.c_str())) missing.push_back(entry);
            }
            if (!source.empty() && missing.size() == std::size(defaults))
                throw std::runtime_error("No readable SkyEmote settings");
            if (source != destination || !missing.empty()) WriteIni(destination, source, missing);
            return {destination, {}};
        } catch (const std::exception& failure) {
            // An inaccessible destination must never redirect writes into the installed mod.
            return {source.empty() ? legacy : source, failure.what()};
        }
    }

    void SaveSettings(const fs::path& file, std::span<const Setting> changes)
    {
        WriteIni(file, file, changes);
    }
}
