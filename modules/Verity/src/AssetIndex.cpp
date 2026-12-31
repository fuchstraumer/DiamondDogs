#include "verity/AssetIndex.hpp"
#include "containers/DenseHashMap.hpp"
#include "io/TextFile.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/AssetValidator.hpp"
#include "verity/BlobStore.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <algorithm>
#include <cassert>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <sqlite3.h>

namespace vy
{
namespace
{
    constexpr int32_t k_MaxDependencyDepth = 1024;

    class Statement
    {
    public:
        Statement() noexcept = default;
        ~Statement() noexcept;

        Statement(const Statement&) = delete;
        Statement& operator=(const Statement&) = delete;
        Statement(Statement&& other) noexcept;
        Statement& operator=(Statement&& other) noexcept;

        [[nodiscard]] bool Prepare(sqlite3* db, std::string_view sql) noexcept;
        [[nodiscard]] sqlite3_stmt* Get() const noexcept;
        void Reset() noexcept;
        void Finalize() noexcept;

    private:
        sqlite3_stmt* stmt{ nullptr };
    };

    class StatementRunGuard
    {
    public:
        explicit StatementRunGuard(Statement& _statement) noexcept :
            statement{ _statement }
        {
        }

        ~StatementRunGuard() noexcept
        {
            statement.Reset();
        }

        StatementRunGuard(const StatementRunGuard&) = delete;
        StatementRunGuard& operator=(const StatementRunGuard&) = delete;

    private:
        Statement& statement;
    };

    class DebugReadCheckGuard
    {
    public:
        explicit DebugReadCheckGuard(sqlite3* _db) noexcept :
            db{ _db }
        {
        }

        ~DebugReadCheckGuard() noexcept
        {
#if !defined(NDEBUG)
            if (db != nullptr)
            {
                assert(sqlite3_get_autocommit(db) != 0);
                sqlite3_stmt* s = sqlite3_next_stmt(db, nullptr);

                while (s != nullptr)
                {
                    assert(sqlite3_stmt_busy(s) == 0);
                    s = sqlite3_next_stmt(db, s);
                }
            }
#endif
        }

        DebugReadCheckGuard(const DebugReadCheckGuard&) = delete;
        DebugReadCheckGuard& operator=(const DebugReadCheckGuard&) = delete;

    private:
        [[maybe_unused]] sqlite3* db{ nullptr };
    };

    struct AssetFileMeta
    {
        std::string FileHash;
        std::string Slug;
        bool ReadOnly{ false };
    };

    struct ParsedAssetFilePath
    {
        std::string LogicalPath;
        std::string Slug;
    };

    IndexResult ExecSql(sqlite3* db, const char* sql);
    IndexResult CreateSchema(sqlite3* db);
    IndexResult DropSchema(sqlite3* db);
    IndexResult PopulateIndexTables(sqlite3* db,
                                    const BlobStore& blob_store,
                                    std::span<const BlobDigest> blob_digests,
                                    std::span<const ProjectAssetEntry> entries,
                                    std::span<const AssetFileMeta> metas,
                                    const foundation::DenseHashMap<AssetId, int32_t, AssetIdHasher>& id_counts,
                                    std::span<const IndexedProblem> pending_problems);
    std::string SqliteErrorMessage(sqlite3* db);
    std::string ColumnText(sqlite3_stmt* stmt, int32_t column);
    std::string SeverityToString(DiagnosticSeverity severity);
    DiagnosticSeverity StringToSeverity(std::string_view text) noexcept;
    bool BindText(sqlite3_stmt* stmt, int32_t index, std::string_view text) noexcept;
    bool IsHexString(std::string_view text) noexcept;
    bool EndsWithVyJson(std::string_view path) noexcept;
    std::string NormalizeSlashes(const std::filesystem::path& path);
    ParsedAssetFilePath ComputeLogicalPathAndSlug(std::string_view relative_path);
    std::vector<std::filesystem::path> CollectAssetFiles(const std::filesystem::path& assets_root);
    std::string EscapeFts5Phrase(std::string_view text);
    std::string EscapeLikePattern(std::string_view text);
    IndexedAsset ReadIndexedAssetRow(sqlite3_stmt* stmt);
    std::vector<IndexedDependency> QueryDependencies(sqlite3* db,
                                                     const AssetId& start_id,
                                                     bool reverse_edges,
                                                     bool include_links);
    IndexResult InsertProblem(Statement& stmt,
                              const AssetId& asset_id,
                              std::string_view disk_path,
                              DiagnosticSeverity severity,
                              std::string_view code,
                              std::string_view field_path,
                              std::string_view message);
} // namespace

AssetIndex::~AssetIndex() noexcept
{
    Close();
}

AssetIndex::AssetIndex(AssetIndex&& other) noexcept :
    db{ other.db }
{
    other.db = nullptr;
}

AssetIndex& AssetIndex::operator=(AssetIndex&& other) noexcept
{
    if (this != &other)
    {
        Close();
        db = other.db;
        other.db = nullptr;
    }

    return *this;
}

IndexResult AssetIndex::Open(const std::filesystem::path& db_path)
{
    Close();

    const std::u8string pathU8 = db_path.u8string();
    const std::string pathString{ reinterpret_cast<const char*>(pathU8.data()), pathU8.size() };
    const bool isMemory = pathString == ":memory:" || pathString.empty();

    if (!isMemory && db_path.has_parent_path())
    {
        std::error_code ec;
        std::filesystem::create_directories(db_path.parent_path(), ec);

        if (ec)
        {
            return IndexResult
            {
                .Status = IndexStatus::IoError,
                .Message = "Failed to create index directory: " + ec.message(),
            };
        }
    }

    sqlite3* newDb = nullptr;
    const int32_t rc = sqlite3_open_v2(
        pathString.c_str(),
        &newDb,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
        nullptr);

    if (rc != SQLITE_OK)
    {
        std::string message = newDb != nullptr ? SqliteErrorMessage(newDb) : "sqlite3_open_v2 failed.";

        if (newDb != nullptr)
        {
            sqlite3_close(newDb);
        }

        return IndexResult
        {
            .Status = IndexStatus::OpenFailed,
            .Message = std::move(message),
        };
    }

    const IndexResult pragmasResult = ExecSql(
        newDb,
        "PRAGMA busy_timeout = 5000;"
        "PRAGMA synchronous = NORMAL;"
        "PRAGMA foreign_keys = ON;");

    if (!pragmasResult.Succeeded())
    {
        sqlite3_close(newDb);
        return pragmasResult;
    }

    const IndexResult walResult = ExecSql(newDb, "PRAGMA journal_mode = WAL;");

    if (!walResult.Succeeded())
    {
        sqlite3_close(newDb);
        return walResult;
    }

    const IndexResult schemaResult = CreateSchema(newDb);

    if (!schemaResult.Succeeded())
    {
        sqlite3_close(newDb);
        return schemaResult;
    }

    db = newDb;
    return IndexResult{ .Status = IndexStatus::Ok, .Message = {} };
}

void AssetIndex::Close() noexcept
{
    if (db != nullptr)
    {
        sqlite3_close(db);
        db = nullptr;
    }
}

bool AssetIndex::IsOpen() const noexcept
{
    return db != nullptr;
}

std::string AssetIndex::JournalMode() const
{
    if (db == nullptr)
    {
        return {};
    }

    Statement stmt;

    if (!stmt.Prepare(db, "PRAGMA journal_mode;"))
    {
        return {};
    }

    if (sqlite3_step(stmt.Get()) != SQLITE_ROW)
    {
        return {};
    }

    return ColumnText(stmt.Get(), 0);
}

IndexResult AssetIndex::Rebuild(const std::filesystem::path& project_root, const TypeRegistry& registry)
{
    if (db == nullptr)
    {
        return IndexResult
        {
            .Status = IndexStatus::OpenFailed,
            .Message = "AssetIndex is not open.",
        };
    }

    const std::filesystem::path assetsRoot = project_root / "assets";
    const std::filesystem::path blobsRoot = project_root / "blobs";
    const BlobStore blobStore{ blobsRoot };

    const std::vector<std::filesystem::path> assetFiles = CollectAssetFiles(assetsRoot);

    std::vector<ProjectAssetEntry> entries;
    std::vector<AssetFileMeta> metas;
    std::vector<IndexedProblem> pendingProblems;
    entries.reserve(assetFiles.size());
    metas.reserve(assetFiles.size());
    const size_t problemReserve = std::max(static_cast<size_t>(4u),
                                           static_cast<size_t>(assetFiles.size() / 4u));
    pendingProblems.reserve(problemReserve);

    for (const std::filesystem::path& filePath : assetFiles)
    {
        std::error_code relEc;
        const std::filesystem::path relPath = std::filesystem::relative(filePath, assetsRoot, relEc);
        const std::string normalizedRel = relEc ? NormalizeSlashes(filePath.filename())
                                                : NormalizeSlashes(relPath);
        const std::string diskPath = normalizedRel;
        const ParsedAssetFilePath parsedPath = ComputeLogicalPathAndSlug(normalizedRel);

        const std::optional<std::string> text = foundation::io::ReadTextFile(filePath);

        if (!text.has_value())
        {
            pendingProblems.push_back(IndexedProblem
            {
                .Id = {},
                .DiskPath = diskPath,
                .Severity = DiagnosticSeverity::Error,
                .Code = std::string{ ToString(VerityCode::BlobIoError) },
                .FieldPath = {},
                .Message = "Failed to read asset file.",
            });
            continue;
        }

        const std::span<const std::byte> rawBytes = std::as_bytes(std::span<const char>{ *text });
        const std::string fileHash = ComputeBlobDigest(rawBytes).ToHex();

        AssetReadResult read = ReadAssetDocument(*text, registry);

        if (!read.Succeeded())
        {
            if (read.Diagnostics.empty())
            {
                pendingProblems.push_back(IndexedProblem
                {
                    .Id = read.Document.Header.Id,
                    .DiskPath = diskPath,
                    .Severity = DiagnosticSeverity::Error,
                    .Code = std::string{ ToString(read.Code) },
                    .FieldPath = {},
                    .Message = "Failed to parse asset file.",
                });
            }
            else
            {
                for (const VerityDiagnostic& diag : read.Diagnostics)
                {
                    pendingProblems.push_back(IndexedProblem
                    {
                        .Id = read.Document.Header.Id,
                        .DiskPath = diskPath,
                        .Severity = diag.Severity,
                        .Code = std::string{ ToString(diag.Code) },
                        .FieldPath = diag.Path,
                        .Message = diag.Message,
                    });
                }
            }

            continue;
        }

        for (const VerityDiagnostic& diag : read.Diagnostics)
        {
            pendingProblems.push_back(IndexedProblem
            {
                .Id = read.Document.Header.Id,
                .DiskPath = diskPath,
                .Severity = diag.Severity,
                .Code = std::string{ ToString(diag.Code) },
                .FieldPath = diag.Path,
                .Message = diag.Message,
            });
        }

        const bool isReadOnly = read.Document.ReadOnly;

        entries.push_back(ProjectAssetEntry
        {
            .LogicalPath = parsedPath.LogicalPath,
            .DiskPath = diskPath,
            .Document = std::move(read.Document),
            .Refs = std::move(read.Refs),
            .Blobs = std::move(read.Blobs),
        });
        metas.push_back(AssetFileMeta
        {
            .FileHash = fileHash,
            .Slug = parsedPath.Slug,
            .ReadOnly = isReadOnly,
        });
    }

    foundation::DenseHashMap<AssetId, int32_t, AssetIdHasher> idCounts;
    idCounts.reserve(entries.size());

    for (const ProjectAssetEntry& entry : entries)
    {
        ++idCounts[entry.Document.Header.Id];
    }

    const ValidationResult validation = ValidateProject(entries, registry, &blobStore);

    for (const VerityDiagnostic& diag : validation.Diagnostics)
    {
        pendingProblems.push_back(IndexedProblem
        {
            .Id = {},
            .DiskPath = {},
            .Severity = diag.Severity,
            .Code = std::string{ ToString(diag.Code) },
            .FieldPath = diag.Path,
            .Message = diag.Message,
        });
    }

    const std::vector<BlobDigest> blobDigests = blobStore.ListAll();

    const IndexResult beginResult = ExecSql(db, "BEGIN IMMEDIATE;");

    if (!beginResult.Succeeded())
    {
        return beginResult;
    }

    auto rollbackAndReturn = [this](IndexResult failure) -> IndexResult
    {
        (void)ExecSql(db, "ROLLBACK;");
        return failure;
    };

    const IndexResult dropResult = DropSchema(db);

    if (!dropResult.Succeeded())
    {
        return rollbackAndReturn(dropResult);
    }

    const IndexResult createResult = CreateSchema(db);

    if (!createResult.Succeeded())
    {
        return rollbackAndReturn(createResult);
    }

    const IndexResult populateResult = PopulateIndexTables(
        db,
        blobStore,
        blobDigests,
        entries,
        metas,
        idCounts,
        pendingProblems);

    if (!populateResult.Succeeded())
    {
        return rollbackAndReturn(populateResult);
    }

    return ExecSql(db, "COMMIT;");
}

bool AssetIndex::HasBusyStatements() const noexcept
{
    if (db == nullptr)
    {
        return false;
    }

    sqlite3_stmt* stmt = sqlite3_next_stmt(db, nullptr);

    while (stmt != nullptr)
    {
        if (sqlite3_stmt_busy(stmt) != 0)
        {
            return true;
        }

        stmt = sqlite3_next_stmt(db, stmt);
    }

    return false;
}

IndexResult AssetIndex::ApplyBatch(std::span<const IndexedAssetUpdate> updates,
                                   std::span<const AssetId> deleted_ids)
{
    if (db == nullptr)
    {
        return IndexResult
        {
            .Status = IndexStatus::OpenFailed,
            .Message = "AssetIndex is not open.",
        };
    }

    if (updates.empty() && deleted_ids.empty())
    {
        assert(sqlite3_get_autocommit(db) != 0);
        assert(!HasBusyStatements());
        return IndexResult{ .Status = IndexStatus::Ok, .Message = {} };
    }

    const IndexResult beginResult = ExecSql(db, "BEGIN IMMEDIATE;");

    if (!beginResult.Succeeded())
    {
        assert(sqlite3_get_autocommit(db) != 0);
        assert(!HasBusyStatements());
        return beginResult;
    }

    IndexResult batchResult{ .Status = IndexStatus::Ok, .Message = {} };

    {
        Statement selectAssetRowId;
        Statement deleteAssets;
        Statement deleteRefs;
        Statement deleteTags;
        Statement deleteNames;
        Statement deleteBlobOwners;
        Statement deletePrototypes;
        Statement deleteProblems;
        Statement deleteProjectProblems;

        Statement insertBlob;
        Statement insertAsset;
        Statement insertRef;
        Statement insertTag;
        Statement insertName;
        Statement insertBlobOwner;
        Statement insertPrototype;

        const bool prepared =
            selectAssetRowId.Prepare(db, "SELECT rowid FROM assets WHERE id = ?;") &&
            deleteAssets.Prepare(db, "DELETE FROM assets WHERE id = ?;") &&
            deleteRefs.Prepare(db, "DELETE FROM refs WHERE from_id = ?;") &&
            deleteTags.Prepare(db, "DELETE FROM tags WHERE asset_id = ?;") &&
            deleteNames.Prepare(db, "DELETE FROM names WHERE rowid = ?;") &&
            deleteBlobOwners.Prepare(db, "DELETE FROM blob_owners WHERE asset_id = ?;") &&
            deletePrototypes.Prepare(db, "DELETE FROM prototypes WHERE asset_id = ?;") &&
            deleteProblems.Prepare(db, "DELETE FROM problems WHERE asset_id = ?;") &&
            deleteProjectProblems.Prepare(db, "DELETE FROM problems WHERE asset_id = '';") &&
            insertBlob.Prepare(db, "INSERT OR IGNORE INTO blobs(digest, size) VALUES(?, ?);") &&
            insertAsset.Prepare(
                db,
                "INSERT INTO assets(id, type, schema, path, disk_path, name, slug, file_hash, revision, "
                "read_only) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?);") &&
            insertRef.Prepare(
                db,
                "INSERT INTO refs(from_id, from_object, field_path, to_id, kind, path_hint) "
                "VALUES(?, ?, ?, ?, ?, ?);") &&
            insertTag.Prepare(
                db,
                "INSERT OR IGNORE INTO tags(asset_id, tag) VALUES(?, ?);") &&
            insertName.Prepare(
                db,
                "INSERT INTO names(rowid, asset_id, name, path) VALUES(?, ?, ?, ?);") &&
            insertBlobOwner.Prepare(
                db,
                "INSERT OR IGNORE INTO blob_owners(digest, asset_id) VALUES(?, ?);") &&
            insertPrototype.Prepare(
                db,
                "INSERT INTO prototypes(asset_id, prototype_id) VALUES(?, ?);");

        if (!prepared)
        {
            batchResult = IndexResult
            {
                .Status = IndexStatus::SqlError,
                .Message = "Failed to prepare batch index statements: " + SqliteErrorMessage(db),
            };
        }

        auto deleteRowsForAsset = [this,
                                   &selectAssetRowId,
                                   &deleteAssets,
                                   &deleteRefs,
                                   &deleteTags,
                                   &deleteNames,
                                   &deleteBlobOwners,
                                   &deletePrototypes,
                                   &deleteProblems](const std::string& id_text) -> IndexResult
        {
            sqlite3_int64 existingRowId = -1;

            {
                StatementRunGuard runGuard{ selectAssetRowId };

                if (!BindText(selectAssetRowId.Get(), 1, id_text))
                {
                    return IndexResult
                    {
                        .Status = IndexStatus::SqlError,
                        .Message = "Failed to bind asset rowid lookup: " + SqliteErrorMessage(db),
                    };
                }

                if (sqlite3_step(selectAssetRowId.Get()) == SQLITE_ROW)
                {
                    existingRowId = sqlite3_column_int64(selectAssetRowId.Get(), 0);
                }
            }

            if (existingRowId >= 0)
            {
                StatementRunGuard runGuard{ deleteNames };

                if (sqlite3_bind_int64(deleteNames.Get(), 1, existingRowId) != SQLITE_OK ||
                    sqlite3_step(deleteNames.Get()) != SQLITE_DONE)
                {
                    return IndexResult
                    {
                        .Status = IndexStatus::SqlError,
                        .Message = "Failed to delete FTS5 name row by rowid: " + SqliteErrorMessage(db),
                    };
                }
            }

            Statement* const deleteStmts[] = {
                &deleteAssets,
                &deleteRefs,
                &deleteTags,
                &deleteBlobOwners,
                &deletePrototypes,
                &deleteProblems,
            };

            for (Statement* stmt : deleteStmts)
            {
                StatementRunGuard runGuard{ *stmt };

                if (!BindText(stmt->Get(), 1, id_text) || sqlite3_step(stmt->Get()) != SQLITE_DONE)
                {
                    return IndexResult
                    {
                        .Status = IndexStatus::SqlError,
                        .Message = "Failed to delete asset rows: " + SqliteErrorMessage(db),
                    };
                }
            }

            return IndexResult{ .Status = IndexStatus::Ok, .Message = {} };
        };

        if (batchResult.Succeeded())
        {
            StatementRunGuard runGuard{ deleteProjectProblems };

            if (sqlite3_step(deleteProjectProblems.Get()) != SQLITE_DONE)
            {
                batchResult = IndexResult
                {
                    .Status = IndexStatus::SqlError,
                    .Message = "Failed to delete project-wide problem rows: " + SqliteErrorMessage(db),
                };
            }
        }

        if (batchResult.Succeeded())
        {
            for (const AssetId& id : deleted_ids)
            {
                if (!id.IsValid())
                {
                    continue;
                }

                const std::string idText = id.ToUuidString();
                batchResult = deleteRowsForAsset(idText);

                if (!batchResult.Succeeded())
                {
                    break;
                }
            }
        }

        if (batchResult.Succeeded())
        {
            for (const IndexedAssetUpdate& update : updates)
            {
                const AssetHeader& header = update.Header;

                if (!header.Id.IsValid())
                {
                    continue;
                }

                const std::string idText = header.Id.ToUuidString();
                batchResult = deleteRowsForAsset(idText);

                if (!batchResult.Succeeded())
                {
                    break;
                }

                {
                    StatementRunGuard runGuard{ insertAsset };

                    if (!BindText(insertAsset.Get(), 1, idText) ||
                        !BindText(insertAsset.Get(), 2, header.Type) ||
                        sqlite3_bind_int(insertAsset.Get(), 3, header.SchemaVersion) != SQLITE_OK ||
                        !BindText(insertAsset.Get(), 4, update.LogicalPath) ||
                        !BindText(insertAsset.Get(), 5, update.DiskPath) ||
                        !BindText(insertAsset.Get(), 6, header.Name) ||
                        !BindText(insertAsset.Get(), 7, update.Slug) ||
                        !BindText(insertAsset.Get(), 8, update.FileHash) ||
                        sqlite3_bind_int64(insertAsset.Get(), 9, static_cast<sqlite3_int64>(update.Revision)) !=
                            SQLITE_OK ||
                        sqlite3_bind_int(insertAsset.Get(), 10, update.ReadOnly ? 1 : 0) != SQLITE_OK ||
                        sqlite3_step(insertAsset.Get()) != SQLITE_DONE)
                    {
                        batchResult = IndexResult
                        {
                            .Status = IndexStatus::SqlError,
                            .Message = "Failed to insert asset row: " + SqliteErrorMessage(db),
                        };
                        break;
                    }
                }

                const sqlite3_int64 assetRowId = sqlite3_last_insert_rowid(db);

                {
                    StatementRunGuard runGuard{ insertName };

                    if (sqlite3_bind_int64(insertName.Get(), 1, assetRowId) != SQLITE_OK ||
                        !BindText(insertName.Get(), 2, idText) ||
                        !BindText(insertName.Get(), 3, header.Name) ||
                        !BindText(insertName.Get(), 4, update.LogicalPath) ||
                        sqlite3_step(insertName.Get()) != SQLITE_DONE)
                    {
                        batchResult = IndexResult
                        {
                            .Status = IndexStatus::SqlError,
                            .Message = "Failed to insert FTS5 name row: " + SqliteErrorMessage(db),
                        };
                        break;
                    }
                }

                for (const std::string& tag : header.Tags)
                {
                    StatementRunGuard runGuard{ insertTag };

                    if (!BindText(insertTag.Get(), 1, idText) ||
                        !BindText(insertTag.Get(), 2, tag) ||
                        sqlite3_step(insertTag.Get()) != SQLITE_DONE)
                    {
                        batchResult = IndexResult
                        {
                            .Status = IndexStatus::SqlError,
                            .Message = "Failed to insert tag row: " + SqliteErrorMessage(db),
                        };
                        break;
                    }
                }

                if (!batchResult.Succeeded())
                {
                    break;
                }

                if (header.Prototype.has_value() && header.Prototype->IsValid())
                {
                    const std::string protoText = header.Prototype->ToUuidString();
                    StatementRunGuard runGuard{ insertPrototype };

                    if (!BindText(insertPrototype.Get(), 1, idText) ||
                        !BindText(insertPrototype.Get(), 2, protoText) ||
                        sqlite3_step(insertPrototype.Get()) != SQLITE_DONE)
                    {
                        batchResult = IndexResult
                        {
                            .Status = IndexStatus::SqlError,
                            .Message = "Failed to insert prototype row: " + SqliteErrorMessage(db),
                        };
                        break;
                    }
                }

                for (const AssetRefRecord& ref : update.Refs)
                {
                    if (!ref.TargetId.IsValid())
                    {
                        continue;
                    }

                    const std::string targetText = ref.TargetId.ToUuidString();
                    const std::string_view kindText = ref.IsLink ? "link" : "ref";
                    StatementRunGuard runGuard{ insertRef };

                    if (!BindText(insertRef.Get(), 1, idText) ||
                        sqlite3_bind_int64(insertRef.Get(), 2, static_cast<sqlite3_int64>(ref.TargetObject.Value)) !=
                            SQLITE_OK ||
                        !BindText(insertRef.Get(), 3, ref.FieldPath) ||
                        !BindText(insertRef.Get(), 4, targetText) ||
                        !BindText(insertRef.Get(), 5, kindText) ||
                        !BindText(insertRef.Get(), 6, ref.PathHint) ||
                        sqlite3_step(insertRef.Get()) != SQLITE_DONE)
                    {
                        batchResult = IndexResult
                        {
                            .Status = IndexStatus::SqlError,
                            .Message = "Failed to insert ref row: " + SqliteErrorMessage(db),
                        };
                        break;
                    }
                }

                if (!batchResult.Succeeded())
                {
                    break;
                }

                for (const BlobRef& blob : update.Blobs)
                {
                    if (!blob.Digest.IsValid())
                    {
                        continue;
                    }

                    const std::string digestText = blob.Digest.ToHex();
                    {
                        StatementRunGuard runGuard{ insertBlob };

                        if (!BindText(insertBlob.Get(), 1, digestText) ||
                            sqlite3_bind_int64(insertBlob.Get(), 2, static_cast<sqlite3_int64>(blob.SizeBytes)) !=
                                SQLITE_OK ||
                            sqlite3_step(insertBlob.Get()) != SQLITE_DONE)
                        {
                            batchResult = IndexResult
                            {
                                .Status = IndexStatus::SqlError,
                                .Message = "Failed to insert blob row: " + SqliteErrorMessage(db),
                            };
                            break;
                        }
                    }

                    {
                        StatementRunGuard runGuard{ insertBlobOwner };

                        if (!BindText(insertBlobOwner.Get(), 1, digestText) ||
                            !BindText(insertBlobOwner.Get(), 2, idText) ||
                            sqlite3_step(insertBlobOwner.Get()) != SQLITE_DONE)
                        {
                            batchResult = IndexResult
                            {
                                .Status = IndexStatus::SqlError,
                                .Message = "Failed to insert blob_owners row: " + SqliteErrorMessage(db),
                            };
                            break;
                        }
                    }
                }

                if (!batchResult.Succeeded())
                {
                    break;
                }
            }
        }

        // Explicitly finalize every statement strictly before COMMIT or ROLLBACK.
        selectAssetRowId.Finalize();
        deleteAssets.Finalize();
        deleteRefs.Finalize();
        deleteTags.Finalize();
        deleteNames.Finalize();
        deleteBlobOwners.Finalize();
        deletePrototypes.Finalize();
        deleteProblems.Finalize();
        deleteProjectProblems.Finalize();
        insertBlob.Finalize();
        insertAsset.Finalize();
        insertRef.Finalize();
        insertTag.Finalize();
        insertName.Finalize();
        insertBlobOwner.Finalize();
        insertPrototype.Finalize();
    }

    if (!batchResult.Succeeded())
    {
        (void)ExecSql(db, "ROLLBACK;");
        assert(sqlite3_get_autocommit(db) != 0);
        assert(!HasBusyStatements());
        return batchResult;
    }

    const IndexResult commitResult = ExecSql(db, "COMMIT;");

    if (!commitResult.Succeeded())
    {
        (void)ExecSql(db, "ROLLBACK;");
        assert(sqlite3_get_autocommit(db) != 0);
        assert(!HasBusyStatements());
        return commitResult;
    }

    assert(sqlite3_get_autocommit(db) != 0);
    assert(!HasBusyStatements());
    return commitResult;
}

namespace
{
    IndexResult PopulateIndexTables(sqlite3* db,
                                    const BlobStore& blob_store,
                                    std::span<const BlobDigest> blob_digests,
                                    std::span<const ProjectAssetEntry> entries,
                                    std::span<const AssetFileMeta> metas,
                                    const foundation::DenseHashMap<AssetId, int32_t, AssetIdHasher>& id_counts,
                                    std::span<const IndexedProblem> pending_problems)
    {
        Statement insertBlob;
        Statement insertAsset;
        Statement insertRef;
        Statement insertTag;
        Statement insertName;
        Statement insertBlobOwner;
        Statement insertPrototype;
        Statement insertProblem;

        const bool prepared =
            insertBlob.Prepare(db, "INSERT INTO blobs(digest, size) VALUES(?, ?);") &&
            insertAsset.Prepare(
                db,
                "INSERT INTO assets(id, type, schema, path, disk_path, name, slug, file_hash, revision, "
                "read_only) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?);") &&
            insertRef.Prepare(
                db,
                "INSERT INTO refs(from_id, from_object, field_path, to_id, kind, path_hint) "
                "VALUES(?, ?, ?, ?, ?, ?);") &&
            insertTag.Prepare(
                db,
                "INSERT OR IGNORE INTO tags(asset_id, tag) VALUES(?, ?);") &&
            insertName.Prepare(
                db,
                "INSERT INTO names(rowid, asset_id, name, path) VALUES(?, ?, ?, ?);") &&
            insertBlobOwner.Prepare(
                db,
                "INSERT OR IGNORE INTO blob_owners(digest, asset_id) VALUES(?, ?);") &&
            insertPrototype.Prepare(
                db,
                "INSERT INTO prototypes(asset_id, prototype_id) VALUES(?, ?);") &&
            insertProblem.Prepare(
                db,
                "INSERT INTO problems(asset_id, disk_path, severity, code, field_path, message) "
                "VALUES(?, ?, ?, ?, ?, ?);");

        if (!prepared)
        {
            return IndexResult
            {
                .Status = IndexStatus::SqlError,
                .Message = "Failed to prepare index insert statements: " + SqliteErrorMessage(db),
            };
        }

        for (const BlobDigest& digest : blob_digests)
        {
            std::error_code sizeEc;
            const uintmax_t sizeBytes = std::filesystem::file_size(blob_store.PathOf(digest), sizeEc);

            if (sizeEc)
            {
                continue;
            }

            const std::string hex = digest.ToHex();
            insertBlob.Reset();

            if (!BindText(insertBlob.Get(), 1, hex) ||
                sqlite3_bind_int64(insertBlob.Get(), 2, static_cast<sqlite3_int64>(sizeBytes)) != SQLITE_OK ||
                sqlite3_step(insertBlob.Get()) != SQLITE_DONE)
            {
                return IndexResult
                {
                    .Status = IndexStatus::SqlError,
                    .Message = "Failed to insert blob row: " + SqliteErrorMessage(db),
                };
            }
        }

        for (size_t index = 0; index < entries.size(); ++index)
        {
            const ProjectAssetEntry& entry = entries[index];
            const AssetFileMeta& meta = metas[index];
            const AssetHeader& header = entry.Document.Header;

            // Skip duplicated AssetIds so neither copy silently wins in the assets table.
            if (id_counts.at(header.Id) > 1)
            {
                continue;
            }

            const std::string idText = header.Id.ToUuidString();

            insertAsset.Reset();

            if (!BindText(insertAsset.Get(), 1, idText) ||
                !BindText(insertAsset.Get(), 2, header.Type) ||
                sqlite3_bind_int(insertAsset.Get(), 3, header.SchemaVersion) != SQLITE_OK ||
                !BindText(insertAsset.Get(), 4, entry.LogicalPath) ||
                !BindText(insertAsset.Get(), 5, entry.DiskPath) ||
                !BindText(insertAsset.Get(), 6, header.Name) ||
                !BindText(insertAsset.Get(), 7, meta.Slug) ||
                !BindText(insertAsset.Get(), 8, meta.FileHash) ||
                sqlite3_bind_int64(insertAsset.Get(), 9, 0) != SQLITE_OK ||
                sqlite3_bind_int(insertAsset.Get(), 10, meta.ReadOnly ? 1 : 0) != SQLITE_OK ||
                sqlite3_step(insertAsset.Get()) != SQLITE_DONE)
            {
                return IndexResult
                {
                    .Status = IndexStatus::SqlError,
                    .Message = "Failed to insert asset row: " + SqliteErrorMessage(db),
                };
            }

            const sqlite3_int64 assetRowId = sqlite3_last_insert_rowid(db);
            insertName.Reset();

            if (sqlite3_bind_int64(insertName.Get(), 1, assetRowId) != SQLITE_OK ||
                !BindText(insertName.Get(), 2, idText) ||
                !BindText(insertName.Get(), 3, header.Name) ||
                !BindText(insertName.Get(), 4, entry.LogicalPath) ||
                sqlite3_step(insertName.Get()) != SQLITE_DONE)
            {
                return IndexResult
                {
                    .Status = IndexStatus::SqlError,
                    .Message = "Failed to insert FTS5 name row: " + SqliteErrorMessage(db),
                };
            }

            for (const std::string& tag : header.Tags)
            {
                insertTag.Reset();

                if (!BindText(insertTag.Get(), 1, idText) ||
                    !BindText(insertTag.Get(), 2, tag) ||
                    sqlite3_step(insertTag.Get()) != SQLITE_DONE)
                {
                    return IndexResult
                    {
                        .Status = IndexStatus::SqlError,
                        .Message = "Failed to insert tag row: " + SqliteErrorMessage(db),
                    };
                }
            }

            if (header.Prototype.has_value() && header.Prototype->IsValid())
            {
                const std::string protoText = header.Prototype->ToUuidString();
                insertPrototype.Reset();

                if (!BindText(insertPrototype.Get(), 1, idText) ||
                    !BindText(insertPrototype.Get(), 2, protoText) ||
                    sqlite3_step(insertPrototype.Get()) != SQLITE_DONE)
                {
                    return IndexResult
                    {
                        .Status = IndexStatus::SqlError,
                        .Message = "Failed to insert prototype row: " + SqliteErrorMessage(db),
                    };
                }
            }

            for (const AssetRefRecord& ref : entry.Refs)
            {
                if (!ref.TargetId.IsValid())
                {
                    continue;
                }

                const std::string targetText = ref.TargetId.ToUuidString();
                const std::string_view kindText = ref.IsLink ? "link" : "ref";

                insertRef.Reset();

                if (!BindText(insertRef.Get(), 1, idText) ||
                    sqlite3_bind_int64(insertRef.Get(), 2, static_cast<sqlite3_int64>(ref.TargetObject.Value)) !=
                        SQLITE_OK ||
                    !BindText(insertRef.Get(), 3, ref.FieldPath) ||
                    !BindText(insertRef.Get(), 4, targetText) ||
                    !BindText(insertRef.Get(), 5, kindText) ||
                    !BindText(insertRef.Get(), 6, ref.PathHint) ||
                    sqlite3_step(insertRef.Get()) != SQLITE_DONE)
                {
                    return IndexResult
                    {
                        .Status = IndexStatus::SqlError,
                        .Message = "Failed to insert ref row: " + SqliteErrorMessage(db),
                    };
                }
            }

            for (const BlobRef& blob : entry.Blobs)
            {
                if (!blob.Digest.IsValid())
                {
                    continue;
                }

                const std::string digestText = blob.Digest.ToHex();
                insertBlobOwner.Reset();

                if (!BindText(insertBlobOwner.Get(), 1, digestText) ||
                    !BindText(insertBlobOwner.Get(), 2, idText) ||
                    sqlite3_step(insertBlobOwner.Get()) != SQLITE_DONE)
                {
                    return IndexResult
                    {
                        .Status = IndexStatus::SqlError,
                        .Message = "Failed to insert blob_owners row: " + SqliteErrorMessage(db),
                    };
                }
            }
        }

        for (const IndexedProblem& problem : pending_problems)
        {
            const IndexResult insertResult = InsertProblem(
                insertProblem,
                problem.Id,
                problem.DiskPath,
                problem.Severity,
                problem.Code,
                problem.FieldPath,
                problem.Message);

            if (!insertResult.Succeeded())
            {
                return insertResult;
            }
        }

        return IndexResult{ .Status = IndexStatus::Ok, .Message = {} };
    }
} // namespace

std::optional<IndexedAsset> AssetIndex::FindById(const AssetId& id) const
{
    if (db == nullptr || !id.IsValid())
    {
        return std::nullopt;
    }

    const DebugReadCheckGuard checkGuard{ db };
    Statement stmt;

    if (!stmt.Prepare(
            db,
            "SELECT id, type, schema, path, disk_path, name, slug, file_hash, revision, read_only "
            "FROM assets WHERE id = ?;"))
    {
        return std::nullopt;
    }

    const std::string idText = id.ToUuidString();

    if (!BindText(stmt.Get(), 1, idText))
    {
        return std::nullopt;
    }

    if (sqlite3_step(stmt.Get()) != SQLITE_ROW)
    {
        return std::nullopt;
    }

    return ReadIndexedAssetRow(stmt.Get());
}

std::vector<IndexedAsset> AssetIndex::ListAllAssets() const
{
    std::vector<IndexedAsset> assets;

    if (db == nullptr)
    {
        return assets;
    }

    const DebugReadCheckGuard checkGuard{ db };
    Statement stmt;

    if (!stmt.Prepare(
            db,
            "SELECT id, type, schema, path, disk_path, name, slug, file_hash, revision, read_only "
            "FROM assets ORDER BY path, id;"))
    {
        return assets;
    }

    while (sqlite3_step(stmt.Get()) == SQLITE_ROW)
    {
        assets.push_back(ReadIndexedAssetRow(stmt.Get()));
    }

    return assets;
}

std::vector<IndexedAsset> AssetIndex::Search(std::string_view text_query,
                                             std::span<const std::string_view> required_tags) const
{
    std::vector<IndexedAsset> results;

    if (db == nullptr)
    {
        return results;
    }

    const bool hasText = !text_query.empty();
    const bool useFts = hasText && text_query.size() >= 3;

    std::string sql =
        "SELECT a.id, a.type, a.schema, a.path, a.disk_path, a.name, a.slug, a.file_hash, "
        "a.revision, a.read_only FROM assets a";

    if (useFts)
    {
        sql.append(" JOIN names n ON n.rowid = a.rowid WHERE names MATCH ?");
    }
    else if (hasText)
    {
        sql.append(" WHERE (LOWER(a.name) LIKE LOWER(?) ESCAPE '\\' OR LOWER(a.path) LIKE LOWER(?) ESCAPE '\\')");
    }
    else
    {
        sql.append(" WHERE 1 = 1");
    }

    for (size_t index = 0; index < required_tags.size(); ++index)
    {
        sql.append(" AND EXISTS (SELECT 1 FROM tags t WHERE t.asset_id = a.id AND t.tag = ?)");
    }

    sql.append(" ORDER BY a.path, a.id;");

    const DebugReadCheckGuard checkGuard{ db };
    Statement stmt;

    if (!stmt.Prepare(db, sql))
    {
        return results;
    }

    int32_t paramIndex = 1;
    std::string queryText;

    if (useFts)
    {
        queryText = EscapeFts5Phrase(text_query);

        if (!BindText(stmt.Get(), paramIndex++, queryText))
        {
            return results;
        }
    }
    else if (hasText)
    {
        queryText = "%" + EscapeLikePattern(text_query) + "%";

        if (!BindText(stmt.Get(), paramIndex++, queryText) ||
            !BindText(stmt.Get(), paramIndex++, queryText))
        {
            return results;
        }
    }

    for (const std::string_view tag : required_tags)
    {
        if (!BindText(stmt.Get(), paramIndex++, tag))
        {
            return results;
        }
    }

    while (sqlite3_step(stmt.Get()) == SQLITE_ROW)
    {
        results.push_back(ReadIndexedAssetRow(stmt.Get()));
    }

    return results;
}

std::vector<IndexedDependency> AssetIndex::WhatUses(const AssetId& target, bool include_links) const
{
    return QueryDependencies(db, target, true, include_links);
}

std::vector<IndexedDependency> AssetIndex::WhatNeeds(const AssetId& source, bool include_links) const
{
    return QueryDependencies(db, source, false, include_links);
}

std::vector<BlobRef> AssetIndex::OrphanBlobs() const
{
    std::vector<BlobRef> orphans;

    if (db == nullptr)
    {
        return orphans;
    }

    const DebugReadCheckGuard checkGuard{ db };
    Statement stmt;

    if (!stmt.Prepare(
            db,
            "SELECT b.digest, b.size FROM blobs b "
            "WHERE NOT EXISTS (SELECT 1 FROM blob_owners bo WHERE bo.digest = b.digest) "
            "ORDER BY b.digest;"))
    {
        return orphans;
    }

    while (sqlite3_step(stmt.Get()) == SQLITE_ROW)
    {
        const std::string digestText = ColumnText(stmt.Get(), 0);
        const std::optional<BlobDigest> digest = ParseBlobDigest(digestText);

        if (!digest.has_value())
        {
            continue;
        }

        orphans.push_back(BlobRef
        {
            .Digest = *digest,
            .SizeBytes = static_cast<int64_t>(sqlite3_column_int64(stmt.Get(), 1)),
        });
    }

    return orphans;
}

std::vector<IndexedProblem> AssetIndex::Problems() const
{
    std::vector<IndexedProblem> problems;

    if (db == nullptr)
    {
        return problems;
    }

    const DebugReadCheckGuard checkGuard{ db };
    Statement stmt;

    if (!stmt.Prepare(
            db,
            "SELECT asset_id, disk_path, severity, code, field_path, message "
            "FROM problems ORDER BY disk_path, field_path, code, message;"))
    {
        return problems;
    }

    while (sqlite3_step(stmt.Get()) == SQLITE_ROW)
    {
        const std::string idText = ColumnText(stmt.Get(), 0);
        const std::optional<AssetId> parsedId = ParseAssetId(idText);

        problems.push_back(IndexedProblem
        {
            .Id = parsedId.has_value() ? *parsedId : AssetId{},
            .DiskPath = ColumnText(stmt.Get(), 1),
            .Severity = StringToSeverity(ColumnText(stmt.Get(), 2)),
            .Code = ColumnText(stmt.Get(), 3),
            .FieldPath = ColumnText(stmt.Get(), 4),
            .Message = ColumnText(stmt.Get(), 5),
        });
    }

    return problems;
}

std::vector<std::string> AssetIndex::TagsOf(const AssetId& id) const
{
    std::vector<std::string> tags;

    if (db == nullptr || !id.IsValid())
    {
        return tags;
    }

    const DebugReadCheckGuard checkGuard{ db };
    Statement stmt;

    if (!stmt.Prepare(db, "SELECT tag FROM tags WHERE asset_id = ? ORDER BY tag;"))
    {
        return tags;
    }

    const std::string idText = id.ToUuidString();

    if (!BindText(stmt.Get(), 1, idText))
    {
        return tags;
    }

    while (sqlite3_step(stmt.Get()) == SQLITE_ROW)
    {
        tags.push_back(ColumnText(stmt.Get(), 0));
    }

    return tags;
}

namespace
{
    Statement::~Statement() noexcept
    {
        if (stmt != nullptr)
        {
            sqlite3_finalize(stmt);
            stmt = nullptr;
        }
    }

    Statement::Statement(Statement&& other) noexcept :
        stmt{ other.stmt }
    {
        other.stmt = nullptr;
    }

    Statement& Statement::operator=(Statement&& other) noexcept
    {
        if (this != &other)
        {
            if (stmt != nullptr)
            {
                sqlite3_finalize(stmt);
            }

            stmt = other.stmt;
            other.stmt = nullptr;
        }

        return *this;
    }

    bool Statement::Prepare(sqlite3* db, std::string_view sql) noexcept
    {
        if (stmt != nullptr)
        {
            sqlite3_finalize(stmt);
            stmt = nullptr;
        }

        const int32_t rc = sqlite3_prepare_v2(
            db,
            sql.data(),
            static_cast<int32_t>(sql.size()),
            &stmt,
            nullptr);

        return rc == SQLITE_OK && stmt != nullptr;
    }

    sqlite3_stmt* Statement::Get() const noexcept
    {
        return stmt;
    }

    void Statement::Reset() noexcept
    {
        if (stmt != nullptr)
        {
            sqlite3_reset(stmt);
            sqlite3_clear_bindings(stmt);
        }
    }

    void Statement::Finalize() noexcept
    {
        if (stmt != nullptr)
        {
            sqlite3_finalize(stmt);
            stmt = nullptr;
        }
    }

    IndexResult ExecSql(sqlite3* db, const char* sql)
    {
        char* errorText = nullptr;
        const int32_t retCode = sqlite3_exec(db, sql, nullptr, nullptr, &errorText);

        if (retCode != SQLITE_OK)
        {
            std::string message = errorText != nullptr ? std::string{ errorText } : SqliteErrorMessage(db);

            if (errorText != nullptr)
            {
                sqlite3_free(errorText);
            }

            return IndexResult
            {
                .Status = IndexStatus::SqlError,
                .Message = std::move(message),
            };
        }

        return IndexResult{ .Status = IndexStatus::Ok, .Message = {} };
    }

    IndexResult DropSchema(sqlite3* db)
    {
        return ExecSql(
            db,
            "DROP TABLE IF EXISTS problems;"
            "DROP TABLE IF EXISTS prototypes;"
            "DROP TABLE IF EXISTS blob_owners;"
            "DROP TABLE IF EXISTS blobs;"
            "DROP TABLE IF EXISTS names;"
            "DROP TABLE IF EXISTS tags;"
            "DROP TABLE IF EXISTS refs;"
            "DROP TABLE IF EXISTS assets;");
    }

    IndexResult CreateSchema(sqlite3* db)
    {
        return ExecSql(
            db,
            "CREATE TABLE IF NOT EXISTS assets("
            "    id TEXT PRIMARY KEY,"
            "    type TEXT NOT NULL,"
            "    schema INTEGER NOT NULL,"
            "    path TEXT NOT NULL,"
            "    disk_path TEXT NOT NULL,"
            "    name TEXT NOT NULL,"
            "    slug TEXT NOT NULL,"
            "    file_hash TEXT NOT NULL,"
            "    revision INTEGER NOT NULL,"
            "    read_only INTEGER NOT NULL"
            ");"
            "CREATE TABLE IF NOT EXISTS refs("
            "    from_id TEXT NOT NULL,"
            "    from_object INTEGER NOT NULL,"
            "    field_path TEXT NOT NULL,"
            "    to_id TEXT NOT NULL,"
            "    kind TEXT NOT NULL,"
            "    path_hint TEXT NOT NULL"
            ");"
            "CREATE INDEX IF NOT EXISTS idx_refs_from_id ON refs(from_id);"
            "CREATE INDEX IF NOT EXISTS idx_refs_to_id ON refs(to_id);"
            "CREATE TABLE IF NOT EXISTS tags("
            "    asset_id TEXT NOT NULL,"
            "    tag TEXT NOT NULL,"
            "    PRIMARY KEY(asset_id, tag)"
            ");"
            "CREATE INDEX IF NOT EXISTS idx_tags_tag ON tags(tag);"
            "CREATE VIRTUAL TABLE IF NOT EXISTS names USING fts5("
            "    asset_id UNINDEXED,"
            "    name,"
            "    path,"
            "    tokenize='trigram'"
            ");"
            "CREATE TABLE IF NOT EXISTS blobs("
            "    digest TEXT PRIMARY KEY,"
            "    size INTEGER NOT NULL"
            ");"
            "CREATE TABLE IF NOT EXISTS blob_owners("
            "    digest TEXT NOT NULL,"
            "    asset_id TEXT NOT NULL,"
            "    PRIMARY KEY(digest, asset_id)"
            ");"
            "CREATE TABLE IF NOT EXISTS prototypes("
            "    asset_id TEXT PRIMARY KEY,"
            "    prototype_id TEXT NOT NULL"
            ");"
            "CREATE TABLE IF NOT EXISTS problems("
            "    id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "    asset_id TEXT NOT NULL,"
            "    disk_path TEXT NOT NULL,"
            "    severity TEXT NOT NULL,"
            "    code TEXT NOT NULL,"
            "    field_path TEXT NOT NULL,"
            "    message TEXT NOT NULL"
            ");");
    }

    std::string SqliteErrorMessage(sqlite3* db)
    {
        const char* message = sqlite3_errmsg(db);
        return message != nullptr ? std::string{ message } : std::string{};
    }

    std::string ColumnText(sqlite3_stmt* stmt, int32_t column)
    {
        const unsigned char* text = sqlite3_column_text(stmt, column);
        const int32_t length = sqlite3_column_bytes(stmt, column);

        if (text == nullptr || length <= 0)
        {
            return {};
        }

        return std::string{ reinterpret_cast<const char*>(text), static_cast<size_t>(length) };
    }

    std::string SeverityToString(DiagnosticSeverity severity)
    {
        switch (severity)
        {
        case DiagnosticSeverity::Warning:
            return "Warning";
        case DiagnosticSeverity::Error:
            return "Error";
        case DiagnosticSeverity::Invalid:
            return "Invalid";
        }

        return "Invalid";
    }

    DiagnosticSeverity StringToSeverity(std::string_view text) noexcept
    {
        if (text == "Warning")
        {
            return DiagnosticSeverity::Warning;
        }

        if (text == "Error")
        {
            return DiagnosticSeverity::Error;
        }

        return DiagnosticSeverity::Invalid;
    }

    bool BindText(sqlite3_stmt* stmt, int32_t index, std::string_view text) noexcept
    {
        const char* data = text.empty() ? "" : text.data();
        return sqlite3_bind_text(stmt, index, data, static_cast<int32_t>(text.size()), SQLITE_TRANSIENT) ==
               SQLITE_OK;
    }

    bool IsHexString(std::string_view text) noexcept
    {
        for (const char ch : text)
        {
            const bool isDigit = ch >= '0' && ch <= '9';
            const bool isLower = ch >= 'a' && ch <= 'f';
            const bool isUpper = ch >= 'A' && ch <= 'F';

            if (!isDigit && !isLower && !isUpper)
            {
                return false;
            }
        }

        return !text.empty();
    }

    bool EndsWithVyJson(std::string_view path) noexcept
    {
        constexpr std::string_view k_Suffix = ".vy.json";
        return path.size() > k_Suffix.size() && path.ends_with(k_Suffix);
    }

    std::string NormalizeSlashes(const std::filesystem::path& path)
    {
        std::string result = path.generic_string();
        return result;
    }

    ParsedAssetFilePath ComputeLogicalPathAndSlug(std::string_view relative_path)
    {
        std::string_view withoutExt = relative_path;

        if (EndsWithVyJson(withoutExt))
        {
            withoutExt.remove_suffix(8);
        }

        const size_t slashPos = withoutExt.rfind('/');
        const std::string_view dirPart = slashPos == std::string_view::npos ? std::string_view{}
                                                                            : withoutExt.substr(0, slashPos + 1);
        const std::string_view fileStem = slashPos == std::string_view::npos
                                              ? withoutExt
                                              : withoutExt.substr(slashPos + 1);

        // Strip ".<6hex>.<short_type>" when present so "foam-texture.3f9a1c.noise" becomes "foam-texture".
        std::string_view slug = fileStem;
        const size_t lastDot = fileStem.rfind('.');

        if (lastDot != std::string_view::npos && lastDot > 0)
        {
            const std::string_view beforeShortType = fileStem.substr(0, lastDot);
            const size_t secondLastDot = beforeShortType.rfind('.');

            if (secondLastDot != std::string_view::npos && secondLastDot > 0)
            {
                const std::string_view shortIdPart = beforeShortType.substr(secondLastDot + 1);

                if (shortIdPart.size() == 6 && IsHexString(shortIdPart))
                {
                    slug = beforeShortType.substr(0, secondLastDot);
                }
            }
        }

        std::string logicalPath;
        logicalPath.reserve(dirPart.size() + slug.size());
        logicalPath.append(dirPart);
        logicalPath.append(slug);

        return ParsedAssetFilePath
        {
            .LogicalPath = std::move(logicalPath),
            .Slug = std::string{ slug },
        };
    }

    std::vector<std::filesystem::path> CollectAssetFiles(const std::filesystem::path& assets_root)
    {
        std::vector<std::filesystem::path> files;
        std::error_code rootEc;

        if (!std::filesystem::is_directory(assets_root, rootEc) || rootEc)
        {
            return files;
        }

        const std::filesystem::recursive_directory_iterator endIter;
        std::error_code iterEc;

        for (std::filesystem::recursive_directory_iterator iter{ assets_root, iterEc };
             !iterEc && iter != endIter;
             iter.increment(iterEc))
        {
            std::error_code entryEc;

            if (!iter->is_regular_file(entryEc) || entryEc)
            {
                continue;
            }

            const std::string fileName = iter->path().filename().string();

            if (EndsWithVyJson(fileName))
            {
                files.push_back(iter->path());
            }
        }

        std::ranges::sort(files,
                          [](const std::filesystem::path& left, const std::filesystem::path& right)
                          {
                              return NormalizeSlashes(left) < NormalizeSlashes(right);
                          });

        return files;
    }

    std::string EscapeFts5Phrase(std::string_view text)
    {
        std::string escaped;
        escaped.reserve(text.size() + 2);
        escaped.push_back('"');

        for (const char ch : text)
        {
            if (ch == '"')
            {
                escaped.push_back('"');
            }

            escaped.push_back(ch);
        }

        escaped.push_back('"');
        return escaped;
    }

    std::string EscapeLikePattern(std::string_view text)
    {
        std::string escaped;
        escaped.reserve(text.size());

        for (const char ch : text)
        {
            if (ch == '%' || ch == '_' || ch == '\\')
            {
                escaped.push_back('\\');
            }

            escaped.push_back(ch);
        }

        return escaped;
    }

    IndexedAsset ReadIndexedAssetRow(sqlite3_stmt* stmt)
    {
        const std::string idText = ColumnText(stmt, 0);
        const std::optional<AssetId> parsedId = ParseAssetId(idText);

        return IndexedAsset
        {
            .Id = parsedId.has_value() ? *parsedId : AssetId{},
            .Type = ColumnText(stmt, 1),
            .SchemaVersion = sqlite3_column_int(stmt, 2),
            .Path = ColumnText(stmt, 3),
            .DiskPath = ColumnText(stmt, 4),
            .Name = ColumnText(stmt, 5),
            .Slug = ColumnText(stmt, 6),
            .FileHash = ColumnText(stmt, 7),
            .Revision = static_cast<int64_t>(sqlite3_column_int64(stmt, 8)),
            .ReadOnly = sqlite3_column_int(stmt, 9) != 0,
        };
    }

    std::vector<IndexedDependency> QueryDependencies(sqlite3* db,
                                                     const AssetId& start_id,
                                                     bool reverse_edges,
                                                     bool include_links)
    {
        std::vector<IndexedDependency> results;

        if (db == nullptr || !start_id.IsValid())
        {
            return results;
        }

        const std::string refFilter = include_links ? "" : " AND r.kind = 'ref'";
        std::string stepSql;

        if (reverse_edges)
        {
            stepSql =
                "SELECT r.from_id FROM refs r WHERE r.to_id = ?" + refFilter +
                " UNION "
                "SELECT p.asset_id FROM prototypes p WHERE p.prototype_id = ?;";
        }
        else
        {
            stepSql =
                "SELECT r.to_id FROM refs r WHERE r.from_id = ?" + refFilter +
                " UNION "
                "SELECT p.prototype_id FROM prototypes p WHERE p.asset_id = ?;";
        }

        const DebugReadCheckGuard checkGuard{ db };
        Statement stepStmt;
        Statement assetStmt;

        if (!stepStmt.Prepare(db, stepSql) ||
            !assetStmt.Prepare(db, "SELECT path, type FROM assets WHERE id = ?;"))
        {
            return results;
        }

        struct QueueNode
        {
            AssetId Id;
            int32_t Depth{ 0 };
        };

        foundation::DenseHashMap<AssetId, uint8_t, AssetIdHasher> visited;
        std::vector<QueueNode> queue;
        visited.emplace(start_id, static_cast<uint8_t>(1));
        queue.push_back(QueueNode{ .Id = start_id, .Depth = 0 });

        for (size_t head = 0; head < queue.size(); ++head)
        {
            const QueueNode current = queue[head];

            if (current.Depth >= k_MaxDependencyDepth)
            {
                continue;
            }

            const std::string currentText = current.Id.ToUuidString();
            StatementRunGuard runGuard{ stepStmt };

            if (!BindText(stepStmt.Get(), 1, currentText) ||
                !BindText(stepStmt.Get(), 2, currentText))
            {
                continue;
            }

            while (sqlite3_step(stepStmt.Get()) == SQLITE_ROW)
            {
                const std::string nextText = ColumnText(stepStmt.Get(), 0);
                const std::optional<AssetId> parsedId = ParseAssetId(nextText);

                if (!parsedId.has_value() || !parsedId->IsValid())
                {
                    continue;
                }

                if (visited.find(*parsedId) != visited.end())
                {
                    continue;
                }

                visited.emplace(*parsedId, static_cast<uint8_t>(1));
                const int32_t nextDepth = current.Depth + 1;
                queue.push_back(QueueNode{ .Id = *parsedId, .Depth = nextDepth });

                std::string path;
                std::string type;

                {
                    StatementRunGuard assetGuard{ assetStmt };

                    if (BindText(assetStmt.Get(), 1, nextText) &&
                        sqlite3_step(assetStmt.Get()) == SQLITE_ROW)
                    {
                        path = ColumnText(assetStmt.Get(), 0);
                        type = ColumnText(assetStmt.Get(), 1);
                    }
                }

                results.push_back(IndexedDependency
                {
                    .Id = *parsedId,
                    .Path = std::move(path),
                    .Type = std::move(type),
                    .Depth = nextDepth,
                });
            }
        }

        std::ranges::sort(results,
                          [](const IndexedDependency& left, const IndexedDependency& right)
                          {
                              if (left.Depth != right.Depth)
                              {
                                  return left.Depth < right.Depth;
                              }

                              if (left.Path != right.Path)
                              {
                                  return left.Path < right.Path;
                              }

                              return left.Id < right.Id;
                          });

        return results;
    }

    IndexResult InsertProblem(Statement& stmt,
                              const AssetId& asset_id,
                              std::string_view disk_path,
                              DiagnosticSeverity severity,
                              std::string_view code,
                              std::string_view field_path,
                              std::string_view message)
    {
        stmt.Reset();
        const std::string idText = asset_id.IsValid() ? asset_id.ToUuidString() : std::string{};
        const std::string severityText = SeverityToString(severity);

        if (!BindText(stmt.Get(), 1, idText) ||
            !BindText(stmt.Get(), 2, disk_path) ||
            !BindText(stmt.Get(), 3, severityText) ||
            !BindText(stmt.Get(), 4, code) ||
            !BindText(stmt.Get(), 5, field_path) ||
            !BindText(stmt.Get(), 6, message) ||
            sqlite3_step(stmt.Get()) != SQLITE_DONE)
        {
            return IndexResult
            {
                .Status = IndexStatus::SqlError,
                .Message = "Failed to insert problem row.",
            };
        }

        return IndexResult{ .Status = IndexStatus::Ok, .Message = {} };
    }
} // namespace
} // namespace vy
