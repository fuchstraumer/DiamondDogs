#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "io/MappedFile.hpp"
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <limits>
#include <span>
#include <string_view>
#include <utility>

namespace
{
    [[nodiscard]] HANDLE ToHandle(uintptr_t value) noexcept;
    [[nodiscard]] uintptr_t FromHandle(HANDLE handle) noexcept;
    [[nodiscard]] std::expected<HANDLE, foundation::io::MappedFileResult> OpenFileHandle(
        const std::filesystem::path& path,
        DWORD desired_access,
        DWORD share_mode,
        DWORD creation_disposition) noexcept;
    [[nodiscard]] std::expected<uint64_t, foundation::io::MappedFileResult> QueryFileSize(
        HANDLE file_handle) noexcept;
    [[nodiscard]] foundation::io::MappedFileResult ResizeFileHandle(
        HANDLE file_handle,
        uint64_t byte_size) noexcept;
    [[nodiscard]] std::expected<HANDLE, foundation::io::MappedFileResult> CreateMappingHandle(
        HANDLE file_handle,
        DWORD protect,
        uint64_t byte_size) noexcept;
    [[nodiscard]] std::expected<std::byte*, foundation::io::MappedFileResult> MapFileView(
        HANDLE mapping_handle,
        DWORD desired_access,
        uint64_t byte_size) noexcept;
}

namespace foundation::io
{
std::string_view ToString(MappedFileResult result) noexcept
{
    switch (result)
    {
    case MappedFileResult::Invalid:
        return "Invalid";
    case MappedFileResult::Success:
        return "Success";
    case MappedFileResult::InvalidArguments:
        return "InvalidArguments";
    case MappedFileResult::OpenFailed:
        return "OpenFailed";
    case MappedFileResult::ResizeFailed:
        return "ResizeFailed";
    case MappedFileResult::MappingFailed:
        return "MappingFailed";
    case MappedFileResult::ViewFailed:
        return "ViewFailed";
    case MappedFileResult::FlushFailed:
        return "FlushFailed";
    }

    return "Unknown";
}

MappedFile::MappedFile() noexcept = default;

MappedFile::~MappedFile() noexcept
{
    Close();
}

MappedFile::MappedFile(MappedFile&& other) noexcept :
    fileHandle{ std::exchange(other.fileHandle, 0u) },
    mappingHandle{ std::exchange(other.mappingHandle, 0u) },
    viewBase{ std::exchange(other.viewBase, nullptr) },
    byteSize{ std::exchange(other.byteSize, 0u) },
    access{ std::exchange(other.access, MappedFileAccess::Invalid) }
{
}

MappedFile& MappedFile::operator=(MappedFile&& other) noexcept
{
    if (this != &other)
    {
        Close();
        fileHandle = std::exchange(other.fileHandle, 0u);
        mappingHandle = std::exchange(other.mappingHandle, 0u);
        viewBase = std::exchange(other.viewBase, nullptr);
        byteSize = std::exchange(other.byteSize, 0u);
        access = std::exchange(other.access, MappedFileAccess::Invalid);
    }

    return *this;
}

std::expected<MappedFile, MappedFileResult> MappedFile::OpenReadOnly(const std::filesystem::path& path)
{
    if (path.empty())
    {
        return std::unexpected(MappedFileResult::InvalidArguments);
    }

    std::expected<HANDLE, MappedFileResult> fileRes = OpenFileHandle(
        path,
        GENERIC_READ,
        FILE_SHARE_READ,
        OPEN_EXISTING);

    if (!fileRes.has_value())
    {
        return std::unexpected(fileRes.error());
    }

    HANDLE openedFile = *fileRes;
    std::expected<uint64_t, MappedFileResult> sizeRes = QueryFileSize(openedFile);

    if (!sizeRes.has_value() || *sizeRes == 0u)
    {
        CloseHandle(openedFile);
        return std::unexpected(sizeRes.has_value() ? MappedFileResult::MappingFailed : sizeRes.error());
    }

    const uint64_t mappedSize = *sizeRes;
    std::expected<HANDLE, MappedFileResult> mappingRes = CreateMappingHandle(
        openedFile,
        PAGE_READONLY,
        mappedSize);

    if (!mappingRes.has_value())
    {
        CloseHandle(openedFile);
        return std::unexpected(mappingRes.error());
    }

    HANDLE openedMapping = *mappingRes;
    std::expected<std::byte*, MappedFileResult> viewRes = MapFileView(
        openedMapping,
        FILE_MAP_READ,
        mappedSize);

    if (!viewRes.has_value())
    {
        CloseHandle(openedMapping);
        CloseHandle(openedFile);
        return std::unexpected(viewRes.error());
    }

    MappedFile result{};
    result.fileHandle = FromHandle(openedFile);
    result.mappingHandle = FromHandle(openedMapping);
    result.viewBase = *viewRes;
    result.byteSize = mappedSize;
    result.access = MappedFileAccess::ReadOnly;
    return result;
}

std::expected<MappedFile, MappedFileResult> MappedFile::OpenReadWrite(const std::filesystem::path& path)
{
    if (path.empty())
    {
        return std::unexpected(MappedFileResult::InvalidArguments);
    }

    std::expected<HANDLE, MappedFileResult> fileRes = OpenFileHandle(
        path,
        GENERIC_READ | GENERIC_WRITE,
        0u,
        OPEN_EXISTING);

    if (!fileRes.has_value())
    {
        return std::unexpected(fileRes.error());
    }

    HANDLE openedFile = *fileRes;
    std::expected<uint64_t, MappedFileResult> sizeRes = QueryFileSize(openedFile);

    if (!sizeRes.has_value() || *sizeRes == 0u)
    {
        CloseHandle(openedFile);
        return std::unexpected(sizeRes.has_value() ? MappedFileResult::MappingFailed : sizeRes.error());
    }

    const uint64_t mappedSize = *sizeRes;
    std::expected<HANDLE, MappedFileResult> mappingRes = CreateMappingHandle(
        openedFile,
        PAGE_READWRITE,
        mappedSize);

    if (!mappingRes.has_value())
    {
        CloseHandle(openedFile);
        return std::unexpected(mappingRes.error());
    }

    HANDLE openedMapping = *mappingRes;
    std::expected<std::byte*, MappedFileResult> viewRes = MapFileView(
        openedMapping,
        FILE_MAP_WRITE,
        mappedSize);

    if (!viewRes.has_value())
    {
        CloseHandle(openedMapping);
        CloseHandle(openedFile);
        return std::unexpected(viewRes.error());
    }

    MappedFile result{};
    result.fileHandle = FromHandle(openedFile);
    result.mappingHandle = FromHandle(openedMapping);
    result.viewBase = *viewRes;
    result.byteSize = mappedSize;
    result.access = MappedFileAccess::ReadWrite;
    return result;
}

std::expected<MappedFile, MappedFileResult> MappedFile::CreateReadWrite(const std::filesystem::path& path,
                                                                        uint64_t byte_size)
{
    if (path.empty() || byte_size == 0u)
    {
        return std::unexpected(MappedFileResult::InvalidArguments);
    }

    const uint64_t maxSigned = static_cast<uint64_t>(std::numeric_limits<LONGLONG>::max());

    if (byte_size > maxSigned)
    {
        return std::unexpected(MappedFileResult::InvalidArguments);
    }

    std::expected<HANDLE, MappedFileResult> fileRes = OpenFileHandle(
        path,
        GENERIC_READ | GENERIC_WRITE,
        0u,
        CREATE_ALWAYS);

    if (!fileRes.has_value())
    {
        return std::unexpected(fileRes.error());
    }

    HANDLE openedFile = *fileRes;
    const MappedFileResult resizeRes = ResizeFileHandle(openedFile, byte_size);

    if (resizeRes != MappedFileResult::Success)
    {
        CloseHandle(openedFile);
        return std::unexpected(resizeRes);
    }

    std::expected<HANDLE, MappedFileResult> mappingRes = CreateMappingHandle(
        openedFile,
        PAGE_READWRITE,
        byte_size);

    if (!mappingRes.has_value())
    {
        CloseHandle(openedFile);
        return std::unexpected(mappingRes.error());
    }

    HANDLE openedMapping = *mappingRes;
    std::expected<std::byte*, MappedFileResult> viewRes = MapFileView(
        openedMapping,
        FILE_MAP_WRITE,
        byte_size);

    if (!viewRes.has_value())
    {
        CloseHandle(openedMapping);
        CloseHandle(openedFile);
        return std::unexpected(viewRes.error());
    }

    MappedFile result{};
    result.fileHandle = FromHandle(openedFile);
    result.mappingHandle = FromHandle(openedMapping);
    result.viewBase = *viewRes;
    result.byteSize = byte_size;
    result.access = MappedFileAccess::ReadWrite;
    return result;
}

bool MappedFile::IsOpen() const noexcept
{
    return viewBase != nullptr;
}

MappedFileAccess MappedFile::Access() const noexcept
{
    return access;
}

uint64_t MappedFile::ByteSize() const noexcept
{
    return byteSize;
}

std::span<const std::byte> MappedFile::ReadBytes() const noexcept
{
    if (viewBase == nullptr)
    {
        return std::span<const std::byte>{};
    }

    return std::span<const std::byte>{ viewBase, static_cast<size_t>(byteSize) };
}

std::span<std::byte> MappedFile::WriteBytes() noexcept
{
    if (viewBase == nullptr || access != MappedFileAccess::ReadWrite)
    {
        return std::span<std::byte>{};
    }

    return std::span<std::byte>{ viewBase, static_cast<size_t>(byteSize) };
}

MappedFileResult MappedFile::Flush() noexcept
{
    if (!IsOpen())
    {
        return MappedFileResult::InvalidArguments;
    }

    if (access != MappedFileAccess::ReadWrite)
    {
        return MappedFileResult::Success;
    }

    const BOOL viewFlushed = FlushViewOfFile(viewBase, 0u);

    if (viewFlushed == FALSE)
    {
        return MappedFileResult::FlushFailed;
    }

    return MappedFileResult::Success;
}

MappedFileResult MappedFile::FlushDurable() noexcept
{
    const MappedFileResult viewRes = Flush();

    if (viewRes != MappedFileResult::Success)
    {
        return viewRes;
    }

    if (access != MappedFileAccess::ReadWrite)
    {
        return MappedFileResult::Success;
    }

    const BOOL fileFlushed = FlushFileBuffers(ToHandle(fileHandle));

    if (fileFlushed == FALSE)
    {
        return MappedFileResult::FlushFailed;
    }

    return MappedFileResult::Success;
}

void MappedFile::Prefetch() const noexcept
{
    if (!IsOpen() || byteSize == 0u)
    {
        return;
    }

    WIN32_MEMORY_RANGE_ENTRY range{};
    range.VirtualAddress = viewBase;
    range.NumberOfBytes = static_cast<SIZE_T>(byteSize);
    [[maybe_unused]] const BOOL prefetched = PrefetchVirtualMemory(GetCurrentProcess(), 1u, &range, 0u);
}

void MappedFile::Close() noexcept
{
    if (viewBase != nullptr)
    {
        UnmapViewOfFile(viewBase);
        viewBase = nullptr;
    }

    if (mappingHandle != 0u)
    {
        CloseHandle(ToHandle(mappingHandle));
        mappingHandle = 0u;
    }

    if (fileHandle != 0u)
    {
        CloseHandle(ToHandle(fileHandle));
        fileHandle = 0u;
    }

    byteSize = 0u;
    access = MappedFileAccess::Invalid;
}
}

namespace
{
    HANDLE ToHandle(uintptr_t value) noexcept
    {
        return reinterpret_cast<HANDLE>(value);
    }

    uintptr_t FromHandle(HANDLE handle) noexcept
    {
        if (handle == nullptr || handle == INVALID_HANDLE_VALUE)
        {
            return 0u;
        }

        return reinterpret_cast<uintptr_t>(handle);
    }

    std::expected<HANDLE, foundation::io::MappedFileResult> OpenFileHandle(
        const std::filesystem::path& path,
        DWORD desired_access,
        DWORD share_mode,
        DWORD creation_disposition) noexcept
    {
        const HANDLE handle = CreateFileW(
            path.c_str(),
            desired_access,
            share_mode,
            nullptr,
            creation_disposition,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
            nullptr);

        if (handle == INVALID_HANDLE_VALUE)
        {
            return std::unexpected(foundation::io::MappedFileResult::OpenFailed);
        }

        return handle;
    }

    std::expected<uint64_t, foundation::io::MappedFileResult> QueryFileSize(HANDLE file_handle) noexcept
    {
        LARGE_INTEGER size{};

        if (GetFileSizeEx(file_handle, &size) == FALSE || size.QuadPart < 0)
        {
            return std::unexpected(foundation::io::MappedFileResult::OpenFailed);
        }

        return static_cast<uint64_t>(size.QuadPart);
    }

    foundation::io::MappedFileResult ResizeFileHandle(HANDLE file_handle, uint64_t byte_size) noexcept
    {
        LARGE_INTEGER target{};
        target.QuadPart = static_cast<LONGLONG>(byte_size);

        if (SetFilePointerEx(file_handle, target, nullptr, FILE_BEGIN) == FALSE)
        {
            return foundation::io::MappedFileResult::ResizeFailed;
        }

        if (SetEndOfFile(file_handle) == FALSE)
        {
            return foundation::io::MappedFileResult::ResizeFailed;
        }

        return foundation::io::MappedFileResult::Success;
    }

    std::expected<HANDLE, foundation::io::MappedFileResult> CreateMappingHandle(
        HANDLE file_handle,
        DWORD protect,
        uint64_t byte_size) noexcept
    {
        const DWORD sizeHigh = static_cast<DWORD>(byte_size >> 32u);
        const DWORD sizeLow = static_cast<DWORD>(byte_size & 0xFFFFFFFFull);
        const HANDLE mapping = CreateFileMappingW(
            file_handle,
            nullptr,
            protect,
            sizeHigh,
            sizeLow,
            nullptr);

        if (mapping == nullptr)
        {
            return std::unexpected(foundation::io::MappedFileResult::MappingFailed);
        }

        return mapping;
    }

    std::expected<std::byte*, foundation::io::MappedFileResult> MapFileView(
        HANDLE mapping_handle,
        DWORD desired_access,
        uint64_t byte_size) noexcept
    {
        void* view = MapViewOfFile(
            mapping_handle,
            desired_access,
            0u,
            0u,
            static_cast<SIZE_T>(byte_size));

        if (view == nullptr)
        {
            return std::unexpected(foundation::io::MappedFileResult::ViewFailed);
        }

        return static_cast<std::byte*>(view);
    }
}
