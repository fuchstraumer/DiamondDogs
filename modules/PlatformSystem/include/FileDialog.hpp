#pragma once
#ifndef DIAMOND_DOGS_PLATFORM_SYSTEM_FILE_DIALOG_HPP
#define DIAMOND_DOGS_PLATFORM_SYSTEM_FILE_DIALOG_HPP
#include <cstdint>
#include <filesystem>
#include <string_view>

// The system's own windows that ask for a file. PlatformWindowSystem opens them. All texts are UTF-8.

struct FileDialogParams
{
    std::string_view Title;
    // "Node graphs", and "*.json"
    std::string_view FilterName;
    std::string_view FilterPattern;
    // Added to a name that has none, without the dot.
    std::string_view DefaultExtension;
    // Where the dialog starts. Empty for the folder of last time, which the system remembers.
    std::filesystem::path Folder;
    std::filesystem::path FileName;
};

enum class FileDialogStatus : uint8_t
{
    Invalid = 0,
    Chosen,
    Cancelled,
    // The system could not show the dialog, or this platform has none.
    Failed,
};

struct FileDialogResult
{
    FileDialogStatus Status{ FileDialogStatus::Invalid };
    // Set for Chosen.
    std::filesystem::path File;
};

#endif // !DIAMOND_DOGS_PLATFORM_SYSTEM_FILE_DIALOG_HPP
