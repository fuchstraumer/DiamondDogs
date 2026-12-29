#include "WriteWholeFile.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <span>
#include <system_error>
#include <vector>

namespace cc::detail
{

// std::ofstream cannot fsync; a power loss can leave a torn file, which ArtifactStore::Verify() detects.
bool WriteWholeFile(const std::filesystem::path& path, uint64_t byte_size, std::span<const FilePart> parts)
{
    std::ofstream file{ path, std::ios::binary | std::ios::trunc };
    uint64_t written = 0;

    const auto writeZerosTo = [&](uint64_t offset)
    {
        const std::vector<char> zeros(static_cast<size_t>(offset - written), '\0');
        file.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
        written = offset;
    };

    for (const FilePart& part : parts)
    {
        writeZerosTo(part.Offset);
        file.write(reinterpret_cast<const char*>(part.Bytes.data()), static_cast<std::streamsize>(part.Bytes.size()));
        written += part.Bytes.size();
    }

    writeZerosTo(byte_size);
    file.close();

    return !file.fail();
}

void CompressIfPossible(const std::filesystem::path&)
{
}

uint64_t DiskBytesOf(const std::filesystem::path& path)
{
    std::error_code error;
    const uint64_t bytes = std::filesystem::file_size(path, error);

    return error ? 0 : bytes;
}

}
