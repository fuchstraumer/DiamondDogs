#pragma once
#ifndef DIAMOND_DOGS_CC_WRITE_WHOLE_FILE_HPP
#define DIAMOND_DOGS_CC_WRITE_WHOLE_FILE_HPP
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>

namespace cc::detail
{

struct FilePart
{
    uint64_t Offset{ 0 };
    std::span<const std::byte> Bytes;
};

// Writes sorted, non-overlapping parts (zero-filling gaps) and flushes to disk where supported.
[[nodiscard]] bool WriteWholeFile(const std::filesystem::path& path, uint64_t byte_size, std::span<const FilePart> parts);

// Compresses a finished file in place, if the platform can. A failure leaves the file as it was.
void CompressIfPossible(const std::filesystem::path& path);

// The bytes that the file takes on the disk, or 0 if it cannot be read.
[[nodiscard]] uint64_t DiskBytesOf(const std::filesystem::path& path);

}

#endif // !DIAMOND_DOGS_CC_WRITE_WHOLE_FILE_HPP
