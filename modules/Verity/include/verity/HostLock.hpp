#pragma once
#ifndef DIAMOND_DOGS_VERITY_HOST_LOCK_HPP
#define DIAMOND_DOGS_VERITY_HOST_LOCK_HPP
#include "verity/VerityResult.hpp"
#include <filesystem>
#include <string>

namespace vy
{
struct HostLockResult
{
    VerityCode Code{ VerityCode::Invalid };
    std::string Message;

    [[nodiscard]] constexpr bool Succeeded() const noexcept
    {
        return Code == VerityCode::Success;
    }
};

/** @brief Exclusive non-blocking OS lock file guarding a Verity project root. */
class HostLock
{
public:
    HostLock() noexcept = default;
    ~HostLock() noexcept;

    HostLock(const HostLock&) = delete;
    HostLock& operator=(const HostLock&) = delete;
    HostLock(HostLock&& other) noexcept;
    HostLock& operator=(HostLock&& other) noexcept;

    /** @brief Creates `<project_root>/.vy` if needed and exclusively locks `vy.lock`. */
    [[nodiscard]] HostLockResult Acquire(const std::filesystem::path& project_root);

    /** @brief Releases the OS lock and closes the handle. Idempotent. */
    void Release() noexcept;

    /** @brief Returns true when this object currently holds the lock. */
    [[nodiscard]] bool IsHeld() const noexcept;

    /** @brief Returns the path to the lock file when held, or empty when released. */
    [[nodiscard]] const std::filesystem::path& LockFilePath() const noexcept;

private:
    void* nativeHandle{ nullptr };
    std::filesystem::path lockPath;
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_HOST_LOCK_HPP
