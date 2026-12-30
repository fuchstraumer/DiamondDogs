#include "io/DirectoryWatcher.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace foundation::io
{
namespace
{
    constexpr DWORD k_IdleTimeoutMs = 50;
    constexpr DWORD k_NotifyFilter = FILE_NOTIFY_CHANGE_FILE_NAME |
                                     FILE_NOTIFY_CHANGE_LAST_WRITE |
                                     FILE_NOTIFY_CHANGE_SIZE;

    [[nodiscard]] std::string WideToUtf8Generic(std::wstring_view wide_path);
    void RunWatcherLoop(const std::filesystem::path& root_dir,
                        DirectoryWatchCallbackFn callback,
                        void* user_data,
                        HANDLE stop_event,
                        HANDLE scan_event,
                        const std::atomic<bool>& stop_requested);
} // namespace

struct DirectoryWatcher::State
{
    HANDLE StopEvent{ nullptr };
    HANDLE ScanEvent{ nullptr };
    std::atomic<bool> Running{ false };
    std::atomic<bool> StopRequested{ false };
    std::thread WatcherThread;
};

DirectoryWatcher::DirectoryWatcher() :
    state{ std::make_unique<State>() }
{
    state->StopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    state->ScanEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

DirectoryWatcher::~DirectoryWatcher()
{
    Stop();

    if (state != nullptr)
    {
        if (state->StopEvent != nullptr)
        {
            CloseHandle(state->StopEvent);
            state->StopEvent = nullptr;
        }

        if (state->ScanEvent != nullptr)
        {
            CloseHandle(state->ScanEvent);
            state->ScanEvent = nullptr;
        }
    }
}

bool DirectoryWatcher::Start(std::filesystem::path root_dir,
                             DirectoryWatchCallbackFn callback,
                             void* user_data)
{
    if (callback == nullptr || state == nullptr)
    {
        return false;
    }

    if (state->StopEvent == nullptr || state->ScanEvent == nullptr)
    {
        return false;
    }

    bool expected = false;

    if (!state->Running.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        return false;
    }

    state->StopRequested.store(false, std::memory_order_release);
    ResetEvent(state->StopEvent);
    ResetEvent(state->ScanEvent);

    State* rawState = state.get();
    state->WatcherThread = std::thread(
        [rawState, root = std::move(root_dir), callback, user_data]()
        {
            RunWatcherLoop(root,
                           callback,
                           user_data,
                           rawState->StopEvent,
                           rawState->ScanEvent,
                           rawState->StopRequested);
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

    if (state->StopEvent != nullptr)
    {
        SetEvent(state->StopEvent);
    }

    if (state->WatcherThread.joinable())
    {
        state->WatcherThread.join();
    }

    state->Running.store(false, std::memory_order_release);
}

void DirectoryWatcher::RequestScan() noexcept
{
    if (state != nullptr && state->ScanEvent != nullptr)
    {
        SetEvent(state->ScanEvent);
    }
}

bool DirectoryWatcher::IsRunning() const noexcept
{
    return state != nullptr && state->Running.load(std::memory_order_acquire);
}

namespace
{
    std::string WideToUtf8Generic(std::wstring_view wide_path)
    {
        if (wide_path.empty())
        {
            return {};
        }

        const int32_t wideLength = static_cast<int32_t>(wide_path.size());
        const int32_t requiredBytes = WideCharToMultiByte(CP_UTF8,
                                                          0,
                                                          wide_path.data(),
                                                          wideLength,
                                                          nullptr,
                                                          0,
                                                          nullptr,
                                                          nullptr);

        if (requiredBytes <= 0)
        {
            return {};
        }

        std::string utf8(static_cast<size_t>(requiredBytes), '\0');
        WideCharToMultiByte(CP_UTF8,
                            0,
                            wide_path.data(),
                            wideLength,
                            utf8.data(),
                            requiredBytes,
                            nullptr,
                            nullptr);
        std::ranges::replace(utf8, '\\', '/');
        return utf8;
    }

    void RunWatcherLoop(const std::filesystem::path& root_dir,
                        DirectoryWatchCallbackFn callback,
                        void* user_data,
                        HANDLE stop_event,
                        HANDLE scan_event,
                        const std::atomic<bool>& stop_requested)
    {
        HANDLE dirHandle = CreateFileW(root_dir.c_str(),
                                       FILE_LIST_DIRECTORY,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       nullptr,
                                       OPEN_EXISTING,
                                       FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
                                       nullptr);

        HANDLE ioEvent = dirHandle != INVALID_HANDLE_VALUE ? CreateEventW(nullptr, TRUE, FALSE, nullptr) : nullptr;

        if (dirHandle == INVALID_HANDLE_VALUE || ioEvent == nullptr)
        {
            if (dirHandle != INVALID_HANDLE_VALUE)
            {
                CloseHandle(dirHandle);
            }

            if (ioEvent != nullptr)
            {
                CloseHandle(ioEvent);
            }

            HANDLE fallbackHandles[2]
            {
                stop_event,
                scan_event,
            };

            while (!stop_requested.load(std::memory_order_acquire))
            {
                const DWORD waitResult = WaitForMultipleObjects(2, fallbackHandles, FALSE, k_IdleTimeoutMs);

                if (waitResult == WAIT_OBJECT_0)
                {
                    break;
                }

                if (waitResult == WAIT_OBJECT_0 + 1)
                {
                    callback(user_data, DirectoryWatchEventKind::OverflowOrRescan, {});
                    continue;
                }

                if (waitResult == WAIT_TIMEOUT)
                {
                    callback(user_data, DirectoryWatchEventKind::IdleTick, {});
                }
            }

            return;
        }

        alignas(DWORD) std::array<uint8_t, 16384> buffer{};
        OVERLAPPED overlapped{};
        overlapped.hEvent = ioEvent;

        const auto issueRead = [&]() -> bool
        {
            ResetEvent(ioEvent);
            overlapped = OVERLAPPED{};
            overlapped.hEvent = ioEvent;
            const BOOL ok = ReadDirectoryChangesW(dirHandle,
                                                  buffer.data(),
                                                  static_cast<DWORD>(buffer.size()),
                                                  TRUE,
                                                  k_NotifyFilter,
                                                  nullptr,
                                                  &overlapped,
                                                  nullptr);
            return ok != 0;
        };

        bool readPending = issueRead();
        HANDLE handles[3]
        {
            ioEvent,
            stop_event,
            scan_event,
        };

        while (!stop_requested.load(std::memory_order_acquire))
        {
            const DWORD waitResult = WaitForMultipleObjects(3, handles, FALSE, k_IdleTimeoutMs);

            if (waitResult == WAIT_OBJECT_0 + 1)
            {
                break;
            }

            if (waitResult == WAIT_OBJECT_0 + 2)
            {
                callback(user_data, DirectoryWatchEventKind::OverflowOrRescan, {});
                continue;
            }

            if (waitResult == WAIT_TIMEOUT)
            {
                callback(user_data, DirectoryWatchEventKind::IdleTick, {});
                continue;
            }

            if (waitResult == WAIT_OBJECT_0 && readPending)
            {
                DWORD bytesTransferred = 0;
                const BOOL ok = GetOverlappedResult(dirHandle, &overlapped, &bytesTransferred, FALSE);

                if (ok != 0 && bytesTransferred > 0)
                {
                    DWORD offset = 0;

                    for (;;)
                    {
                        const auto* info =
                            reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer.data() + offset);

                        if (info->Action != FILE_ACTION_REMOVED &&
                            info->Action != FILE_ACTION_RENAMED_OLD_NAME)
                        {
                            const std::wstring_view wideRel{
                                info->FileName,
                                info->FileNameLength / sizeof(WCHAR),
                            };
                            const std::string relPath = WideToUtf8Generic(wideRel);
                            callback(user_data, DirectoryWatchEventKind::FileChanged, relPath);
                        }

                        if (info->NextEntryOffset == 0)
                        {
                            break;
                        }

                        offset += info->NextEntryOffset;
                    }
                }
                else
                {
                    callback(user_data, DirectoryWatchEventKind::OverflowOrRescan, {});
                }

                readPending = issueRead();
            }
        }

        if (readPending)
        {
            CancelIoEx(dirHandle, &overlapped);
            DWORD ignored = 0;
            GetOverlappedResult(dirHandle, &overlapped, &ignored, TRUE);
        }

        CloseHandle(ioEvent);
        CloseHandle(dirHandle);
    }
} // namespace

} // namespace foundation::io
