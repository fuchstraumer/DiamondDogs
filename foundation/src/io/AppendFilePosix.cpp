#include "io/AppendFile.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>
#include <sys/types.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace foundation::io
{
namespace
{
    [[nodiscard]] const std::filesystem::path& EmptyPath() noexcept;
    [[nodiscard]] bool WriteAllBytes(int32_t fd, std::span<const std::byte> bytes) noexcept;
} // namespace

struct AppendFile::State
{
    int32_t Fd{ -1 };
    std::filesystem::path Path;
};

std::string_view ToString(AppendFileResult result) noexcept
{
    switch (result)
    {
    case AppendFileResult::Invalid:
        return "Invalid";
    case AppendFileResult::Success:
        return "Success";
    case AppendFileResult::NotOpen:
        return "NotOpen";
    case AppendFileResult::IoError:
        return "IoError";
    }

    return "Invalid";
}

AppendFile::AppendFile() noexcept = default;

AppendFile::~AppendFile() noexcept
{
    Close();
}

AppendFile::AppendFile(AppendFile&& other) noexcept :
    state{ std::move(other.state) }
{
}

AppendFile& AppendFile::operator=(AppendFile&& other) noexcept
{
    if (this != &other)
    {
        Close();
        state = std::move(other.state);
    }

    return *this;
}

AppendFileResult AppendFile::Open(const std::filesystem::path& file_path)
{
    Close();

    const std::filesystem::path parent = file_path.parent_path();

    if (!parent.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);

        if (ec)
        {
            return AppendFileResult::IoError;
        }
    }

    const int32_t fd = ::open(file_path.c_str(), O_CREAT | O_RDWR | O_APPEND, 0644);

    if (fd < 0)
    {
        return AppendFileResult::IoError;
    }

    state = std::make_unique<State>(State{
        .Fd = fd,
        .Path = file_path,
    });

    return AppendFileResult::Success;
}

void AppendFile::Close() noexcept
{
    if (state == nullptr)
    {
        return;
    }

    if (state->Fd >= 0)
    {
        ::close(state->Fd);
    }

    state.reset();
}

bool AppendFile::IsOpen() const noexcept
{
    return state != nullptr && state->Fd >= 0;
}

const std::filesystem::path& AppendFile::Path() const noexcept
{
    if (state == nullptr)
    {
        return EmptyPath();
    }

    return state->Path;
}

AppendFileResult AppendFile::AppendAndFlush(std::span<const std::byte> bytes)
{
    if (!IsOpen())
    {
        return AppendFileResult::NotOpen;
    }

    if (!WriteAllBytes(state->Fd, bytes))
    {
        return AppendFileResult::IoError;
    }

    if (::fsync(state->Fd) != 0)
    {
        return AppendFileResult::IoError;
    }

    return AppendFileResult::Success;
}

AppendFileResult AppendFile::AppendAndFlush(std::string_view text)
{
    return AppendAndFlush(std::as_bytes(std::span{ text }));
}

AppendFileResult AppendFile::TruncateAndFlush()
{
    if (!IsOpen())
    {
        return AppendFileResult::NotOpen;
    }

    if (::ftruncate(state->Fd, 0) != 0)
    {
        return AppendFileResult::IoError;
    }

    if (::fsync(state->Fd) != 0)
    {
        return AppendFileResult::IoError;
    }

    return AppendFileResult::Success;
}

namespace
{
    const std::filesystem::path& EmptyPath() noexcept
    {
        static const std::filesystem::path k_Empty{};
        return k_Empty;
    }

    bool WriteAllBytes(int32_t fd, std::span<const std::byte> bytes) noexcept
    {
        size_t offset = 0;

        while (offset < bytes.size())
        {
            const ssize_t written = ::write(fd, bytes.data() + offset, bytes.size() - offset);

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
} // namespace

} // namespace foundation::io
