#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_IO_DIRECTORY_WATCHER_HPP
#define DIAMOND_DOGS_FOUNDATION_IO_DIRECTORY_WATCHER_HPP
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>

namespace foundation::io
{

enum class DirectoryWatchEventKind : uint8_t
{
    Invalid = 0,
    FileChanged = 1,
    OverflowOrRescan,
    IdleTick,
};

using DirectoryWatchCallbackFn = void (*)(void* user_data,
                                          DirectoryWatchEventKind kind,
                                          std::string_view relative_path);

/** @brief Watches a directory tree on a background thread and invokes a callback for changes, rescans, and
 *  periodic idle ticks. */
class DirectoryWatcher
{
public:
    DirectoryWatcher();
    ~DirectoryWatcher();
    DirectoryWatcher(const DirectoryWatcher&) = delete;
    DirectoryWatcher& operator=(const DirectoryWatcher&) = delete;
    DirectoryWatcher(DirectoryWatcher&&) = delete;
    DirectoryWatcher& operator=(DirectoryWatcher&&) = delete;

    /** @brief Starts watching root_dir recursively. Returns false if already running or if callback is null. */
    [[nodiscard]] bool Start(std::filesystem::path root_dir,
                             DirectoryWatchCallbackFn callback,
                             void* user_data);

    /** @brief Signals the watcher thread to stop and joins it. Safe to call when not running. */
    void Stop();

    /** @brief Wakes the watcher thread to emit OverflowOrRescan. */
    void RequestScan() noexcept;

    /** @brief Returns true while the watcher thread is active. */
    [[nodiscard]] bool IsRunning() const noexcept;

private:
    struct State;

    std::unique_ptr<State> state;
};

} // namespace foundation::io

#endif // !DIAMOND_DOGS_FOUNDATION_IO_DIRECTORY_WATCHER_HPP
