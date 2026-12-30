#pragma once
#ifndef DIAMOND_DOGS_VERITY_HOST_HPP
#define DIAMOND_DOGS_VERITY_HOST_HPP
#include "verity/AssetIndex.hpp"
#include "verity/BlobStore.hpp"
#include "verity/Committer.hpp"
#include "verity/FileWatcher.hpp"
#include "verity/FileWriter.hpp"
#include "verity/HostLock.hpp"
#include "verity/IndexWriter.hpp"
#include "verity/SessionJournal.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace vy
{
/** @brief Configuration options for opening a VerityHost. */
struct HostOptions
{
    int32_t WriteDebounceMs{ 1000 };
    bool EnableFileWatcher{ true };
    bool EnableIndexWriter{ true };
    bool AllowReadOnlyFallback{ false };
};

/** @brief Result returned by VerityHost::Open. */
struct HostOpenResult
{
    VerityCode Code{ VerityCode::Invalid };
    bool ReadOnlyMode{ false };
    int32_t LoadedAssets{ 0 };
    int32_t ReplayedJournalEntries{ 0 };
    std::vector<VerityDiagnostic> Diagnostics;

    [[nodiscard]] constexpr bool Succeeded() const noexcept
    {
        return Code == VerityCode::Success;
    }
};

/** @brief Describes an external disk edit that conflicted with or failed to apply to the host state. */
struct OutsideEditConflict
{
    std::string DiskPath;
    AssetId Asset{};
    std::vector<StaleObject> StaleObjects;
    std::vector<VerityDiagnostic> Diagnostics;
};

using OutsideEditConflictFn = void (*)(void* user_data, const OutsideEditConflict& conflict);

/** @brief Coordinates host lock, crash-recovery session journal, Committer, debounced FileWriter,
 *  batched SQLite WAL IndexWriter, and external FileWatcher for a Verity project directory. */
class VerityHost
{
public:
    VerityHost() noexcept = default;
    ~VerityHost();

    VerityHost(const VerityHost&) = delete;
    VerityHost& operator=(const VerityHost&) = delete;
    VerityHost(VerityHost&&) = delete;
    VerityHost& operator=(VerityHost&&) = delete;

    /** @brief Opens the project at project_root, recovering any un-flushed session journal entries. */
    [[nodiscard]] HostOpenResult Open(const std::filesystem::path& project_root,
                                      const TypeRegistry& _registry,
                                      const HostOptions& options);

    /** @brief Stops watcher, committer, writers, truncates & closes journal, and releases the host lock. */
    void Close();

    /** @brief Returns the active Committer owned by this host. */
    [[nodiscard]] Committer& GetCommitter();

    /** @brief Pins and returns the latest committed snapshot for lock-free reading. */
    [[nodiscard]] SnapshotHandle ReadSnapshot() const noexcept;

    /** @brief Returns the project's content-addressed BlobStore. */
    [[nodiscard]] const BlobStore& Blobs() const noexcept;

    /** @brief Opens an independent SQLite WAL reader handle on `<project_root>/.vy/index.sqlite`. */
    [[nodiscard]] IndexResult OpenReadOnlyIndex(AssetIndex& out_index) const;

    /** @brief Flushes pending FileWriter and IndexWriter queues synchronously. */
    void FlushAll();

    /** @brief Triggers an immediate FileWatcher scan for external edits on disk. */
    void ScanOutsideEditsNow();

    /** @brief Registers an optional callback invoked when an external disk edit fails or conflicts. */
    void SetConflictCallback(OutsideEditConflictFn cb, void* user_data) noexcept;

    /** @brief Returns true when the host is currently open. */
    [[nodiscard]] bool IsOpen() const noexcept;

    /** @brief Returns true when opened in read-only fallback mode (lock held by another host). */
    [[nodiscard]] bool IsReadOnly() const noexcept;

    /** @brief Returns the completed batch count from IndexWriter, or 0 if disabled. */
    [[nodiscard]] int64_t IndexCompletedBatchCount() const noexcept;

    /** @brief Returns the total deduplicated items applied by IndexWriter, or 0 if disabled. */
    [[nodiscard]] int64_t IndexTotalItemsApplied() const noexcept;

private:
    static void onCommitStatic(void* user_data, const CommitNotification& notification);
    static void onFileWrittenStatic(void* user_data, const FileWrittenAck& ack);
    static void onOutsideEditStatic(void* user_data,
                                    std::string_view relative_disk_path,
                                    std::string_view file_text,
                                    const BlobDigest& file_hash,
                                    std::optional<AssetId> known_id,
                                    Revision last_written_revision);

    void handleCommit(const CommitNotification& notification);
    void handleFileWritten(const FileWrittenAck& ack);
    void handleOutsideEdit(std::string_view relative_disk_path,
                           std::string_view file_text,
                           const BlobDigest& file_hash,
                           std::optional<AssetId> known_id,
                           Revision last_written_revision);
    void notifyConflict(const OutsideEditConflict& conflict) const;

    std::filesystem::path projectRoot;
    std::filesystem::path assetsRoot;
    std::filesystem::path blobsRoot;
    std::filesystem::path vyDir;
    std::filesystem::path journalDir;
    std::filesystem::path indexPath;

    const TypeRegistry* registry{ nullptr };
    HostLock hostLock;
    std::unique_ptr<BlobStore> blobStore;
    SessionJournal journal;
    std::unique_ptr<Committer> committer;
    std::unique_ptr<FileWriter> fileWriter;
    std::unique_ptr<IndexWriter> indexWriter;
    std::unique_ptr<FileWatcher> fileWatcher;

    std::atomic<OutsideEditConflictFn> conflictCallback{ nullptr };
    std::atomic<void*> conflictUserData{ nullptr };
    bool isOpen{ false };
    bool readOnlyMode{ false };
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_HOST_HPP
