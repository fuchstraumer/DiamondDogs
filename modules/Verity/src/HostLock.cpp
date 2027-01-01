#include "verity/HostLock.hpp"
#include "io/FileLock.hpp"
#include "process/ProcessIdentity.hpp"
#include "verity/VerityResult.hpp"
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace vy
{
HostLock::~HostLock() noexcept
{
    Release();
}

HostLock::HostLock(HostLock&& other) noexcept :
    fileLock{ std::move(other.fileLock) }
{
}

HostLock& HostLock::operator=(HostLock&& other) noexcept
{
    if (this != &other)
    {
        fileLock = std::move(other.fileLock);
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
    const uint32_t pid = foundation::process::CurrentProcess().Id;
    const std::string pidText = std::to_string(pid) + "\n";
    const foundation::io::FileLockResult lockResult = fileLock.TryAcquire(candidatePath, pidText);

    switch (lockResult)
    {
    case foundation::io::FileLockResult::Success:
        return HostLockResult
        {
            .Code = VerityCode::Success,
            .Message = {},
        };
    case foundation::io::FileLockResult::AlreadyHeld:
        return HostLockResult
        {
            .Code = VerityCode::HostAlreadyLocked,
            .Message = "This HostLock already holds a lock.",
        };
    case foundation::io::FileLockResult::AlreadyLocked:
        return HostLockResult
        {
            .Code = VerityCode::HostAlreadyLocked,
            .Message = "Project is already locked by another Verity host.",
        };
    case foundation::io::FileLockResult::IoError:
    case foundation::io::FileLockResult::Invalid:
    {
        const std::string_view reason = foundation::io::ToString(lockResult);
        return HostLockResult
        {
            .Code = VerityCode::IoError,
            .Message = "Failed to acquire lock file (" + std::string{ reason } + "): " + candidatePath.string(),
        };
    }
    }

    return HostLockResult
    {
        .Code = VerityCode::IoError,
        .Message = "Failed to acquire lock file: " + candidatePath.string(),
    };
}

void HostLock::Release() noexcept
{
    fileLock.Release();
}

bool HostLock::IsHeld() const noexcept
{
    return fileLock.IsHeld();
}

const std::filesystem::path& HostLock::LockFilePath() const noexcept
{
    return fileLock.Path();
}
} // namespace vy
