#include "SourceTable.hpp"
#include "ContentDiagnostic.hpp"
#include "OpenSourceFile.hpp"
#include "content/Key.hpp"
#include "content/RecipeKey.hpp"
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

namespace
{
    // Canonicalize so equivalent paths like "a/../b" and "b" are not opened and hashed twice.
    [[nodiscard]] std::filesystem::path OnePathOf(const std::filesystem::path& path);
    // Use generic_u8string() because path::string() throws on non-ANSI characters under Windows code pages.
    [[nodiscard]] std::string TextOf(const std::filesystem::path& path);
}

namespace cc
{
    std::expected<foundation::content::BlobKey, Diagnostic> SourceTable::Add(const std::filesystem::path& path)
    {
        const std::filesystem::path onePath = OnePathOf(path);
        const auto found = filesByPath.find(onePath);

        if (found != filesByPath.end())
        {
            return found->second.Contents;
        }

        std::optional<SourceBytes> opened = detail::OpenSourceFile(onePath);

        if (!opened.has_value())
        {
            return std::unexpected(Diagnostic
            {
                .Level = Severity::Error,
                .Code = DiagnosticCode::SourceFileNotReadable,
                .Message = std::format("the source file \"{}\" does not exist, is empty, or cannot be opened",
                                       TextOf(onePath)),
            });
        }

        const foundation::content::BlobKey contents = foundation::content::HashBlob(opened->Bytes);
        filesByPath.emplace(onePath, OpenFile{ .Contents = contents, .Owner = opened->Owner });
        // Deduplicate by content hash, keeping the first opened mapping.
        sources.try_emplace(contents, std::move(*opened));

        return contents;
    }

    const SourceBytes* SourceTable::Find(const foundation::content::BlobKey& contents) const
    {
        const auto found = sources.find(contents);

        return found == sources.end() ? nullptr : &found->second;
    }
}

namespace
{
    std::filesystem::path OnePathOf(const std::filesystem::path& path)
    {
        std::error_code error;
        std::filesystem::path canonical = std::filesystem::weakly_canonical(path, error);

        return error ? path : canonical;
    }

    std::string TextOf(const std::filesystem::path& path)
    {
        const std::u8string text = path.generic_u8string();

        return std::string{ text.begin(), text.end() };
    }
}
