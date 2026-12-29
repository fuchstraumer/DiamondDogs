#pragma once
#ifndef DIAMOND_DOGS_PLATFORM_SYSTEM_SHOW_FILE_DIALOG_HPP
#define DIAMOND_DOGS_PLATFORM_SYSTEM_SHOW_FILE_DIALOG_HPP
#include "FileDialog.hpp"
#include <cstdint>

struct GLFWwindow;

enum class FileDialogKind : uint8_t
{
    Invalid = 0,
    Open,
    Save,
};

// One source file per platform. Blocks until the author has answered.
[[nodiscard]] FileDialogResult ShowFileDialog(GLFWwindow* owner, FileDialogKind kind, const FileDialogParams& params);

#endif // !DIAMOND_DOGS_PLATFORM_SYSTEM_SHOW_FILE_DIALOG_HPP
