#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_IO_FILE_LOCK_HPP
#define DIAMOND_DOGS_FOUNDATION_IO_FILE_LOCK_HPP
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>

namespace foundation::io
{

enum class FileLockResult : uint8_t
{
    Invalid = 0,
    Success = 1,
    AlreadyHeld,
    AlreadyLocked,
    IoError,
};

[[nodiscard]] std::string_view ToString(FileLockResult result) noexcept;

/** @brief Holds a non-blocking exclusive advisory lock on a file until Release() or destruction. Safe to move;
 *  single-threaded per instance. */
class FileLock
{
public:
    FileLock() noexcept;
    ~FileLock() noexcept;
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    FileLock(FileLock&& other) noexcept;
    FileLock& operator=(FileLock&& other) noexcept;

    /** @brief Creates parent directories if needed, opens lock_file_path, and acquires a non-blocking exclusive
     *  lock. When payload_text is non-empty, replaces the file contents and flushes them after locking. */
    [[nodiscard]] FileLockResult TryAcquire(const std::filesystem::path& lock_file_path,
                                            std::string_view payload_text);

    /** @brief Unlocks and closes the held lock file. Safe to call when no lock is held. */
    void Release() noexcept;

    /** @brief Returns true when this object currently holds an acquired lock. */
    [[nodiscard]] bool IsHeld() const noexcept;

    /** @brief Returns the locked file path, or an empty path when no lock is held. */
    [[nodiscard]] const std::filesystem::path& Path() const noexcept;

private:
    struct State;

    std::unique_ptr<State> state;
};

} // namespace foundation::io

#endif // !DIAMOND_DOGS_FOUNDATION_IO_FILE_LOCK_HPP
