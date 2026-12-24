#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_IO_USER_FOLDERS_HPP
#define DIAMOND_DOGS_FOUNDATION_IO_USER_FOLDERS_HPP
#include <filesystem>
#include <string_view>

namespace foundation::io
{
    /** @brief The per-user folder for the settings of one application (on Windows,
     *  %LOCALAPPDATA%\DiamondDogs\<application>), created if it does not exist. Empty when the folder cannot be
     *  found or created */
    [[nodiscard]] std::filesystem::path UserConfigDirectory(std::string_view application);
}

#endif // !DIAMOND_DOGS_FOUNDATION_IO_USER_FOLDERS_HPP
