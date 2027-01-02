#include "io/FileStorage.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <sys/stat.h>

namespace
{
    constexpr uint64_t k_StatBlockBytes = 512u;
} // namespace

namespace foundation::io
{

bool CompressFile(const std::filesystem::path& path) noexcept
{
    (void)path;
    return false;
}

std::optional<uint64_t> SizeOnDisk(const std::filesystem::path& path) noexcept
{
    if (path.empty())
    {
        return std::nullopt;
    }

    struct stat info{};

    if (::stat(path.c_str(), &info) != 0 || info.st_size < 0 || info.st_blocks < 0)
    {
        return std::nullopt;
    }

    const uint64_t logicalBytes = static_cast<uint64_t>(info.st_size);
    const uint64_t allocatedBytes = static_cast<uint64_t>(info.st_blocks) * k_StatBlockBytes;

    // Match GetCompressedFileSizeW: report smaller disk usage for compressed/sparse files, else logical size.
    if (allocatedBytes > 0u && allocatedBytes < logicalBytes)
    {
        return allocatedBytes;
    }

    return logicalBytes;
}

}
