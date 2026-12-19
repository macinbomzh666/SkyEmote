// SPDX-License-Identifier: MIT
#pragma once

#include <filesystem>
#include <span>
#include <string>

namespace SkyEmote
{
    struct SettingsFile
    {
        std::filesystem::path path;
        std::string error;
    };

    struct Setting
    {
        const wchar_t* section;
        const wchar_t* key;
        std::wstring value;
    };

    SettingsFile PrepareSettings(const std::filesystem::path& destination, const std::filesystem::path& legacy);
    void SaveSettings(const std::filesystem::path& file, std::span<const Setting> changes);

    // Stage writes beside the destination so publishing is a same-volume rename.
    class UserFile
    {
    public:
        explicit UserFile(const std::filesystem::path& destination);
        ~UserFile();
        UserFile(const UserFile&) = delete;
        UserFile& operator=(const UserFile&) = delete;
        const std::filesystem::path& Temporary() const { return temporary; }
        void Commit(bool replace);

    private:
        std::filesystem::path file;
        std::filesystem::path temporary;
    };
}
