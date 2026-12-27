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
        // keeps Bytes alive; an artifact made from a source has a copy of it
        std::shared_ptr<const void> Owner;
    };

    // The source files of the graphs, by the hash of their contents. A file stays open, and on Windows nobody can
    // write to it, until the table is destroyed. So the bytes that a key was made from are the bytes that a run
    // reads. The module README, section "Source files", explains it.
    class SourceTable
    {
    public:
        SourceTable() = default;
        // an executor holds the address
        SourceTable(const SourceTable&) = delete;
        SourceTable& operator=(const SourceTable&) = delete;
        SourceTable(SourceTable&&) = delete;
        SourceTable& operator=(SourceTable&&) = delete;

        // Opens the file and hashes all of it. A path that the table has already returns its key at once.
        [[nodiscard]] std::expected<foundation::content::BlobKey, Diagnostic> Add(const std::filesystem::path& path);
        // Returns null for contents that no added file has.
        [[nodiscard]] const SourceBytes* Find(const foundation::content::BlobKey& contents) const;

    private:
        struct OpenFile
        {
            foundation::content::BlobKey Contents;
            // each path keeps its own file open, also when another path has the same contents
            std::shared_ptr<const void> Owner;
        };

        std::map<std::filesystem::path, OpenFile> filesByPath;
        std::unordered_map<foundation::content::BlobKey, SourceBytes,
                           foundation::content::KeyHasher<foundation::content::BlobTag>> sources;
    };
}

#endif // !DIAMOND_DOGS_CC_SOURCE_TABLE_HPP
