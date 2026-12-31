#pragma once
#ifndef DIAMOND_DOGS_VERITY_FILE_WATCHER_HPP
#define DIAMOND_DOGS_VERITY_FILE_WATCHER_HPP
#include "containers/DenseHashMap.hpp"
#include "containers/SpscRing.hpp"
#include "io/DirectoryWatcher.hpp"
#include "verity/FileWriter.hpp"
#include "verity/VerityIds.hpp"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vy
{
/** @brief Describes a single externally added, edited, or deleted `*.vy.json` file. */
struct OutsideFileChange
{
    std::string RelativeDiskPath;
    std::string ExistingDiskPath;
    std::string FileText;
    BlobDigest FileHash{};
    std::optional<AssetId> KnownId;
    Revision LastWrittenRevision{};
    bool Deleted{ false };
    bool IsMove{ false };
    bool ContentChanged{ false };
    bool IsDuplicateConflict{ false };
};

using OutsideEditFn = void (*)(void* user_data,
                               std::string_view relative_disk_path,
                               std::string_view file_text,
                               const BlobDigest& file_hash,
                               std::optional<AssetId> known_id,
                               Revision last_written_revision);

using OutsideEditBatchFn = void (*)(void* user_data,
                                    std::span<const OutsideFileChange> changes,
                                    std::span<uint64_t> out_accepted_revisions);

/** @brief Watches an assets root for external `*.vy.json` edits while filtering out host writes via BLAKE3. */
class FileWatcher
{
public:
    FileWatcher(std::filesystem::path assets_root,
                OutsideEditFn callback,
                void* user_data);
    FileWatcher(std::filesystem::path assets_root,
                OutsideEditBatchFn batch_cb,
                void* user_data,
                int32_t quiet_window_ms);
    ~FileWatcher();

    FileWatcher(const FileWatcher&) = delete;
    FileWatcher& operator=(const FileWatcher&) = delete;

    /** @brief Seeds known (AssetId, DiskPath, Hash, Revision) from initial host load before Start(). */
    void SeedKnownFile(const AssetId& id,
                       std::string_view relative_disk_path,
                       const BlobDigest& hash,
                       Revision rev);

    /** @brief Thread-safe single-producer ack feed from FileWriter (pushes into internal SpscRing). */
    void NotifyHostWrite(const FileWrittenAck& ack) noexcept;

    /** @brief Starts the OS directory watcher thread. Idempotent. */
    void Start();

    /** @brief Stops the OS directory watcher thread immediately. Idempotent. */
    void Stop();

    /** @brief Runs an immediate hash-verified scan of assets_root. Safe before Start() or while running. */
    void ScanNow();

private:
    struct KnownFileInfo
    {
        std::string RelativeDiskPath;
        BlobDigest LastHash{};
        Revision LastRevision{};
        bool Deleted{ false };
        bool HasPendingWrite{ false };
        BlobDigest PendingHash{};
        Revision PendingRevision{};
    };

    static void onWatchEventStatic(void* user_data,
                                   foundation::io::DirectoryWatchEventKind kind,
                                   std::string_view relative_path);
    void onWatchEvent(foundation::io::DirectoryWatchEventKind kind,
                      std::string_view relative_path);
    void markDirty() noexcept;
    void handleIdleTick();
    void handleExplicitRescan();
    void drainAcks() noexcept;
    [[nodiscard]] bool isGitIndexLockPresent() const noexcept;
    void scanAllFiles();
    void inspectFile(const std::filesystem::path& full_path,
                     std::string_view relative_path,
                     std::span<const std::string> present_paths,
                     foundation::DenseHashMap<AssetId, std::string, AssetIdHasher>& seen_id_paths,
                     std::vector<OutsideFileChange>& out_batch);
    void emitBatch(std::span<const OutsideFileChange> batch);

    std::filesystem::path assetsRoot;
    std::filesystem::path gitIndexLockPath;
    OutsideEditFn callback{ nullptr };
    OutsideEditBatchFn batchCallback{ nullptr };
    void* userData{ nullptr };
    int32_t quietWindowMs{ 200 };
    bool pendingDirty{ false };
    std::chrono::steady_clock::time_point lastEventTime{};
    SpscRing<FileWrittenAck, 1024> ackRing;
    foundation::DenseHashMap<AssetId, KnownFileInfo, AssetIdHasher> knownById;
    std::atomic<uint64_t> requestedScanSeq{ 0 };
    std::atomic<uint64_t> completedScanSeq{ 0 };
    foundation::io::DirectoryWatcher watcher;
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_FILE_WATCHER_HPP
