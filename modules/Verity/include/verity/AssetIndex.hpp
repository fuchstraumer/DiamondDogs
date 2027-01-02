#pragma once
#ifndef DIAMOND_DOGS_VERITY_ASSET_INDEX_HPP
#define DIAMOND_DOGS_VERITY_ASSET_INDEX_HPP
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;

namespace vy
{
enum class IndexStatus : uint8_t
{
    Invalid = 0,
    Ok,
    OpenFailed,
    SqlError,
    IoError,
};

struct IndexResult
{
    IndexStatus Status{ IndexStatus::Invalid };
    std::string Message;

    [[nodiscard]] constexpr bool Succeeded() const noexcept
    {
        return Status == IndexStatus::Ok;
    }
};

struct IndexedAsset
{
    AssetId Id{};
    std::string Type;
    int32_t SchemaVersion{ 0 };
    std::string Path;
    std::string DiskPath;
    std::string Name;
    std::string Slug;
    std::string FileHash;
    int64_t Revision{ 0 };
    bool ReadOnly{ false };
};

struct IndexedDependency
{
    AssetId Id{};
    std::string Path;
    std::string Type;
    int32_t Depth{ 0 };
};

struct IndexedProblem
{
    AssetId Id{};
    std::string DiskPath;
    DiagnosticSeverity Severity{ DiagnosticSeverity::Invalid };
    std::string Code;
    std::string FieldPath;
    std::string Message;
};

struct IndexedAssetUpdate
{
    AssetHeader Header;
    std::string LogicalPath;
    std::string DiskPath;
    std::string Slug;
    std::string FileHash;
    int64_t Revision{ 0 };
    bool ReadOnly{ false };
    std::vector<AssetRefRecord> Refs;
    std::vector<BlobRef> Blobs;
};

/** @brief SQLite WAL index over Verity project asset files, references, tags, blobs, and diagnostics. */
class AssetIndex
{
public:
    AssetIndex() noexcept = default;
    ~AssetIndex() noexcept;

    AssetIndex(const AssetIndex&) = delete;
    AssetIndex& operator=(const AssetIndex&) = delete;
    AssetIndex(AssetIndex&& other) noexcept;
    AssetIndex& operator=(AssetIndex&& other) noexcept;

    /** @brief Opens or creates the SQLite database in WAL mode and ensures the schema exists. */
    [[nodiscard]] IndexResult Open(const std::filesystem::path& db_path);

    /** @brief Closes the database connection if open. */
    void Close() noexcept;

    /** @brief Returns true when a database connection is open. */
    [[nodiscard]] bool IsOpen() const noexcept;

    /** @brief Returns the active SQLite PRAGMA journal_mode string, or empty if closed. */
    [[nodiscard]] std::string JournalMode() const;

    /** @brief Drops and rebuilds all index tables from `<project_root>/assets` and `<project_root>/blobs`. */
    [[nodiscard]] IndexResult Rebuild(const std::filesystem::path& project_root,
                                      const TypeRegistry& registry);

    /** @brief Applies a batch of asset updates and deletions inside one BEGIN IMMEDIATE ... COMMIT transaction. */
    [[nodiscard]] IndexResult ApplyBatch(std::span<const IndexedAssetUpdate> updates,
                                         std::span<const AssetId> deleted_ids);

    /** @brief Returns true if any prepared statement on this connection is currently busy (un-reset). */
    [[nodiscard]] bool HasBusyStatements() const noexcept;

    /** @brief Looks up one indexed asset by its ID. */
    [[nodiscard]] std::optional<IndexedAsset> FindById(const AssetId& id) const;

    /** @brief Lists every indexed asset ordered by path, then ID. */
    [[nodiscard]] std::vector<IndexedAsset> ListAllAssets() const;

    /** @brief Searches indexed assets by text query and required tag intersection. */
    [[nodiscard]] std::vector<IndexedAsset> Search(std::string_view text_query,
                                                   std::span<const std::string_view> required_tags) const;

    /** @brief Returns assets that directly or transitively depend on target. */
    [[nodiscard]] std::vector<IndexedDependency> WhatUses(const AssetId& target, bool include_links) const;

    /** @brief Returns assets that source directly or transitively depends on. */
    [[nodiscard]] std::vector<IndexedDependency> WhatNeeds(const AssetId& source, bool include_links) const;

    /** @brief Lists blobs stored on disk that have no owner in blob_owners. */
    [[nodiscard]] std::vector<BlobRef> OrphanBlobs() const;

    /** @brief Returns all diagnostics recorded during the last Rebuild. */
    [[nodiscard]] std::vector<IndexedProblem> Problems() const;

    /** @brief Returns all tags attached to id, sorted ascending. */
    [[nodiscard]] std::vector<std::string> TagsOf(const AssetId& id) const;

private:
    sqlite3* db{ nullptr };
};

/** @brief Splits tag text on commas, spaces, tabs, and newlines, omitting empty tokens. */
[[nodiscard]] std::vector<std::string> SplitTags(std::string_view text);
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_ASSET_INDEX_HPP
