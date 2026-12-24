#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "io/UserFolders.hpp"
#include <array>
#include <filesystem>
#include <string_view>
#include <system_error>

namespace foundation::io
{
    std::filesystem::path UserConfigDirectory(std::string_view application)
    {
        std::array<wchar_t, MAX_PATH> buffer{};
        const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer.data(), static_cast<DWORD>(buffer.size()));

        if (length == 0u || length >= buffer.size() || application.empty())
        {
            return std::filesystem::path{};
        }

        const std::filesystem::path folder = std::filesystem::path{ buffer.data() } / "DiamondDogs" /
                                             std::filesystem::path{ application };
        std::error_code error;
        std::filesystem::create_directories(folder, error);

        if (error)
        {
            return std::filesystem::path{};
        }

        return folder;
    }
}
