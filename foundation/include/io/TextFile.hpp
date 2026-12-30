#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_IO_TEXT_FILE_HPP
#define DIAMOND_DOGS_FOUNDATION_IO_TEXT_FILE_HPP
#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace foundation::io
{

/** @brief Writes the text to "<path>.part", flushes it to the disk, and moves it over the target. The file at this
 *  path is always the old one or the whole new one, also after a crash. Returns false if the folder does not
 *  exist or is not writable, the disk is full, or another program has the file open. It deletes the ".part" file
 *  on failure. */
[[nodiscard]] bool ReplaceTextFile(const std::filesystem::path& path, std::string_view text);

/** @brief The same as ReplaceTextFile, for raw bytes. */
[[nodiscard]] bool ReplaceBinaryFile(const std::filesystem::path& path, std::span<const std::byte> bytes);

/** @brief Returns the bytes of the file with no conversion, or nothing if it is not a regular file or cannot be
 *  read. */
[[nodiscard]] std::optional<std::string> ReadTextFile(const std::filesystem::path& path);

/** @brief Returns the bytes of the file, or nothing if it is not a regular file or cannot be read. */
[[nodiscard]] std::optional<std::vector<std::byte>> ReadBinaryFile(const std::filesystem::path& path);

}

#endif // !DIAMOND_DOGS_FOUNDATION_IO_TEXT_FILE_HPP