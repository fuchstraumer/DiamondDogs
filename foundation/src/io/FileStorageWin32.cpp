#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include "io/FileStorage.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>

namespace foundation::io
{

bool CompressFile(const std::filesystem::path& path) noexcept
{
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0u, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);

    if (file == INVALID_HANDLE_VALUE)
    {
        return false;
    }

    USHORT format = COMPRESSION_FORMAT_DEFAULT;
    DWORD returnedBytes = 0u;
    const bool compressed = DeviceIoControl(file, FSCTL_SET_COMPRESSION, &format, sizeof(format), nullptr, 0u,
                                            &returnedBytes, nullptr) != FALSE;
    const bool flushed = FlushFileBuffers(file) != FALSE;
    CloseHandle(file);

    return compressed && flushed;
}

std::optional<uint64_t> SizeOnDisk(const std::filesystem::path& path) noexcept
{
    ULARGE_INTEGER size{};
    SetLastError(NO_ERROR);
    size.LowPart = GetCompressedFileSizeW(path.c_str(), &size.HighPart);

    // INVALID_FILE_SIZE is also the low part of a real size
    if (size.LowPart == INVALID_FILE_SIZE && GetLastError() != NO_ERROR)
    {
        return std::nullopt;
    }

    return size.QuadPart;
}

}
