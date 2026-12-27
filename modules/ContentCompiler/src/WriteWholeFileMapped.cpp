#include "WriteWholeFile.hpp"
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

    // Create takes the whole size from the disk now, so a full disk fails here and not at a write into the mapping
    std::expected<MappedFile, MappedFileResult> created = MappedFile::Create(path,
                                                                             byte_size,
                                                                             MappedFile::AccessOrdering::Sequential,
                                                                             MappedFile::ShareIntent::Exclusive);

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

}
