#include "io/UserFolders.hpp"
#include <cstdlib>
#include <filesystem>
#include <string_view>
#include <system_error>

namespace foundation::io
{
    std::filesystem::path UserConfigDirectory(std::string_view application)
    {
        if (application.empty())
        {
            return std::filesystem::path{};
        }

        std::filesystem::path base{};
        const char* xdgConfigHome = std::getenv("XDG_CONFIG_HOME");

        if (xdgConfigHome != nullptr && xdgConfigHome[0] != '\0')
        {
            base = std::filesystem::path{ xdgConfigHome };
        }
        else
        {
            const char* home = std::getenv("HOME");

            if (home == nullptr || home[0] == '\0')
            {
                return std::filesystem::path{};
            }

            base = std::filesystem::path{ home } / ".config";
        }

        const std::filesystem::path folder = base / "DiamondDogs" / std::filesystem::path{ application };
        std::error_code error;
        std::filesystem::create_directories(folder, error);

        if (error)
        {
            return std::filesystem::path{};
        }

        return folder;
    }
}
