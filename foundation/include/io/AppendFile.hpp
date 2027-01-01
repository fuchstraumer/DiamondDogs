#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_IO_APPEND_FILE_HPP
#define DIAMOND_DOGS_FOUNDATION_IO_APPEND_FILE_HPP
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>

namespace foundation::io
{

enum class AppendFileResult : uint8_t
{
    Invalid = 0,
    Success = 1,
    NotOpen,
    IoError,
};

[[nodiscard]] std::string_view ToString(AppendFileResult result) noexcept;

/** @brief Appends records to a file and flushes each write to disk. Safe to move; single-threaded per instance. */
class AppendFile
{
public:
    AppendFile() noexcept;
    ~AppendFile() noexcept;
    AppendFile(const AppendFile&) = delete;
    AppendFile& operator=(const AppendFile&) = delete;
    AppendFile(AppendFile&& other) noexcept;
    AppendFile& operator=(AppendFile&& other) noexcept;

    /** @brief Creates parent directories if needed and opens file_path for read/write append access. */
    [[nodiscard]] AppendFileResult Open(const std::filesystem::path& file_path);

    /** @brief Closes the file handle. Safe to call when the file is already closed. */
    void Close() noexcept;

    /** @brief Returns true when the file is open. */
    [[nodiscard]] bool IsOpen() const noexcept;

    /** @brief Returns the open file path, or an empty path when closed. */
    [[nodiscard]] const std::filesystem::path& Path() const noexcept;

    /** @brief Seeks to the end of the file, writes every byte, and flushes to disk. */
    [[nodiscard]] AppendFileResult AppendAndFlush(std::span<const std::byte> bytes);

    /** @brief Seeks to the end of the file, writes every character byte, and flushes to disk. */
    [[nodiscard]] AppendFileResult AppendAndFlush(std::string_view text);

    /** @brief Truncates the file to zero bytes and flushes to disk. */
    [[nodiscard]] AppendFileResult TruncateAndFlush();

private:
    struct State;

    std::unique_ptr<State> state;
};

} // namespace foundation::io

#endif // !DIAMOND_DOGS_FOUNDATION_IO_APPEND_FILE_HPP
