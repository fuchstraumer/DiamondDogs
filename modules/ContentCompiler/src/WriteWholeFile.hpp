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

// Creates the file and writes the parts, in ascending order and with no overlap. Gaps are zero. Returns true after all of
// it is on the disk. One source file per platform defines it, like OpenSourceFile.
[[nodiscard]] bool WriteWholeFile(const std::filesystem::path& path, uint64_t byte_size, std::span<const FilePart> parts);

}

#endif // !DIAMOND_DOGS_CC_WRITE_WHOLE_FILE_HPP
