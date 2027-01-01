#include "io/FileLock.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <string_view>
#include <system_error>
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
    [[nodiscard]] const std::filesystem::path& EmptyPath() noexcept;
    [[nodiscard]] OVERLAPPED MakeLockOverlapped() noexcept;
    [[nodiscard]] bool WriteAllBytes(HANDLE handle, std::string_view text) noexcept;
    void UnlockAndClose(HANDLE handle) noexcept;
} // namespace

struct FileLock::State
{
    HANDLE Handle{ INVALID_HANDLE_VALUE };
    std::filesystem::path Path;
};

std::string_view ToString(FileLockResult result) noexcept
{
    switch (result)
    {
    case FileLockResult::Invalid:
        return "Invalid";
    case FileLockResult::Success:
        return "Success";
    case FileLockResult::AlreadyHeld:
        return "AlreadyHeld";
    case FileLockResult::AlreadyLocked:
        return "AlreadyLocked";
    case FileLockResult::IoError:
        return "IoError";
    }

    return "Invalid";
}

FileLock::FileLock() noexcept = default;

FileLock::~FileLock() noexcept
{
    Release();
}

FileLock::FileLock(FileLock&& other) noexcept :
    state{ std::move(other.state) }
{
}

FileLock& FileLock::operator=(FileLock&& other) noexcept
{
    if (this != &other)
    {
        Release();
        state = std::move(other.state);
    }

    return *this;
}

FileLockResult FileLock::TryAcquire(const std::filesystem::path& lock_file_path,
                                    std::string_view payload_text)
{
    if (IsHeld())
    {
        return FileLockResult::AlreadyHeld;
    }

    const std::filesystem::path parent = lock_file_path.parent_path();

    if (!parent.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);

        if (ec)
        {
            return FileLockResult::IoError;
        }
    }

    HANDLE handle = CreateFileW(lock_file_path.c_str(),
                                GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr,
                                OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL,
                                nullptr);

    if (handle == INVALID_HANDLE_VALUE)
    {
        return FileLockResult::IoError;
    }

    OVERLAPPED overlapped = MakeLockOverlapped();
    const BOOL locked = LockFileEx(handle,
                                   LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                                   0,
                                   1,
                                   0,
                                   &overlapped);

    if (locked == 0)
    {
        const DWORD lastError = GetLastError();
        CloseHandle(handle);

        if (lastError == ERROR_LOCK_VIOLATION)
        {
            return FileLockResult::AlreadyLocked;
        }

        return FileLockResult::IoError;
    }

    if (!payload_text.empty())
    {
        LARGE_INTEGER zero{};
        const BOOL sought = SetFilePointerEx(handle, zero, nullptr, FILE_BEGIN);
        const bool wrote = sought != 0 && WriteAllBytes(handle, payload_text);
        const BOOL truncated = wrote && SetEndOfFile(handle) != 0;
        const BOOL flushed = truncated && FlushFileBuffers(handle) != 0;

        if (!flushed)
        {
            UnlockAndClose(handle);
            return FileLockResult::IoError;
        }
    }

    state = std::make_unique<State>(State{
        .Handle = handle,
        .Path = lock_file_path,
    });

    return FileLockResult::Success;
}

void FileLock::Release() noexcept
{
    if (state == nullptr)
    {
        return;
    }

    UnlockAndClose(state->Handle);
    state.reset();
}

bool FileLock::IsHeld() const noexcept
{
    return state != nullptr && state->Handle != INVALID_HANDLE_VALUE;
}

const std::filesystem::path& FileLock::Path() const noexcept
{
    if (state == nullptr)
    {
        return EmptyPath();
    }

    return state->Path;
}

namespace
{
    const std::filesystem::path& EmptyPath() noexcept
    {
        static const std::filesystem::path k_Empty{};
        return k_Empty;
    }

    OVERLAPPED MakeLockOverlapped() noexcept
    {
        OVERLAPPED overlapped{};
        overlapped.Offset = 0;
        overlapped.OffsetHigh = 0x7FFFFFFFu;
        return overlapped;
    }

    bool WriteAllBytes(HANDLE handle, std::string_view text) noexcept
    {
        size_t offset = 0;
        const size_t maxChunk = static_cast<size_t>(std::numeric_limits<DWORD>::max());

        while (offset < text.size())
        {
            const DWORD chunk = static_cast<DWORD>(std::min(text.size() - offset, maxChunk));
            DWORD bytesWritten = 0;
            const BOOL ok = WriteFile(handle, text.data() + offset, chunk, &bytesWritten, nullptr);

            if (ok == 0 || bytesWritten == 0)
            {
                return false;
            }

            offset += static_cast<size_t>(bytesWritten);
        }

        return true;
    }

    void UnlockAndClose(HANDLE handle) noexcept
    {
        if (handle == INVALID_HANDLE_VALUE)
        {
            return;
        }

        OVERLAPPED overlapped = MakeLockOverlapped();
        UnlockFileEx(handle, 0, 1, 0, &overlapped);
        CloseHandle(handle);
    }
} // namespace

} // namespace foundation::io
