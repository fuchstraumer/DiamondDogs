#include "io/FileLock.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <filesystem>
#include <memory>
#include <string_view>
#include <sys/file.h>
#include <sys/types.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace foundation::io
{
namespace
{
    [[nodiscard]] const std::filesystem::path& EmptyPath() noexcept;
    [[nodiscard]] bool WriteAllBytes(int32_t fd, std::string_view text) noexcept;
    void UnlockAndClose(int32_t fd) noexcept;
} // namespace

struct FileLock::State
{
    int32_t Fd{ -1 };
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

    const int32_t fd = ::open(lock_file_path.c_str(), O_CREAT | O_RDWR, 0644);

    if (fd < 0)
    {
        return FileLockResult::IoError;
    }

    if (::flock(fd, LOCK_EX | LOCK_NB) != 0)
    {
        const int32_t err = errno;
        ::close(fd);

        if (err == EWOULDBLOCK || err == EAGAIN)
        {
            return FileLockResult::AlreadyLocked;
        }

        return FileLockResult::IoError;
    }

    if (!payload_text.empty())
    {
        const bool sought = ::lseek(fd, 0, SEEK_SET) >= 0;
        const bool wrote = sought && WriteAllBytes(fd, payload_text);
        const bool truncated = wrote && ::ftruncate(fd, static_cast<off_t>(payload_text.size())) == 0;
        const bool flushed = truncated && ::fsync(fd) == 0;

        if (!flushed)
        {
            UnlockAndClose(fd);
            return FileLockResult::IoError;
        }
    }

    state = std::make_unique<State>(State{
        .Fd = fd,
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

    UnlockAndClose(state->Fd);
    state.reset();
}

bool FileLock::IsHeld() const noexcept
{
    return state != nullptr && state->Fd >= 0;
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

    bool WriteAllBytes(int32_t fd, std::string_view text) noexcept
    {
        size_t offset = 0;

        while (offset < text.size())
        {
            const ssize_t written = ::write(fd, text.data() + offset, text.size() - offset);

            if (written < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }

                return false;
            }

            if (written == 0)
            {
                return false;
            }

            offset += static_cast<size_t>(written);
        }

        return true;
    }

    void UnlockAndClose(int32_t fd) noexcept
    {
        if (fd < 0)
        {
            return;
        }

        ::flock(fd, LOCK_UN);
        ::close(fd);
    }
} // namespace

} // namespace foundation::io
