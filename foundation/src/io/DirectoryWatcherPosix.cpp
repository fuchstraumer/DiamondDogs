#include "io/DirectoryWatcher.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <utility>

namespace foundation::io
{
namespace
{
    constexpr int32_t k_IdleTimeoutMs = 50;
    constexpr uint32_t k_WatchMask = IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB |
                                     IN_MOVED_FROM | IN_MOVED_TO | IN_CREATE |
                                     IN_DELETE | IN_DELETE_SELF | IN_MOVE_SELF;
    constexpr size_t k_EventBufferBytes = 16384u;

    void CloseFd(int32_t& fd) noexcept;
    void SignalEventFd(int32_t fd) noexcept;
    void DrainEventFd(int32_t fd) noexcept;
    void AddWatchesRecursive(int32_t inotify_fd,
                             const std::filesystem::path& dir_path,
                             std::unordered_map<int32_t, std::filesystem::path>& watch_paths);
    [[nodiscard]] std::string RelativeGenericPath(const std::filesystem::path& root_dir,
                                                  const std::filesystem::path& full_path);
    void ProcessInotifyEvents(int32_t inotify_fd,
                              const std::filesystem::path& root_dir,
                              std::unordered_map<int32_t, std::filesystem::path>& watch_paths,
                              DirectoryWatchCallbackFn callback,
                              void* user_data,
                              const std::atomic<bool>& stop_requested);
    void RunWatcherLoop(const std::filesystem::path& root_dir,
                        DirectoryWatchCallbackFn callback,
                        void* user_data,
                        int32_t wake_fd,
                        const std::atomic<bool>& stop_requested,
                        std::atomic<bool>& scan_requested);
} // namespace

struct DirectoryWatcher::State
{
    int32_t WakeFd{ -1 };
    std::atomic<bool> Running{ false };
    std::atomic<bool> StopRequested{ false };
    std::atomic<bool> ScanRequested{ false };
    std::thread WatcherThread;
};

DirectoryWatcher::DirectoryWatcher() :
    state{ std::make_unique<State>() }
{
    state->WakeFd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
}

DirectoryWatcher::~DirectoryWatcher()
{
    Stop();

    if (state != nullptr)
    {
        CloseFd(state->WakeFd);
    }
}

bool DirectoryWatcher::Start(std::filesystem::path root_dir,
                             DirectoryWatchCallbackFn callback,
                             void* user_data)
{
    if (callback == nullptr || state == nullptr || state->WakeFd < 0)
    {
        return false;
    }

    bool expected = false;

    if (!state->Running.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        return false;
    }

    state->StopRequested.store(false, std::memory_order_release);
    state->ScanRequested.store(false, std::memory_order_release);
    DrainEventFd(state->WakeFd);

    State* rawState = state.get();
    state->WatcherThread = std::thread(
        [rawState, root = std::move(root_dir), callback, user_data]()
        {
            RunWatcherLoop(root,
                           callback,
                           user_data,
                           rawState->WakeFd,
                           rawState->StopRequested,
                           rawState->ScanRequested);
        });

    return true;
}

void DirectoryWatcher::Stop()
{
    if (state == nullptr)
    {
        return;
    }

    if (!state->Running.load(std::memory_order_acquire))
    {
        return;
    }

    state->StopRequested.store(true, std::memory_order_release);
    SignalEventFd(state->WakeFd);

    if (state->WatcherThread.joinable())
    {
        state->WatcherThread.join();
    }

    state->Running.store(false, std::memory_order_release);
}

void DirectoryWatcher::RequestScan() noexcept
{
    if (state == nullptr)
    {
        return;
    }

    state->ScanRequested.store(true, std::memory_order_release);
    SignalEventFd(state->WakeFd);
}

bool DirectoryWatcher::IsRunning() const noexcept
{
    return state != nullptr && state->Running.load(std::memory_order_acquire);
}

namespace
{
    void CloseFd(int32_t& fd) noexcept
    {
        if (fd >= 0)
        {
            ::close(fd);
            fd = -1;
        }
    }

    void SignalEventFd(int32_t fd) noexcept
    {
        if (fd < 0)
        {
            return;
        }

        constexpr uint64_t k_One = 1u;
        [[maybe_unused]] ssize_t written = 0;

        do
        {
            written = ::write(fd, &k_One, sizeof(k_One));
        } while (written < 0 && errno == EINTR);
    }

    void DrainEventFd(int32_t fd) noexcept
    {
        if (fd < 0)
        {
            return;
        }

        uint64_t value = 0u;

        while (::read(fd, &value, sizeof(value)) > 0)
        {
        }
    }

    void AddWatchesRecursive(int32_t inotify_fd,
                             const std::filesystem::path& dir_path,
                             std::unordered_map<int32_t, std::filesystem::path>& watch_paths)
    {
        std::error_code statusError;
        const std::filesystem::file_status rootStatus = std::filesystem::symlink_status(dir_path, statusError);

        if (statusError || !std::filesystem::is_directory(rootStatus))
        {
            return;
        }

        const int32_t rootWd = ::inotify_add_watch(inotify_fd, dir_path.c_str(), k_WatchMask);

        if (rootWd >= 0)
        {
            watch_paths.insert_or_assign(rootWd, dir_path);
        }

        std::error_code iterError;
        std::filesystem::recursive_directory_iterator iter{
            dir_path,
            std::filesystem::directory_options::skip_permission_denied,
            iterError
        };

        if (iterError)
        {
            return;
        }

        const std::filesystem::recursive_directory_iterator end;

        while (iter != end)
        {
            std::error_code entryError;
            const std::filesystem::file_status entryStatus = std::filesystem::symlink_status(iter->path(), entryError);

            if (!entryError && std::filesystem::is_directory(entryStatus))
            {
                const int32_t wd = ::inotify_add_watch(inotify_fd, iter->path().c_str(), k_WatchMask);

                if (wd >= 0)
                {
                    watch_paths.insert_or_assign(wd, iter->path());
                }
            }

            iter.increment(iterError);

            if (iterError)
            {
                break;
            }
        }
    }

    std::string RelativeGenericPath(const std::filesystem::path& root_dir,
                                    const std::filesystem::path& full_path)
    {
        std::error_code ec;
        const std::filesystem::path rel = std::filesystem::relative(full_path, root_dir, ec);

        if (ec)
        {
            return full_path.generic_string();
        }

        return rel.generic_string();
    }

    void ProcessInotifyEvents(int32_t inotify_fd,
                              const std::filesystem::path& root_dir,
                              std::unordered_map<int32_t, std::filesystem::path>& watch_paths,
                              DirectoryWatchCallbackFn callback,
                              void* user_data,
                              const std::atomic<bool>& stop_requested)
    {
        alignas(struct inotify_event) std::array<char, k_EventBufferBytes> buffer{};

        while (!stop_requested.load(std::memory_order_acquire))
        {
            const ssize_t bytesRead = ::read(inotify_fd, buffer.data(), buffer.size());

            if (bytesRead < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }

                break;
            }

            if (bytesRead == 0)
            {
                break;
            }

            size_t offset = 0u;
            const size_t totalBytes = static_cast<size_t>(bytesRead);

            while (offset + sizeof(struct inotify_event) <= totalBytes)
            {
                if (stop_requested.load(std::memory_order_acquire))
                {
                    return;
                }

                struct inotify_event event{};
                std::memcpy(&event, buffer.data() + offset, sizeof(event));
                const size_t nextOffset = offset + sizeof(struct inotify_event) + static_cast<size_t>(event.len);

                if (nextOffset > totalBytes)
                {
                    break;
                }

                if ((event.mask & IN_Q_OVERFLOW) != 0u)
                {
                    callback(user_data, DirectoryWatchEventKind::OverflowOrRescan, {});
                    offset = nextOffset;
                    continue;
                }

                if ((event.mask & IN_IGNORED) != 0u)
                {
                    watch_paths.erase(event.wd);
                    offset = nextOffset;
                    continue;
                }

                const auto pathIt = watch_paths.find(event.wd);

                if (pathIt == watch_paths.end())
                {
                    offset = nextOffset;
                    continue;
                }

                std::filesystem::path fullPath = pathIt->second;

                if (event.len > 0u)
                {
                    const char* namePtr = buffer.data() + offset + sizeof(struct inotify_event);
                    const size_t maxNameLen = static_cast<size_t>(event.len);
                    const size_t nameLen = ::strnlen(namePtr, maxNameLen);

                    if (nameLen > 0u)
                    {
                        fullPath /= std::string_view{ namePtr, nameLen };
                    }
                }

                if ((event.mask & IN_ISDIR) != 0u &&
                    (event.mask & (IN_CREATE | IN_MOVED_TO)) != 0u)
                {
                    AddWatchesRecursive(inotify_fd, fullPath, watch_paths);
                    callback(user_data, DirectoryWatchEventKind::OverflowOrRescan, {});
                    offset = nextOffset;
                    continue;
                }

                const std::string relativePath = RelativeGenericPath(root_dir, fullPath);
                callback(user_data, DirectoryWatchEventKind::FileChanged, relativePath);
                offset = nextOffset;
            }
        }
    }

    void RunWatcherLoop(const std::filesystem::path& root_dir,
                        DirectoryWatchCallbackFn callback,
                        void* user_data,
                        int32_t wake_fd,
                        const std::atomic<bool>& stop_requested,
                        std::atomic<bool>& scan_requested)
    {
        int32_t inotifyFd = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        std::unordered_map<int32_t, std::filesystem::path> watchPaths;

        if (inotifyFd >= 0)
        {
            AddWatchesRecursive(inotifyFd, root_dir, watchPaths);

            if (watchPaths.empty())
            {
                CloseFd(inotifyFd);
            }
        }

        while (!stop_requested.load(std::memory_order_acquire))
        {
            std::array<struct pollfd, 2> fds{};
            nfds_t nfds = 1u;
            fds[0].fd = wake_fd;
            fds[0].events = POLLIN;

            if (inotifyFd >= 0)
            {
                fds[1].fd = inotifyFd;
                fds[1].events = POLLIN;
                nfds = 2u;
            }

            const int pollResult = ::poll(fds.data(), nfds, k_IdleTimeoutMs);

            if (stop_requested.load(std::memory_order_acquire))
            {
                break;
            }

            if (pollResult < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }

                break;
            }

            if (pollResult == 0)
            {
                callback(user_data, DirectoryWatchEventKind::IdleTick, {});
                continue;
            }

            if ((fds[0].revents & POLLIN) != 0)
            {
                DrainEventFd(wake_fd);

                if (scan_requested.exchange(false, std::memory_order_acq_rel))
                {
                    callback(user_data, DirectoryWatchEventKind::OverflowOrRescan, {});
                }
            }

            if (nfds == 2u && (fds[1].revents & POLLIN) != 0)
            {
                ProcessInotifyEvents(inotifyFd, root_dir, watchPaths, callback, user_data, stop_requested);
            }
        }

        CloseFd(inotifyFd);
    }
} // namespace

} // namespace foundation::io
