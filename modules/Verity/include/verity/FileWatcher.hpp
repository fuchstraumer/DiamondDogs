#pragma once
#ifndef DIAMOND_DOGS_VERITY_FILE_WATCHER_HPP
#define DIAMOND_DOGS_VERITY_FILE_WATCHER_HPP
#include "containers/DenseHashMap.hpp"
#include "containers/SpscRing.hpp"
#include "io/DirectoryWatcher.hpp"
#include "verity/FileWriter.hpp"
#include "verity/VerityIds.hpp"
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace vy
{
using OutsideEditFn = void (*)(void* user_data,
                               std::string_view relative_disk_path,
                               std::string_view file_text,
                               const BlobDigest& file_hash,
                               std::optional<AssetId> known_id,
                               Revision last_written_revision);

/** @brief Watches an assets root for external `*.vy.json` edits while filtering out host writes via BLAKE3. */
class FileWatcher
{
public:
    FileWatcher(std::filesystem::path assets_root,
                OutsideEditFn callback,
                void* user_data);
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
    };

    static void onWatchEventStatic(void* user_data,
                                   foundation::io::DirectoryWatchEventKind kind,
                                   std::string_view relative_path);
    void onWatchEvent(foundation::io::DirectoryWatchEventKind kind,
                      std::string_view relative_path);
    void handleFileChanged(std::string_view relative_path);
    void drainAndScan(bool force_scan);
    void drainAcks() noexcept;
    void scanAllFiles();
    void inspectFile(const std::filesystem::path& full_path, std::string_view relative_path);

    std::filesystem::path assetsRoot;
    OutsideEditFn callback{ nullptr };
    void* userData{ nullptr };
    SpscRing<FileWrittenAck, 4096> ackRing;
    foundation::DenseHashMap<AssetId, KnownFileInfo, AssetIdHasher> knownById;
    std::atomic<uint64_t> requestedScanSeq{ 0 };
    std::atomic<uint64_t> completedScanSeq{ 0 };
    foundation::io::DirectoryWatcher watcher;
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_FILE_WATCHER_HPP
