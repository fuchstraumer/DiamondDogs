#include "OpenSourceFile.hpp"
#include "SourceTable.hpp"
#include "io/MappedFile.hpp"
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <utility>

namespace cc::detail
{
    std::optional<SourceBytes> OpenSourceFile(const std::filesystem::path& path)
    {
        using namespace foundation::io;
        // other readers may open the file, and writers may not: the key must stay the hash of these bytes
        const MappedFile::OpenOptions options
        {
            .Qualifier = MappedFile::AccessQualifier::ReadOnly,
            .Ordering = MappedFile::AccessOrdering::Default,
            .Sharing = MappedFile::ShareIntent::Exclusive,
        };
        std::expected<MappedFile, MappedFileResult> opened = MappedFile::Open(path, options);

        if (!opened.has_value())
        {
            return std::nullopt;
        }

        const std::shared_ptr<const MappedFile> file =
            std::make_shared<const MappedFile>(std::move(*opened));

        return SourceBytes{ .Bytes = file->ReadBytes(), .Owner = file };
    }
}
