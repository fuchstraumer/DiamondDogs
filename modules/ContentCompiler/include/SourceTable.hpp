#pragma once
#ifndef DIAMOND_DOGS_CC_SOURCE_TABLE_HPP
#define DIAMOND_DOGS_CC_SOURCE_TABLE_HPP
#include "ContentDiagnostic.hpp"
#include "content/Key.hpp"
#include <cstddef>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <unordered_map>

namespace cc
{
    struct SourceBytes
    {
        std::span<const std::byte> Bytes;
        std::shared_ptr<const void> Owner;
    };

    // Content-hashed registry of external input files. Keeps files open/mapped until destruction
    // (blocking concurrent writes on Windows) so hashed bytes cannot drift before execution reads them.
    class SourceTable
    {
    public:
        SourceTable() = default;
        // Executor retains a non-owning pointer to this table.
        SourceTable(const SourceTable&) = delete;
        SourceTable& operator=(const SourceTable&) = delete;
        SourceTable(SourceTable&&) = delete;
        SourceTable& operator=(SourceTable&&) = delete;

        // Opens and hashes path on first call; repeated calls for an already-added path return immediately.
        [[nodiscard]] std::expected<foundation::content::BlobKey, Diagnostic> Add(const std::filesystem::path& path);
        [[nodiscard]] const SourceBytes* Find(const foundation::content::BlobKey& contents) const;

    private:
        struct OpenFile
        {
            foundation::content::BlobKey Contents;
            // Keeps every added path open individually even when two paths share identical contents.
            std::shared_ptr<const void> Owner;
        };

        std::map<std::filesystem::path, OpenFile> filesByPath;
        std::unordered_map<foundation::content::BlobKey, SourceBytes,
                           foundation::content::KeyHasher<foundation::content::BlobTag>> sources;
    };
}

#endif // !DIAMOND_DOGS_CC_SOURCE_TABLE_HPP
