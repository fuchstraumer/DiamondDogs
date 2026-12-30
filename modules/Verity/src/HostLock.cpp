#include "verity/HostLock.hpp"
#include <cstdint>
#include <string>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace vy
{
namespace
{
#if defined(_WIN32)
    HANDLE ToWinHandle(void* ptr) noexcept
    {
        return static_cast<HANDLE>(ptr);
    }

    uint32_t CurrentProcessId() noexcept
    {
        return static_cast<uint32_t>(GetCurrentProcessId());
    }
#else
    int ToPosixFd(void* ptr) noexcept
    {
        if (ptr == nullptr)
        {
            return -1;
        }

        return static_cast<int>(reinterpret_cast<intptr_t>(ptr) - 1);
    }

    void* FromPosixFd(int fd) noexcept
    {
        return reinterpret_cast<void*>(static_cast<intptr_t>(fd) + 1);
    }

    uint32_t CurrentProcessId() noexcept
    {
        return static_cast<uint32_t>(getpid());
    }
#endif
} // namespace

HostLock::~HostLock() noexcept
{
    Release();
}

HostLock::HostLock(HostLock&& other) noexcept :
    nativeHandle{ other.nativeHandle },
    lockPath{ std::move(other.lockPath) }
{
    other.nativeHandle = nullptr;
    other.lockPath.clear();
}

HostLock& HostLock::operator=(HostLock&& other) noexcept
{
    if (this != &other)
    {
        Release();
        nativeHandle = other.nativeHandle;
        lockPath = std::move(other.lockPath);
        other.nativeHandle = nullptr;
        other.lockPath.clear();
    }

    return *this;
}

HostLockResult HostLock::Acquire(const std::filesystem::path& project_root)
{
    if (IsHeld())
    {
        return HostLockResult
        {
            .Code = VerityCode::HostAlreadyLocked,
            .Message = "This HostLock already holds a lock.",
        };
    }

    std::error_code ec;
    const std::filesystem::path metaDir = project_root / ".vy";
    std::filesystem::create_directories(metaDir, ec);

    if (ec)
    {
        return HostLockResult
        {
            .Code = VerityCode::IoError,
            .Message = "Failed to create .vy directory: " + ec.message(),
        };
    }

    const std::filesystem::path candidatePath = metaDir / "vy.lock";
    const std::string pidText = std::to_string(CurrentProcessId()) + "\n";

#if defined(_WIN32)
    HANDLE handle = CreateFileW(candidatePath.c_str(),
                                GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr,
                                OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL,
                                nullptr);

    if (handle == INVALID_HANDLE_VALUE)
    {
        return HostLockResult
        {
            .Code = VerityCode::IoError,
            .Message = "Failed to open lock file: " + candidatePath.string(),
        };
    }

    OVERLAPPED overlapped{};
    if (!LockFileEx(handle,
                    LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                    0,
                    1,
                    0,
                    &overlapped))
    {
        const DWORD err = GetLastError();
        CloseHandle(handle);

        if (err == ERROR_LOCK_VIOLATION)
        {
            return HostLockResult
            {
                .Code = VerityCode::HostAlreadyLocked,
                .Message = "Project is already locked by another Verity host.",
            };
        }

        return HostLockResult
        {
            .Code = VerityCode::IoError,
            .Message = "LockFileEx failed with error code " + std::to_string(err),
        };
    }

    LARGE_INTEGER zero{};
    SetFilePointerEx(handle, zero, nullptr, FILE_BEGIN);
    SetEndOfFile(handle);

    DWORD bytesWritten = 0;
    WriteFile(handle,
              pidText.data(),
              static_cast<DWORD>(pidText.size()),
              &bytesWritten,
              nullptr);
    FlushFileBuffers(handle);

    nativeHandle = static_cast<void*>(handle);
#else
    const int fd = open(candidatePath.c_str(), O_CREAT | O_RDWR, 0644);

    if (fd < 0)
    {
        return HostLockResult
        {
            .Code = VerityCode::IoError,
            .Message = "Failed to open lock file: " + candidatePath.string(),
        };
    }

    if (flock(fd, LOCK_EX | LOCK_NB) != 0)
    {
        const int err = errno;
        close(fd);

        if (err == EWOULDBLOCK || err == EAGAIN)
        {
            return HostLockResult
            {
                .Code = VerityCode::HostAlreadyLocked,
                .Message = "Project is already locked by another Verity host.",
            };
        }

        return HostLockResult
        {
            .Code = VerityCode::IoError,
            .Message = "flock failed with errno " + std::to_string(err),
        };
    }

    static_cast<void>(ftruncate(fd, 0));
    static_cast<void>(lseek(fd, 0, SEEK_SET));
    static_cast<void>(write(fd, pidText.data(), pidText.size()));
    static_cast<void>(fsync(fd));

    nativeHandle = FromPosixFd(fd);
#endif

    lockPath = candidatePath;
    return HostLockResult
    {
        .Code = VerityCode::Success,
        .Message = {},
    };
}

void HostLock::Release() noexcept
{
    if (nativeHandle == nullptr)
    {
        return;
    }

#if defined(_WIN32)
    HANDLE handle = ToWinHandle(nativeHandle);
    OVERLAPPED overlapped{};
    UnlockFileEx(handle, 0, 1, 0, &overlapped);
    CloseHandle(handle);
#else
    const int fd = ToPosixFd(nativeHandle);
    if (fd >= 0)
    {
        static_cast<void>(flock(fd, LOCK_UN));
        close(fd);
    }
#endif

    nativeHandle = nullptr;
    lockPath.clear();
}

bool HostLock::IsHeld() const noexcept
{
    return nativeHandle != nullptr;
}

const std::filesystem::path& HostLock::LockFilePath() const noexcept
{
    return lockPath;
}
} // namespace vy
