#include "io/AppendFile.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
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
    [[nodiscard]] bool WriteAllBytes(HANDLE handle, std::span<const std::byte> bytes) noexcept;
} // namespace

struct AppendFile::State
{
    HANDLE Handle{ INVALID_HANDLE_VALUE };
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

    HANDLE handle = CreateFileW(file_path.c_str(),
                                GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr,
                                OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL,
                                nullptr);

    if (handle == INVALID_HANDLE_VALUE)
    {
        return AppendFileResult::IoError;
    }

    state = std::make_unique<State>(State{
        .Handle = handle,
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

    if (state->Handle != INVALID_HANDLE_VALUE)
    {
        CloseHandle(state->Handle);
    }

    state.reset();
}

bool AppendFile::IsOpen() const noexcept
{
    return state != nullptr && state->Handle != INVALID_HANDLE_VALUE;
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

    LARGE_INTEGER zero{};

    if (SetFilePointerEx(state->Handle, zero, nullptr, FILE_END) == 0)
    {
        return AppendFileResult::IoError;
    }

    if (!WriteAllBytes(state->Handle, bytes))
    {
        return AppendFileResult::IoError;
    }

    if (FlushFileBuffers(state->Handle) == 0)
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

    LARGE_INTEGER zero{};

    if (SetFilePointerEx(state->Handle, zero, nullptr, FILE_BEGIN) == 0)
    {
        return AppendFileResult::IoError;
    }

    if (SetEndOfFile(state->Handle) == 0)
    {
        return AppendFileResult::IoError;
    }

    if (FlushFileBuffers(state->Handle) == 0)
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

    bool WriteAllBytes(HANDLE handle, std::span<const std::byte> bytes) noexcept
    {
        size_t offset = 0;
        const size_t maxChunk = static_cast<size_t>(std::numeric_limits<DWORD>::max());

        while (offset < bytes.size())
        {
            const DWORD chunk = static_cast<DWORD>(std::min(bytes.size() - offset, maxChunk));
            DWORD bytesWritten = 0;
            const BOOL ok = WriteFile(handle, bytes.data() + offset, chunk, &bytesWritten, nullptr);

            if (ok == 0 || bytesWritten == 0)
            {
                return false;
            }

            offset += static_cast<size_t>(bytesWritten);
        }

        return true;
    }
} // namespace

} // namespace foundation::io
