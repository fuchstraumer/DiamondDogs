#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_IO_FILE_STORAGE_HPP
#define DIAMOND_DOGS_FOUNDATION_IO_FILE_STORAGE_HPP

#include <cstdint>
#include <filesystem>
#include <optional>

namespace foundation::io
{

/** Asks the file system to compress a finished file in place, and waits until that is on the disk. Returns false when
 * the file stays as it was, for example on a volume that cannot compress. No other handle to the file can be open. */
bool CompressFile(const std::filesystem::path& path) noexcept;

/** Returns the bytes that the file takes on its volume, which are fewer than its size when it is compressed. Returns
 * nothing when the file cannot be read. */
[[nodiscard]] std::optional<uint64_t> SizeOnDisk(const std::filesystem::path& path) noexcept;

}

#endif // !DIAMOND_DOGS_FOUNDATION_IO_FILE_STORAGE_HPP
