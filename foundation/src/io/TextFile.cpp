#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "io/TextFile.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace foundation::io
{

namespace
{
    [[nodiscard]] std::filesystem::path UnfinishedPathOf(const std::filesystem::path& path)
    {
        // a fixed name, so a file left behind by a crash is overwritten on the next save
        std::filesystem::path unfinished = path;
        unfinished += ".part";

        return unfinished;
    }

#ifdef _WIN32
    [[nodiscard]] bool WriteAndFlush(const std::filesystem::path& unfinished, std::span<const std::byte> bytes)
    {
        const HANDLE file = CreateFileW(unfinished.c_str(),
                                        GENERIC_WRITE,
                                        0,
                                        nullptr,
                                        CREATE_ALWAYS,
                                        FILE_ATTRIBUTE_NORMAL,
                                        nullptr);

        if (file == INVALID_HANDLE_VALUE)
        {
            return false;
        }

        bool succeeded = true;
        size_t written = 0;

        while (succeeded && written < bytes.size())
        {
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - written, 1u << 30));
            DWORD done = 0;

            succeeded = WriteFile(file, bytes.data() + written, chunk, &done, nullptr) != FALSE && done > 0;
            written += done;
        }

        succeeded = succeeded && FlushFileBuffers(file) != FALSE;
        succeeded = (CloseHandle(file) != FALSE) && succeeded;

        return succeeded;
    }

    [[nodiscard]] bool MoveIntoPlace(const std::filesystem::path& unfinished, const std::filesystem::path& target)
    {
        return MoveFileExW(unfinished.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
               != FALSE;
    }
#else
    [[nodiscard]] bool WriteAndFlush(const std::filesystem::path& unfinished, std::span<const std::byte> bytes)
    {
        const int file = open(unfinished.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);

        if (file < 0)
        {
            return false;
        }

        bool succeeded = true;
        size_t written = 0;

        while (succeeded && written < bytes.size())
        {
            const ssize_t done = write(file, bytes.data() + written, bytes.size() - written);

            if (done <= 0)
            {
                succeeded = false;
            }
            else
            {
                written += static_cast<size_t>(done);
            }
        }

        succeeded = succeeded && fsync(file) == 0;
        succeeded = (close(file) == 0) && succeeded;

        return succeeded;
    }

    [[nodiscard]] bool MoveIntoPlace(const std::filesystem::path& unfinished, const std::filesystem::path& target)
    {
        std::error_code error;
        std::filesystem::rename(unfinished, target, error);

        return !error;
    }
#endif

    // Reads a regular file into a buffer that has a data() and a resize(), sized from file_size() first.
    template<typename Buffer>
    [[nodiscard]] bool ReadWholeFile(const std::filesystem::path& path, Buffer& buffer)
    {
        std::error_code error;

        // Guard against directories, which std::ifstream can open on some platforms.
        if (!std::filesystem::is_regular_file(path, error))
        {
            return false;
        }

        const std::uintmax_t fileSize = std::filesystem::file_size(path, error);

        if (error)
        {
            return false;
        }

        std::ifstream file{ path, std::ios::binary };

        if (!file.is_open())
        {
            return false;
        }

        buffer.resize(static_cast<size_t>(fileSize));

        if (fileSize > 0u)
        {
            file.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(fileSize));

            if (file.bad() || (!file && !file.eof()))
            {
                return false;
            }

            buffer.resize(static_cast<size_t>(file.gcount()));
        }

        return true;
    }
}

bool ReplaceBinaryFile(const std::filesystem::path& path, std::span<const std::byte> bytes)
{
    const std::filesystem::path unfinished = UnfinishedPathOf(path);

    if (WriteAndFlush(unfinished, bytes) && MoveIntoPlace(unfinished, path))
    {
        return true;
    }

    std::error_code ignored;
    std::filesystem::remove(unfinished, ignored);

    return false;
}

bool ReplaceTextFile(const std::filesystem::path& path, std::string_view text)
{
    return ReplaceBinaryFile(path, std::as_bytes(std::span{ text }));
}

std::optional<std::string> ReadTextFile(const std::filesystem::path& path)
{
    std::string text;

    if (!ReadWholeFile(path, text))
    {
        return std::nullopt;
    }

    return text;
}

std::optional<std::vector<std::byte>> ReadBinaryFile(const std::filesystem::path& path)
{
    std::vector<std::byte> bytes;

    if (!ReadWholeFile(path, bytes))
    {
        return std::nullopt;
    }

    return bytes;
}

}