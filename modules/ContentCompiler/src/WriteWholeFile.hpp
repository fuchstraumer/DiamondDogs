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

}

#endif // !DIAMOND_DOGS_CC_WRITE_WHOLE_FILE_HPP
