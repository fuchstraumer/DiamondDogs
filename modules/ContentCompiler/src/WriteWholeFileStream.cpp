#include "WriteWholeFile.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <span>
#include <vector>

namespace cc::detail
{

// The standard library cannot wait for the disk, so a power loss here can leave a file with a hole. Verify finds it.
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

}
