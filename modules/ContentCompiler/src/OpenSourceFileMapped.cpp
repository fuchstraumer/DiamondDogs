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
        // other readers may open the file, and writers may not: the key must stay the hash of these bytes
        std::expected<foundation::io::MappedFile, foundation::io::MappedFileResult> opened =
            foundation::io::MappedFile::OpenReadOnly(path);

        if (!opened.has_value())
        {
            return std::nullopt;
        }

        const std::shared_ptr<const foundation::io::MappedFile> file =
            std::make_shared<const foundation::io::MappedFile>(std::move(*opened));

        return SourceBytes{ .Bytes = file->ReadBytes(), .Owner = file };
    }
}
