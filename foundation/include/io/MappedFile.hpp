#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_IO_MAPPED_FILE_HPP
#define DIAMOND_DOGS_FOUNDATION_IO_MAPPED_FILE_HPP

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string_view>

namespace foundation::io
{

enum class MappedFileResult : uint8_t
{
    Invalid = 0,
    Success,
    InvalidArguments,
    OpenFailed,
    ResizeFailed,
    MappingFailed,
    ViewFailed,
    FlushFailed,
    PrivateWrites, // a copy-on-write view never reaches the file
};

[[nodiscard]] std::string_view ToString(MappedFileResult result) noexcept;

class MappedFile final
{
public:
    enum class AccessQualifier : uint8_t
    {
        Invalid = 0,
        ReadOnly = 1,
        ReadWrite = 2,
        CopyOnWrite = 3,
    };

    // Advisory access-pattern hint, for madvise and posix_fadvise. The Win32 backend does not use it.
    enum class AccessOrdering : uint8_t
    {
        Invalid = 0,
        Default = 1,
        Sequential = 2,
        Random = 3,
    };

    enum class ShareIntent : uint8_t
    {
        Invalid = 0,
        Exclusive,    // ReadWrite blocks all other handles; ReadOnly and CopyOnWrite block writers only
        SingleWriter, // one writer, many readers: a reader sees what the writer changes
        Unrestricted, // No sharing restrictions (matches POSIX default)
    };

    enum class StorageIntent : uint8_t
    {
        Invalid = 0,
        Plain,
        Compressed, // the file system compresses the file; a volume that cannot do this stores it plain
    };

    /** Offset and Size choose the bytes of the file to map. Offset can be any byte, and a Size of 0 maps to the
     * end of the file. Windows reserves memory for each mapped byte of a CopyOnWrite view when it opens, so map
     * only the range that you change. */
    struct OpenOptions
    {
        AccessQualifier Qualifier{ AccessQualifier::ReadOnly };
        AccessOrdering Ordering{ AccessOrdering::Default };
        ShareIntent Sharing{ ShareIntent::SingleWriter };
        uint64_t Offset{ 0u };
        uint64_t Size{ 0u };
    };

    MappedFile() noexcept;
    ~MappedFile() noexcept;
    MappedFile(MappedFile&& other) noexcept;
    MappedFile& operator=(MappedFile&& other) noexcept;
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    [[nodiscard]] static std::expected<MappedFile, MappedFileResult> Open(
        const std::filesystem::path& path,
        OpenOptions options);

    [[nodiscard]] static std::expected<MappedFile, MappedFileResult> Create(
        const std::filesystem::path& path,
        uint64_t byte_size,
        AccessOrdering ordering,
        ShareIntent share_intent,
        StorageIntent storage);

    [[nodiscard]] bool IsOpen() const noexcept;
    [[nodiscard]] AccessQualifier Qualifier() const noexcept;
    [[nodiscard]] AccessOrdering Ordering() const noexcept;
    [[nodiscard]] ShareIntent Sharing() const noexcept;
    /** Returns how the file system stores the file, which can differ from what Create asked for. */
    [[nodiscard]] StorageIntent Storage() const noexcept;
    /** Returns the position in the file of the first mapped byte. */
    [[nodiscard]] uint64_t ByteOffset() const noexcept;
    /** Returns the count of mapped bytes, which is the size of the file only when the whole file is mapped. */
    [[nodiscard]] uint64_t ByteSize() const noexcept;
    [[nodiscard]] std::span<const std::byte> ReadBytes() const noexcept;
    [[nodiscard]] std::span<std::byte> WriteBytes() noexcept;
    // Offsets of Flush, FlushDurable and Prefetch count from the first mapped byte.
    [[nodiscard]] MappedFileResult Flush() noexcept;
    [[nodiscard]] MappedFileResult Flush(size_t offset, size_t size) noexcept;
    /** Returns after the bytes and the metadata of the file are on the disk. */
    [[nodiscard]] MappedFileResult FlushDurable() noexcept;
    [[nodiscard]] MappedFileResult FlushDurable(size_t offset, size_t size) noexcept;
    void Prefetch() const noexcept;
    void Prefetch(size_t offset, size_t size) const noexcept;
    void Close() noexcept;

private:
    intptr_t fileHandle{ -1 };
    uintptr_t mappingHandle{ 0u };
    std::byte* mappedBase{ nullptr }; // where the view starts, up to one allocation granule before viewBase
    std::byte* viewBase{ nullptr };
    uint64_t byteOffset{ 0u };
    uint64_t byteSize{ 0u };
    AccessQualifier qualifier{ AccessQualifier::Invalid };
    AccessOrdering ordering{ AccessOrdering::Invalid };
    ShareIntent shareIntent{ ShareIntent::Invalid };
    StorageIntent storageIntent{ StorageIntent::Invalid };
};

}

#endif // !DIAMOND_DOGS_FOUNDATION_IO_MAPPED_FILE_HPP
