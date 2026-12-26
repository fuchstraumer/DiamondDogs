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
    Success = 1,
    InvalidArguments,
    OpenFailed,
    ResizeFailed,
    MappingFailed,
    ViewFailed,
    FlushFailed,
};

[[nodiscard]] std::string_view ToString(MappedFileResult result) noexcept;

enum class MappedFileAccess : uint8_t
{
    Invalid = 0,
    ReadOnly = 1,
    ReadWrite = 2,
};

class MappedFile final
{
public:
    MappedFile() noexcept;
    ~MappedFile() noexcept;
    MappedFile(MappedFile&& other) noexcept;
    MappedFile& operator=(MappedFile&& other) noexcept;
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    [[nodiscard]] static std::expected<MappedFile, MappedFileResult> OpenReadOnly(
        const std::filesystem::path& path);
    [[nodiscard]] static std::expected<MappedFile, MappedFileResult> OpenReadWrite(
        const std::filesystem::path& path);
    [[nodiscard]] static std::expected<MappedFile, MappedFileResult> CreateReadWrite(
        const std::filesystem::path& path,
        uint64_t byte_size);

    [[nodiscard]] bool IsOpen() const noexcept;
    [[nodiscard]] MappedFileAccess Access() const noexcept;
    [[nodiscard]] uint64_t ByteSize() const noexcept;
    [[nodiscard]] std::span<const std::byte> ReadBytes() const noexcept;
    [[nodiscard]] std::span<std::byte> WriteBytes() noexcept;
    [[nodiscard]] MappedFileResult Flush() noexcept;
    [[nodiscard]] MappedFileResult FlushDurable() noexcept;
    void Prefetch() const noexcept;
    void Close() noexcept;

private:
    uintptr_t fileHandle{ 0u };
    uintptr_t mappingHandle{ 0u };
    std::byte* viewBase{ nullptr };
    uint64_t byteSize{ 0u };
    MappedFileAccess access{ MappedFileAccess::Invalid };
};
}

#endif // !DIAMOND_DOGS_FOUNDATION_IO_MAPPED_FILE_HPP
