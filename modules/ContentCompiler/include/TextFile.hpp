#pragma once
#ifndef DIAMOND_DOGS_CC_TEXT_FILE_HPP
#define DIAMOND_DOGS_CC_TEXT_FILE_HPP
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace cc
{

/** Writes the text and flushes it to the disk. The file at this path is always the old one or the whole new one, also
 * after a crash. Returns false if the folder does not exist or is not writable, the disk is full, or another program has
 * the file open. */
[[nodiscard]] bool ReplaceTextFile(const std::filesystem::path& path, std::string_view text);

/** Returns the bytes of the file with no conversion, or nothing if it cannot be read. */
[[nodiscard]] std::optional<std::string> ReadTextFile(const std::filesystem::path& path);

}

#endif // !DIAMOND_DOGS_CC_TEXT_FILE_HPP
