#include "io/MappedFile.hpp"
#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <fcntl.h>
#include <filesystem>
#include <limits>
#include <span>
#include <string_view>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace
{
    constexpr intptr_t k_InvalidFileHandle = -1;
    // Advisory lock offsets beyond normal file sizes so F_OFD_SETLK never interferes with file data.
    // Byte 0 coordinates writers vs Exclusive readers; byte 1 coordinates Exclusive writers vs SingleWriter readers.
    constexpr off_t k_LockWriterOffset = std::numeric_limits<off_t>::max() - 3;
    constexpr off_t k_LockPresenceOffset = std::numeric_limits<off_t>::max() - 2;

    struct PosixAccessConfig
    {
        int OpenFlags{ 0 };
        int ProtFlags{ 0 };
        int MapFlags{ 0 };
    };

    struct MappedRange
    {
        std::byte* Base{ nullptr };
        std::byte* Data{ nullptr };
        size_t MappedLength{ 0u };
    };

    [[nodiscard]] PosixAccessConfig ResolveAccessConfig(
        foundation::io::MappedFile::AccessQualifier qualifier,
        foundation::io::MappedFile::AccessOrdering ordering) noexcept;
    [[nodiscard]] int ToFd(intptr_t value) noexcept;
    [[nodiscard]] uint64_t PageSize() noexcept;
    [[nodiscard]] bool TrySetOfdLock(int fd, short lock_type, off_t offset) noexcept;
    [[nodiscard]] bool AcquireShareLocks(
        int fd,
        foundation::io::MappedFile::AccessQualifier qualifier,
        foundation::io::MappedFile::ShareIntent intent,
        bool is_create) noexcept;
    void ApplyAccessAdvice(
        void* addr,
        size_t length,
        foundation::io::MappedFile::AccessOrdering ordering) noexcept;
    [[nodiscard]] std::expected<uint64_t, foundation::io::MappedFileResult> QueryFileSize(int fd) noexcept;
    [[nodiscard]] std::expected<MappedRange, foundation::io::MappedFileResult> MapRange(
        int fd,
        const PosixAccessConfig& config,
        foundation::io::MappedFile::AccessOrdering ordering,
        uint64_t offset,
        uint64_t size) noexcept;
    [[nodiscard]] foundation::io::MappedFileResult SyncView(
        std::byte* view_base,
        size_t offset,
        size_t size) noexcept;
} // namespace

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

    const PosixAccessConfig config = ResolveAccessConfig(options.Qualifier, options.Ordering);
    const int fd = ::open(path.c_str(), config.OpenFlags);

    if (fd < 0)
    {
        return std::unexpected(MappedFileResult::OpenFailed);
    }

    if (!AcquireShareLocks(fd, options.Qualifier, options.Sharing, false))
    {
        ::close(fd);
        return std::unexpected(MappedFileResult::OpenFailed);
    }

    const std::expected<uint64_t, MappedFileResult> sizeRes = QueryFileSize(fd);

    if (!sizeRes.has_value() ||
        *sizeRes == 0u ||
        *sizeRes > std::numeric_limits<size_t>::max())
    {
        ::close(fd);
        return std::unexpected(sizeRes.has_value() ? MappedFileResult::MappingFailed : sizeRes.error());
    }

    const uint64_t fileSize = *sizeRes;

    if (options.Offset >= fileSize || options.Size > fileSize - options.Offset)
    {
        ::close(fd);
        return std::unexpected(MappedFileResult::InvalidArguments);
    }

    const uint64_t rangeSize = (options.Size == 0u) ? fileSize - options.Offset : options.Size;
    const std::expected<MappedRange, MappedFileResult> range =
        MapRange(fd, config, options.Ordering, options.Offset, rangeSize);

    if (!range.has_value())
    {
        ::close(fd);
        return std::unexpected(range.error());
    }

    MappedFile result{};
    result.fileHandle = static_cast<intptr_t>(fd);
    result.mappingHandle = static_cast<uintptr_t>(range->MappedLength);
    result.mappedBase = range->Base;
    result.viewBase = range->Data;
    result.byteOffset = options.Offset;
    result.byteSize = rangeSize;
    result.qualifier = options.Qualifier;
    result.ordering = options.Ordering;
    result.shareIntent = options.Sharing;
    result.storageIntent = StorageIntent::Plain;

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

    const uint64_t maxSigned = static_cast<uint64_t>(std::numeric_limits<off_t>::max());

    if (byte_size > maxSigned || byte_size > std::numeric_limits<size_t>::max())
    {
        return std::unexpected(MappedFileResult::InvalidArguments);
    }

    const PosixAccessConfig config = ResolveAccessConfig(AccessQualifier::ReadWrite, ordering);

    // Try O_EXCL first so a failed lock on an existing file never truncates it and we know whether to unlink on failure.
    bool createdNewFile = true;
    int fd = ::open(path.c_str(), config.OpenFlags | O_CREAT | O_EXCL, 0666);

    if (fd < 0)
    {
        if (errno != EEXIST)
        {
            return std::unexpected(MappedFileResult::OpenFailed);
        }

        createdNewFile = false;
        fd = ::open(path.c_str(), config.OpenFlags);

        if (fd < 0)
        {
            return std::unexpected(MappedFileResult::OpenFailed);
        }
    }

    if (!AcquireShareLocks(fd, AccessQualifier::ReadWrite, share_intent, true))
    {
        ::close(fd);

        if (createdNewFile)
        {
            ::unlink(path.c_str());
        }

        return std::unexpected(MappedFileResult::OpenFailed);
    }

    if (::ftruncate(fd, static_cast<off_t>(byte_size)) != 0)
    {
        ::close(fd);

        if (createdNewFile)
        {
            ::unlink(path.c_str());
        }

        return std::unexpected(MappedFileResult::ResizeFailed);
    }

    const std::expected<MappedRange, MappedFileResult> range =
        MapRange(fd, config, ordering, 0u, byte_size);

    if (!range.has_value())
    {
        ::close(fd);

        if (createdNewFile)
        {
            ::unlink(path.c_str());
        }

        return std::unexpected(range.error());
    }

    // Downgrade the presence lock for SingleWriter now that creation checked no other handle was open.
    if (share_intent == ShareIntent::SingleWriter)
    {
        (void)TrySetOfdLock(fd, F_RDLCK, k_LockPresenceOffset);
    }

    MappedFile result{};
    result.fileHandle = static_cast<intptr_t>(fd);
    result.mappingHandle = static_cast<uintptr_t>(range->MappedLength);
    result.mappedBase = range->Base;
    result.viewBase = range->Data;
    result.byteOffset = 0u;
    result.byteSize = byte_size;
    result.qualifier = AccessQualifier::ReadWrite;
    result.ordering = ordering;
    result.shareIntent = share_intent;
    result.storageIntent = StorageIntent::Plain;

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

    if (size == 0u || qualifier != AccessQualifier::ReadWrite)
    {
        return MappedFileResult::Success;
    }

    return SyncView(viewBase, offset, size);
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

    if (::fsync(ToFd(fileHandle)) != 0)
    {
        return MappedFileResult::FlushFailed;
    }

    return MappedFileResult::Success;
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
    const uintptr_t pageSize = static_cast<uintptr_t>(PageSize());
    const uintptr_t startAddress = reinterpret_cast<uintptr_t>(viewBase + offset);
    const uintptr_t alignedStart = startAddress - (startAddress % pageSize);
    const size_t alignedLength = static_cast<size_t>(startAddress - alignedStart) + clampedSize;

    [[maybe_unused]] const int ignored = ::madvise(reinterpret_cast<void*>(alignedStart), alignedLength, MADV_WILLNEED);
}

void MappedFile::Close() noexcept
{
    if (mappedBase != nullptr && mappingHandle != 0u)
    {
        ::munmap(mappedBase, static_cast<size_t>(mappingHandle));
    }

    mappedBase = nullptr;
    viewBase = nullptr;
    mappingHandle = 0u;

    if (fileHandle != k_InvalidFileHandle)
    {
        ::close(ToFd(fileHandle));
        fileHandle = k_InvalidFileHandle;
    }

    byteOffset = 0u;
    byteSize = 0u;
    qualifier = AccessQualifier::Invalid;
    ordering = AccessOrdering::Invalid;
    shareIntent = ShareIntent::Invalid;
    storageIntent = StorageIntent::Invalid;
}
}

namespace
{
    PosixAccessConfig ResolveAccessConfig(
        foundation::io::MappedFile::AccessQualifier qualifier,
        foundation::io::MappedFile::AccessOrdering ordering) noexcept
    {
        using foundation::io::MappedFile;
        (void)ordering;

        switch (qualifier)
        {
        case MappedFile::AccessQualifier::ReadOnly:
            return PosixAccessConfig
            {
                .OpenFlags = O_RDONLY | O_CLOEXEC,
                .ProtFlags = PROT_READ,
                .MapFlags = MAP_SHARED,
            };
        case MappedFile::AccessQualifier::ReadWrite:
            return PosixAccessConfig
            {
                .OpenFlags = O_RDWR | O_CLOEXEC,
                .ProtFlags = PROT_READ | PROT_WRITE,
                .MapFlags = MAP_SHARED,
            };
        case MappedFile::AccessQualifier::CopyOnWrite:
            return PosixAccessConfig
            {
                .OpenFlags = O_RDONLY | O_CLOEXEC,
                .ProtFlags = PROT_READ | PROT_WRITE,
                .MapFlags = MAP_PRIVATE,
            };
        case MappedFile::AccessQualifier::Invalid:
            break;
        }

        return PosixAccessConfig{};
    }

    int ToFd(intptr_t value) noexcept
    {
        return static_cast<int>(value);
    }

    uint64_t PageSize() noexcept
    {
        const long pageSize = ::sysconf(_SC_PAGESIZE);
        return (pageSize > 0) ? static_cast<uint64_t>(pageSize) : 4096u;
    }

    bool TrySetOfdLock(int fd, short lock_type, off_t offset) noexcept
    {
        struct flock lock{};
        lock.l_type = lock_type;
        lock.l_whence = SEEK_SET;
        lock.l_start = offset;
        lock.l_len = 1;
        lock.l_pid = 0;

        return ::fcntl(fd, F_OFD_SETLK, &lock) == 0;
    }

    bool AcquireShareLocks(
        int fd,
        foundation::io::MappedFile::AccessQualifier qualifier,
        foundation::io::MappedFile::ShareIntent intent,
        bool is_create) noexcept
    {
        using foundation::io::MappedFile;

        if (intent == MappedFile::ShareIntent::Unrestricted)
        {
            return true;
        }

        if (qualifier == MappedFile::AccessQualifier::ReadWrite)
        {
            if (!TrySetOfdLock(fd, F_WRLCK, k_LockWriterOffset))
            {
                return false;
            }

            const short presenceLock =
                (intent == MappedFile::ShareIntent::Exclusive || is_create) ? F_WRLCK : F_RDLCK;

            return TrySetOfdLock(fd, presenceLock, k_LockPresenceOffset);
        }

        if (intent == MappedFile::ShareIntent::Exclusive)
        {
            if (!TrySetOfdLock(fd, F_RDLCK, k_LockWriterOffset))
            {
                return false;
            }
        }

        return TrySetOfdLock(fd, F_RDLCK, k_LockPresenceOffset);
    }

    void ApplyAccessAdvice(
        void* addr,
        size_t length,
        foundation::io::MappedFile::AccessOrdering ordering) noexcept
    {
        using foundation::io::MappedFile;

        switch (ordering)
        {
        case MappedFile::AccessOrdering::Sequential:
            (void)::madvise(addr, length, MADV_SEQUENTIAL);
            break;
        case MappedFile::AccessOrdering::Random:
            (void)::madvise(addr, length, MADV_RANDOM);
            break;
        case MappedFile::AccessOrdering::Default:
        case MappedFile::AccessOrdering::Invalid:
            break;
        }
    }

    std::expected<uint64_t, foundation::io::MappedFileResult> QueryFileSize(int fd) noexcept
    {
        struct stat info{};

        if (::fstat(fd, &info) != 0 || info.st_size < 0)
        {
            return std::unexpected(foundation::io::MappedFileResult::OpenFailed);
        }

        return static_cast<uint64_t>(info.st_size);
    }

    std::expected<MappedRange, foundation::io::MappedFileResult> MapRange(
        int fd,
        const PosixAccessConfig& config,
        foundation::io::MappedFile::AccessOrdering ordering,
        uint64_t offset,
        uint64_t size) noexcept
    {
        const uint64_t pageSize = PageSize();
        const uint64_t lead = offset % pageSize;
        const uint64_t viewOffset = offset - lead;

        if (size > std::numeric_limits<size_t>::max() - lead)
        {
            return std::unexpected(foundation::io::MappedFileResult::InvalidArguments);
        }

        const size_t mappedLength = static_cast<size_t>(lead + size);
        void* view = ::mmap(nullptr, mappedLength, config.ProtFlags, config.MapFlags, fd, static_cast<off_t>(viewOffset));

        if (view == MAP_FAILED)
        {
            return std::unexpected(foundation::io::MappedFileResult::ViewFailed);
        }

        ApplyAccessAdvice(view, mappedLength, ordering);
        std::byte* base = static_cast<std::byte*>(view);

        return MappedRange{ .Base = base, .Data = base + lead, .MappedLength = mappedLength };
    }

    foundation::io::MappedFileResult SyncView(
        std::byte* view_base,
        size_t offset,
        size_t size) noexcept
    {
        const uintptr_t pageSize = static_cast<uintptr_t>(PageSize());
        const uintptr_t startAddress = reinterpret_cast<uintptr_t>(view_base + offset);
        const uintptr_t alignedStart = startAddress - (startAddress % pageSize);
        const size_t alignedLength = static_cast<size_t>(startAddress - alignedStart) + size;

        if (::msync(reinterpret_cast<void*>(alignedStart), alignedLength, MS_SYNC) != 0)
        {
            return foundation::io::MappedFileResult::FlushFailed;
        }

        return foundation::io::MappedFileResult::Success;
    }
} // namespace
