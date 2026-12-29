#include "WriteWholeFile.hpp"
#include "io/FileStorage.hpp"
#include "io/MappedFile.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>

namespace cc::detail
{

bool WriteWholeFile(const std::filesystem::path& path, uint64_t byte_size, std::span<const FilePart> parts)
{
    using foundation::io::MappedFile;
    using foundation::io::MappedFileResult;

    // Pre-allocate full byte_size up front so ENOSPC fails cleanly here rather than faulting on a mapped write. A file that
    // is compressed while it is written has no such guarantee, so it is Plain here: see CompressIfPossible().
    std::expected<MappedFile, MappedFileResult> created = MappedFile::Create(path,
                                                                             byte_size,
                                                                             MappedFile::AccessOrdering::Sequential,
                                                                             MappedFile::ShareIntent::Exclusive,
                                                                             MappedFile::StorageIntent::Plain);

    if (!created.has_value())
    {
        return false;
    }

    const std::span<std::byte> target = created->WriteBytes();

    for (const FilePart& part : parts)
    {
        std::ranges::copy(part.Bytes, target.subspan(static_cast<size_t>(part.Offset)).begin());
    }

    return created->FlushDurable() == MappedFileResult::Success;
}

void CompressIfPossible(const std::filesystem::path& path)
{
    foundation::io::CompressFile(path);
}

uint64_t DiskBytesOf(const std::filesystem::path& path)
{
    return foundation::io::SizeOnDisk(path).value_or(0);
}

}
