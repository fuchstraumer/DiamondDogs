#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include "io/MappedFile.hpp"
#include <algorithm>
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
    constexpr intptr_t k_InvalidFileHandle = -1;

    struct Win32AccessConfig
    {
        DWORD FileAccess{ 0u };
        DWORD ShareMode{ 0u };
        DWORD MappingProtect{ 0u };
        DWORD ViewAccess{ 0u };
    };

    struct MappedRange
    {
        HANDLE Mapping;
        std::byte* Base;
        std::byte* Data;
    };

    [[nodiscard]] DWORD ResolveShareMode(
        foundation::io::MappedFile::AccessQualifier qualifier,
        foundation::io::MappedFile::ShareIntent intent) noexcept;
    [[nodiscard]] Win32AccessConfig ResolveAccessConfig(
        foundation::io::MappedFile::AccessQualifier qualifier,
        foundation::io::MappedFile::ShareIntent intent) noexcept;
    [[nodiscard]] HANDLE ToFileHandle(intptr_t value) noexcept;
    [[nodiscard]] intptr_t FromFileHandle(HANDLE handle) noexcept;
    [[nodiscard]] HANDLE ToMappingHandle(uintptr_t value) noexcept;
    [[nodiscard]] uintptr_t FromMappingHandle(HANDLE handle) noexcept;
    [[nodiscard]] std::expected<HANDLE, foundation::io::MappedFileResult> OpenFileHandle(
        const std::filesystem::path& path,
        DWORD desired_access,
        DWORD share_mode,
        DWORD creation_disposition,
        DWORD flags_and_attributes) noexcept;
    [[nodiscard]] std::expected<uint64_t, foundation::io::MappedFileResult> QueryFileSize(
        HANDLE file_handle) noexcept;
    [[nodiscard]] foundation::io::MappedFileResult ResizeFileHandle(
        HANDLE file_handle,
        uint64_t byte_size) noexcept;
    // CreateFileW ignores FILE_ATTRIBUTE_COMPRESSED, so the new file gets its compression state from a control code.
    void AskForCompression(HANDLE file_handle) noexcept;
    [[nodiscard]] foundation::io::MappedFile::StorageIntent QueryStorage(HANDLE file_handle) noexcept;
    [[nodiscard]] std::expected<HANDLE, foundation::io::MappedFileResult> CreateMappingHandle(
        HANDLE file_handle,
        DWORD protect,
        uint64_t byte_size) noexcept;
    [[nodiscard]] uint64_t AllocationGranularity() noexcept;
    // MapViewOfFile takes only offsets on the allocation granularity, so a view can start before its first byte.
    [[nodiscard]] std::expected<MappedRange, foundation::io::MappedFileResult> MapRange(
        HANDLE file_handle,
        const Win32AccessConfig& config,
        uint64_t file_size,
        uint64_t offset,
        uint64_t size) noexcept;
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
    case MappedFileResult::PrivateWrites:
        return "PrivateWrites";
    }

    return "Unknown";
}

MappedFile::MappedFile() noexcept = default;

MappedFile::~MappedFile() noexcept
{
    Close();
}

MappedFile::MappedFile(MappedFile&& other) noexcept :
    fileHandle{ std::exchange(other.fileHandle, k_InvalidFileHandle) },
    mappingHandle{ std::exchange(other.mappingHandle, 0u) },
    mappedBase{ std::exchange(other.mappedBase, nullptr) },
    viewBase{ std::exchange(other.viewBase, nullptr) },
    byteOffset{ std::exchange(other.byteOffset, 0u) },
    byteSize{ std::exchange(other.byteSize, 0u) },
    qualifier{ std::exchange(other.qualifier, AccessQualifier::Invalid) },
    ordering{ std::exchange(other.ordering, AccessOrdering::Invalid) },
    shareIntent{ std::exchange(other.shareIntent, ShareIntent::Invalid) },
    storageIntent{ std::exchange(other.storageIntent, StorageIntent::Invalid) }
{
}

MappedFile& MappedFile::operator=(MappedFile&& other) noexcept
{
    if (this != &other)
    {
        Close();
        fileHandle = std::exchange(other.fileHandle, k_InvalidFileHandle);
        mappingHandle = std::exchange(other.mappingHandle, 0u);
        mappedBase = std::exchange(other.mappedBase, nullptr);
        viewBase = std::exchange(other.viewBase, nullptr);
        byteOffset = std::exchange(other.byteOffset, 0u);
        byteSize = std::exchange(other.byteSize, 0u);
        qualifier = std::exchange(other.qualifier, AccessQualifier::Invalid);
        ordering = std::exchange(other.ordering, AccessOrdering::Invalid);
        shareIntent = std::exchange(other.shareIntent, ShareIntent::Invalid);
        storageIntent = std::exchange(other.storageIntent, StorageIntent::Invalid);
    }

    return *this;
}

std::expected<MappedFile, MappedFileResult> MappedFile::Open(
    const std::filesystem::path& path,
    OpenOptions options)
{
    if (path.empty() ||
        options.Qualifier == AccessQualifier::Invalid ||
        options.Ordering == AccessOrdering::Invalid ||
        options.Sharing == ShareIntent::Invalid)
    {
        return std::unexpected(MappedFileResult::InvalidArguments);
    }

    const Win32AccessConfig config = ResolveAccessConfig(options.Qualifier, options.Sharing);

    std::expected<HANDLE, MappedFileResult> fileRes = OpenFileHandle(
        path,
        config.FileAccess,
        config.ShareMode,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL);

    if (!fileRes.has_value())
    {
        return std::unexpected(fileRes.error());
    }

    HANDLE openedFile = *fileRes;
    std::expected<uint64_t, MappedFileResult> sizeRes = QueryFileSize(openedFile);

    if (!sizeRes.has_value() ||
        *sizeRes == 0u ||
        *sizeRes > std::numeric_limits<size_t>::max())
    {
        CloseHandle(openedFile);
        return std::unexpected(sizeRes.has_value() ? MappedFileResult::MappingFailed : sizeRes.error());
    }

    const uint64_t fileSize = *sizeRes;

    if (options.Offset >= fileSize || options.Size > fileSize - options.Offset)
    {
        CloseHandle(openedFile);
        return std::unexpected(MappedFileResult::InvalidArguments);
    }

    const uint64_t rangeSize = (options.Size == 0u) ? fileSize - options.Offset : options.Size;
    const std::expected<MappedRange, MappedFileResult> range =
        MapRange(openedFile, config, fileSize, options.Offset, rangeSize);

    if (!range.has_value())
    {
        CloseHandle(openedFile);
        return std::unexpected(range.error());
    }

    MappedFile result{};
    result.fileHandle = FromFileHandle(openedFile);
    result.mappingHandle = FromMappingHandle(range->Mapping);
    result.mappedBase = range->Base;
    result.viewBase = range->Data;
    result.byteOffset = options.Offset;
    result.byteSize = rangeSize;
    result.qualifier = options.Qualifier;
    result.ordering = options.Ordering;
    result.shareIntent = options.Sharing;
    result.storageIntent = QueryStorage(openedFile);
    return result;
}

std::expected<MappedFile, MappedFileResult> MappedFile::Create(
    const std::filesystem::path& path,
    uint64_t byte_size,
    AccessOrdering ordering,
    ShareIntent share_intent,
    StorageIntent storage)
{
    if (path.empty() ||
        byte_size == 0u ||
        ordering == AccessOrdering::Invalid ||
        share_intent == ShareIntent::Invalid ||
        storage == StorageIntent::Invalid)
    {
        return std::unexpected(MappedFileResult::InvalidArguments);
    }

    const uint64_t maxSigned = static_cast<uint64_t>(std::numeric_limits<LONGLONG>::max());

    if (byte_size > maxSigned || byte_size > std::numeric_limits<size_t>::max())
    {
        return std::unexpected(MappedFileResult::InvalidArguments);
    }

    const Win32AccessConfig config = ResolveAccessConfig(AccessQualifier::ReadWrite, share_intent);

    std::expected<HANDLE, MappedFileResult> fileRes = OpenFileHandle(
        path,
        config.FileAccess,
        config.ShareMode,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NOT_CONTENT_INDEXED);

    if (!fileRes.has_value())
    {
        return std::unexpected(fileRes.error());
    }

    HANDLE openedFile = *fileRes;

    if (storage == StorageIntent::Compressed)
    {
        AskForCompression(openedFile);
    }

    const MappedFileResult resizeRes = ResizeFileHandle(openedFile, byte_size);

    if (resizeRes != MappedFileResult::Success)
    {
        CloseHandle(openedFile);
        return std::unexpected(resizeRes);
    }

    const std::expected<MappedRange, MappedFileResult> range =
        MapRange(openedFile, config, byte_size, 0u, byte_size);

    if (!range.has_value())
    {
        CloseHandle(openedFile);
        return std::unexpected(range.error());
    }

    MappedFile result{};
    result.fileHandle = FromFileHandle(openedFile);
    result.mappingHandle = FromMappingHandle(range->Mapping);
    result.mappedBase = range->Base;
    result.viewBase = range->Data;
    result.byteOffset = 0u;
    result.byteSize = byte_size;
    result.qualifier = AccessQualifier::ReadWrite;
    result.ordering = ordering;
    result.shareIntent = share_intent;
    result.storageIntent = QueryStorage(openedFile);
    return result;
}

bool MappedFile::IsOpen() const noexcept
{
    return viewBase != nullptr;
}

MappedFile::AccessQualifier MappedFile::Qualifier() const noexcept
{
    return qualifier;
}

MappedFile::AccessOrdering MappedFile::Ordering() const noexcept
{
    return ordering;
}

MappedFile::ShareIntent MappedFile::Sharing() const noexcept
{
    return shareIntent;
}

MappedFile::StorageIntent MappedFile::Storage() const noexcept
{
    return storageIntent;
}

uint64_t MappedFile::ByteOffset() const noexcept
{
    return byteOffset;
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
    if (viewBase == nullptr)
    {
        return std::span<std::byte>{};
    }

    if (qualifier != AccessQualifier::ReadWrite && qualifier != AccessQualifier::CopyOnWrite)
    {
        return std::span<std::byte>{};
    }

    return std::span<std::byte>{ viewBase, static_cast<size_t>(byteSize) };
}

MappedFileResult MappedFile::Flush() noexcept
{
    return Flush(0u, static_cast<size_t>(byteSize));
}

MappedFileResult MappedFile::Flush(size_t offset, size_t size) noexcept
{
    if (!IsOpen() || offset > byteSize || size > (byteSize - offset))
    {
        return MappedFileResult::InvalidArguments;
    }

    if (qualifier == AccessQualifier::CopyOnWrite)
    {
        return MappedFileResult::PrivateWrites;
    }

    // FlushViewOfFile takes a size of 0 as "to the end of the view"
    if (size == 0u || qualifier != AccessQualifier::ReadWrite)
    {
        return MappedFileResult::Success;
    }

    const BOOL viewFlushed = FlushViewOfFile(viewBase + offset, static_cast<SIZE_T>(size));
    return (viewFlushed == FALSE) ? MappedFileResult::FlushFailed : MappedFileResult::Success;
}

MappedFileResult MappedFile::FlushDurable() noexcept
{
    return FlushDurable(0u, static_cast<size_t>(byteSize));
}

MappedFileResult MappedFile::FlushDurable(size_t offset, size_t size) noexcept
{
    const MappedFileResult viewRes = Flush(offset, size);

    if (viewRes != MappedFileResult::Success)
    {
        return viewRes;
    }

    if (size == 0u || qualifier != AccessQualifier::ReadWrite)
    {
        return MappedFileResult::Success;
    }

    const BOOL fileFlushed = FlushFileBuffers(ToFileHandle(fileHandle));
    return (fileFlushed == FALSE) ? MappedFileResult::FlushFailed : MappedFileResult::Success;
}

void MappedFile::Prefetch() const noexcept
{
    Prefetch(0u, static_cast<size_t>(byteSize));
}

void MappedFile::Prefetch(size_t offset, size_t size) const noexcept
{
    if (!IsOpen() || byteSize == 0u || offset >= byteSize || size == 0u)
    {
        return;
    }

    const size_t clampedSize = std::min(size, static_cast<size_t>(byteSize - offset));

    WIN32_MEMORY_RANGE_ENTRY range{};
    range.VirtualAddress = viewBase + offset;
    range.NumberOfBytes = static_cast<SIZE_T>(clampedSize);
    [[maybe_unused]] const BOOL prefetched = PrefetchVirtualMemory(GetCurrentProcess(), 1u, &range, 0u);
}

void MappedFile::Close() noexcept
{
    if (mappedBase != nullptr)
    {
        UnmapViewOfFile(mappedBase);
        mappedBase = nullptr;
        viewBase = nullptr;
    }

    if (mappingHandle != 0u)
    {
        CloseHandle(ToMappingHandle(mappingHandle));
        mappingHandle = 0u;
    }

    if (fileHandle != k_InvalidFileHandle)
    {
        CloseHandle(ToFileHandle(fileHandle));
        fileHandle = k_InvalidFileHandle;
    }

    byteOffset = 0u;
    byteSize = 0u;
    qualifier = AccessQualifier::Invalid;
    ordering = AccessOrdering::Invalid;
    shareIntent = ShareIntent::Invalid;
}
}

namespace
{
    DWORD ResolveShareMode(
        foundation::io::MappedFile::AccessQualifier qualifier,
        foundation::io::MappedFile::ShareIntent intent) noexcept
    {
        using foundation::io::MappedFile;

        switch (intent)
        {
        case MappedFile::ShareIntent::Exclusive:
            if (qualifier == MappedFile::AccessQualifier::ReadWrite)
            {
                return 0u;
            }
            return FILE_SHARE_READ;
        case MappedFile::ShareIntent::SingleWriter:
            if (qualifier == MappedFile::AccessQualifier::ReadWrite)
            {
                return FILE_SHARE_READ;
            }
            return FILE_SHARE_READ | FILE_SHARE_WRITE;
        case MappedFile::ShareIntent::Unrestricted:
            return FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
        case MappedFile::ShareIntent::Invalid:
            break;
        }

        return 0u;
    }

    Win32AccessConfig ResolveAccessConfig(
        foundation::io::MappedFile::AccessQualifier qualifier,
        foundation::io::MappedFile::ShareIntent intent) noexcept
    {
        using foundation::io::MappedFile;

        const DWORD sharingFlags = ResolveShareMode(qualifier, intent);

        switch (qualifier)
        {
        case MappedFile::AccessQualifier::ReadOnly:
            return Win32AccessConfig
            {
                .FileAccess = GENERIC_READ,
                .ShareMode = sharingFlags,
                .MappingProtect = PAGE_READONLY,
                .ViewAccess = FILE_MAP_READ,
            };
        case MappedFile::AccessQualifier::ReadWrite:
            return Win32AccessConfig
            {
                .FileAccess = GENERIC_READ | GENERIC_WRITE,
                .ShareMode = sharingFlags,
                .MappingProtect = PAGE_READWRITE,
                .ViewAccess = FILE_MAP_WRITE,
            };
        case MappedFile::AccessQualifier::CopyOnWrite:
            return Win32AccessConfig
            {
                .FileAccess = GENERIC_READ,
                .ShareMode = sharingFlags,
                .MappingProtect = PAGE_WRITECOPY,
                .ViewAccess = FILE_MAP_COPY,
            };
        case MappedFile::AccessQualifier::Invalid:
            break;
        }

        return Win32AccessConfig{};
    }

    HANDLE ToFileHandle(intptr_t value) noexcept
    {
        return reinterpret_cast<HANDLE>(value);
    }

    intptr_t FromFileHandle(HANDLE handle) noexcept
    {
        if (handle == nullptr || handle == INVALID_HANDLE_VALUE)
        {
            return k_InvalidFileHandle;
        }

        return reinterpret_cast<intptr_t>(handle);
    }

    HANDLE ToMappingHandle(uintptr_t value) noexcept
    {
        return reinterpret_cast<HANDLE>(value);
    }

    uintptr_t FromMappingHandle(HANDLE handle) noexcept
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
        DWORD creation_disposition,
        DWORD flags_and_attributes) noexcept
    {
        const HANDLE handle = CreateFileW(
            path.c_str(),
            desired_access,
            share_mode,
            nullptr,
            creation_disposition,
            flags_and_attributes,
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

    void AskForCompression(HANDLE file_handle) noexcept
    {
        USHORT format = COMPRESSION_FORMAT_DEFAULT;
        DWORD returnedBytes = 0u;
        // A volume without compression refuses, and the file stays plain: MappedFile::Storage tells.
        [[maybe_unused]] const BOOL compressed = DeviceIoControl(
            file_handle,
            FSCTL_SET_COMPRESSION,
            &format,
            sizeof(format),
            nullptr,
            0u,
            &returnedBytes,
            nullptr);
    }

    foundation::io::MappedFile::StorageIntent QueryStorage(HANDLE file_handle) noexcept
    {
        using StorageIntent = foundation::io::MappedFile::StorageIntent;

        BY_HANDLE_FILE_INFORMATION info{};
        const bool known = GetFileInformationByHandle(file_handle, &info) != FALSE;
        const bool compressed = known && (info.dwFileAttributes & FILE_ATTRIBUTE_COMPRESSED) != 0u;
        return compressed ? StorageIntent::Compressed : StorageIntent::Plain;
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

    uint64_t AllocationGranularity() noexcept
    {
        SYSTEM_INFO info{};
        GetSystemInfo(&info);
        return static_cast<uint64_t>(info.dwAllocationGranularity);
    }

    std::expected<MappedRange, foundation::io::MappedFileResult> MapRange(
        HANDLE file_handle,
        const Win32AccessConfig& config,
        uint64_t file_size,
        uint64_t offset,
        uint64_t size) noexcept
    {
        const std::expected<HANDLE, foundation::io::MappedFileResult> mapping =
            CreateMappingHandle(file_handle, config.MappingProtect, file_size);

        if (!mapping.has_value())
        {
            return std::unexpected(mapping.error());
        }

        const uint64_t lead = offset % AllocationGranularity();
        const uint64_t viewOffset = offset - lead;
        void* view = MapViewOfFile(
            *mapping,
            config.ViewAccess,
            static_cast<DWORD>(viewOffset >> 32u),
            static_cast<DWORD>(viewOffset & 0xFFFFFFFFull),
            static_cast<SIZE_T>(lead + size));

        if (view == nullptr)
        {
            CloseHandle(*mapping);
            return std::unexpected(foundation::io::MappedFileResult::ViewFailed);
        }

        std::byte* base = static_cast<std::byte*>(view);
        return MappedRange{ .Mapping = *mapping, .Base = base, .Data = base + lead };
    }
}
