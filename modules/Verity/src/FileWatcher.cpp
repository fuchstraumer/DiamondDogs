#include "verity/FileWatcher.hpp"
#include "containers/DenseHashMap.hpp"
#include "io/DirectoryWatcher.hpp"
#include "io/TextFile.hpp"
#include "nlohmann/json_fwd.hpp"
#include "verity/FileWriter.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityIds.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace vy
{
namespace
{
    std::string_view TrimAsciiWhitespace(std::string_view text) noexcept
    {
        while (!text.empty() &&
               (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n'))
        {
            text.remove_prefix(1);
        }

        while (!text.empty() &&
               (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n'))
        {
            text.remove_suffix(1);
        }

        return text;
    }

    std::filesystem::path DiscoverGitIndexLockPath(const std::filesystem::path& assets_root)
    {
        std::error_code ec;
        std::filesystem::path dir = std::filesystem::absolute(assets_root, ec);
        if (ec)
        {
            dir = assets_root;
        }

        constexpr std::string_view k_GitDirPrefix = "gitdir:";

        for (;;)
        {
            const std::filesystem::path dotGit = dir / ".git";
            std::error_code existsEc;
            if (std::filesystem::is_directory(dotGit, existsEc) && !existsEc)
            {
                return dotGit / "index.lock";
            }

            std::error_code fileEc;
            if (std::filesystem::is_regular_file(dotGit, fileEc) && !fileEc)
            {
                const std::optional<std::string> text = foundation::io::ReadTextFile(dotGit);
                if (text.has_value())
                {
                    std::string_view line = TrimAsciiWhitespace(*text);
                    if (line.starts_with(k_GitDirPrefix))
                    {
                        line.remove_prefix(k_GitDirPrefix.size());
                        line = TrimAsciiWhitespace(line);
                        if (!line.empty())
                        {
                            std::filesystem::path resolved{ line };
                            if (resolved.is_relative())
                            {
                                resolved = dir / resolved;
                            }

                            return resolved / "index.lock";
                        }
                    }
                }
            }

            const std::filesystem::path parent = dir.parent_path();
            if (parent.empty() || parent == dir)
            {
                break;
            }

            dir = parent;
        }

        return {};
    }

    std::optional<AssetId> TryParseAssetIdFromText(std::string_view file_text)
    {
        const nlohmann::json parsed = nlohmann::json::parse(file_text.begin(), file_text.end(), nullptr, false);
        if (parsed.is_discarded() || !parsed.is_object())
        {
            return std::nullopt;
        }

        const auto idIt = parsed.find("id");
        if (idIt == parsed.end() || !idIt->is_string())
        {
            return std::nullopt;
        }

        return ParseAssetId(idIt->get<std::string>());
    }

    std::optional<std::string> ReadFileWithRetry(const std::filesystem::path& full_path)
    {
        constexpr int32_t k_MaxAttempts = 3;
        for (int32_t attempt = 0; attempt < k_MaxAttempts; ++attempt)
        {
            std::optional<std::string> text = foundation::io::ReadTextFile(full_path);
            if (text.has_value())
            {
                return text;
            }

            if (attempt + 1 < k_MaxAttempts)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }

        return std::nullopt;
    }

    std::string NormalizeRelativePath(const std::filesystem::path& assets_root,
                                      const std::filesystem::path& full_path)
    {
        std::error_code ec;
        const std::filesystem::path rel = std::filesystem::relative(full_path, assets_root, ec);
        if (ec)
        {
            return full_path.generic_string();
        }

        return rel.generic_string();
    }
} // namespace

FileWatcher::FileWatcher(std::filesystem::path assets_root,
                         OutsideEditFn callback_fn,
                         void* user_data) :
    assetsRoot{ std::move(assets_root) },
    gitIndexLockPath{ DiscoverGitIndexLockPath(assetsRoot) },
    callback{ callback_fn },
    userData{ user_data },
    quietWindowMs{ 200 }
{
}

FileWatcher::FileWatcher(std::filesystem::path assets_root,
                         OutsideEditBatchFn batch_cb,
                         void* user_data,
                         int32_t quiet_window_ms) :
    assetsRoot{ std::move(assets_root) },
    gitIndexLockPath{ DiscoverGitIndexLockPath(assetsRoot) },
    batchCallback{ batch_cb },
    userData{ user_data },
    quietWindowMs{ quiet_window_ms > 0 ? quiet_window_ms : 0 }
{
}

FileWatcher::~FileWatcher()
{
    Stop();
}

void FileWatcher::SeedKnownFile(const AssetId& id,
                                std::string_view relative_disk_path,
                                const BlobDigest& hash,
                                Revision rev)
{
    knownById.insert_or_assign(id, KnownFileInfo
    {
        .RelativeDiskPath = std::string{ relative_disk_path },
        .LastHash = hash,
        .LastRevision = rev,
    });
}

void FileWatcher::NotifyHostWrite(const FileWrittenAck& ack) noexcept
{
    static_cast<void>(ackRing.TryPush(ack));
}

void FileWatcher::Start()
{
    static_cast<void>(watcher.Start(assetsRoot, &FileWatcher::onWatchEventStatic, this));
}

void FileWatcher::Stop()
{
    watcher.Stop();
    completedScanSeq.notify_all();
}

void FileWatcher::ScanNow()
{
    if (watcher.IsRunning())
    {
        const uint64_t target = requestedScanSeq.fetch_add(1, std::memory_order_acq_rel) + 1;
        watcher.RequestScan();

        uint64_t current = completedScanSeq.load(std::memory_order_acquire);
        while (current < target)
        {
            if (!watcher.IsRunning())
            {
                break;
            }

            completedScanSeq.wait(current, std::memory_order_acquire);
            current = completedScanSeq.load(std::memory_order_acquire);
        }

        return;
    }

    if (isGitIndexLockPresent())
    {
        markDirty();
        return;
    }

    pendingDirty = false;
    scanAllFiles();
}

bool FileWatcher::isGitIndexLockPresent() const noexcept
{
    if (gitIndexLockPath.empty())
    {
        return false;
    }

    std::error_code ec;
    return std::filesystem::exists(gitIndexLockPath, ec) && !ec;
}

void FileWatcher::drainAcks() noexcept
{
    while (const std::optional<FileWrittenAck> ack = ackRing.TryPop())
    {
        const auto it = knownById.find(ack->Id);
        const std::string_view ackPath =
            (ack->DiskPathLength > 0u && ack->DiskPathLength <= static_cast<uint16_t>(k_MaxAckDiskPathLen))
                ? std::string_view{ ack->DiskPath, ack->DiskPathLength }
                : std::string_view{};

        if (ack->Phase == FileWritePhase::PostDeleteSuccess || ack->WasDelete != 0)
        {
            if (it != knownById.end())
            {
                it->second.Deleted = true;
                it->second.LastRevision = Revision{ ack->WrittenRevision };
                it->second.HasPendingWrite = false;
                it->second.PendingHash = {};
                it->second.PendingRevision = {};
            }
            else
            {
                knownById.insert_or_assign(ack->Id, KnownFileInfo
                {
                    .RelativeDiskPath = {},
                    .LastHash = {},
                    .LastRevision = Revision{ ack->WrittenRevision },
                    .Deleted = true,
                    .HasPendingWrite = false,
                    .PendingHash = {},
                    .PendingRevision = {},
                });
            }
            continue;
        }

        if (ack->Phase == FileWritePhase::PreWrite)
        {
            if (it != knownById.end())
            {
                if (!ackPath.empty() && it->second.RelativeDiskPath.empty())
                {
                    it->second.RelativeDiskPath = std::string{ ackPath };
                }
                it->second.Deleted = false;
                it->second.HasPendingWrite = true;
                it->second.PendingHash = ack->WrittenHash;
                it->second.PendingRevision = Revision{ ack->WrittenRevision };
            }
            else
            {
                knownById.insert_or_assign(ack->Id, KnownFileInfo
                {
                    .RelativeDiskPath = std::string{ ackPath },
                    .LastHash = ack->PreviousHash,
                    .LastRevision = Revision{ 0 },
                    .Deleted = false,
                    .HasPendingWrite = true,
                    .PendingHash = ack->WrittenHash,
                    .PendingRevision = Revision{ ack->WrittenRevision },
                });
            }
            continue;
        }

        if (ack->Phase == FileWritePhase::PostWriteFailed)
        {
            if (it != knownById.end())
            {
                it->second.HasPendingWrite = false;
                it->second.PendingHash = {};
                it->second.PendingRevision = {};
            }
            continue;
        }

        // FileWritePhase::PostWriteSuccess (or Invalid with WasDelete == 0 for backward safety).
        if (it != knownById.end())
        {
            if (!ackPath.empty())
            {
                it->second.RelativeDiskPath = std::string{ ackPath };
            }
            it->second.Deleted = false;
            it->second.LastHash = ack->WrittenHash;
            it->second.LastRevision = Revision{ ack->WrittenRevision };
            it->second.HasPendingWrite = false;
            it->second.PendingHash = {};
            it->second.PendingRevision = {};
        }
        else
        {
            knownById.insert_or_assign(ack->Id, KnownFileInfo
            {
                .RelativeDiskPath = std::string{ ackPath },
                .LastHash = ack->WrittenHash,
                .LastRevision = Revision{ ack->WrittenRevision },
                .Deleted = false,
                .HasPendingWrite = false,
                .PendingHash = {},
                .PendingRevision = {},
            });
        }
    }
}

void FileWatcher::inspectFile(const std::filesystem::path& full_path,
                              std::string_view relative_path,
                              std::span<const std::string> present_paths,
                              foundation::DenseHashMap<AssetId, std::string, AssetIdHasher>& seen_id_paths,
                              std::vector<OutsideFileChange>& out_batch)
{
    if (!relative_path.ends_with(".vy.json"))
    {
        return;
    }

    std::error_code ec;
    if (!std::filesystem::is_regular_file(full_path, ec))
    {
        return;
    }

    const std::optional<std::string> text = ReadFileWithRetry(full_path);
    if (!text.has_value())
    {
        return;
    }

    const BlobDigest fileHash = HashCanonicalJson(*text);
    std::optional<AssetId> knownId = TryParseAssetIdFromText(*text);

    auto knownIt = knownId.has_value() ? knownById.find(*knownId) : knownById.end();
    if (!knownId.has_value() && knownIt == knownById.end())
    {
        for (auto it = knownById.begin(); it != knownById.end(); ++it)
        {
            if (it->second.RelativeDiskPath == relative_path)
            {
                knownIt = it;
                knownId = it->first;
                break;
            }
        }
    }

    if (knownIt != knownById.end() && !knownIt->second.Deleted)
    {
        const bool matchesKnown = (knownIt->second.LastHash == fileHash) ||
                                  (knownIt->second.HasPendingWrite && knownIt->second.PendingHash == fileHash);

        if (!knownIt->second.RelativeDiskPath.empty() && knownIt->second.RelativeDiskPath != relative_path)
        {
            if (std::ranges::binary_search(present_paths, knownIt->second.RelativeDiskPath))
            {
                out_batch.push_back(OutsideFileChange
                {
                    .RelativeDiskPath = std::string{ relative_path },
                    .ExistingDiskPath = knownIt->second.RelativeDiskPath,
                    .FileHash = fileHash,
                    .KnownId = knownId,
                    .IsDuplicateConflict = true,
                });
                return;
            }

            if (knownId.has_value())
            {
                const auto dupIt = seen_id_paths.find(*knownId);
                if (dupIt != seen_id_paths.end())
                {
                    out_batch.push_back(OutsideFileChange
                    {
                        .RelativeDiskPath = std::string{ relative_path },
                        .ExistingDiskPath = dupIt->second,
                        .FileHash = fileHash,
                        .KnownId = knownId,
                        .IsDuplicateConflict = true,
                    });
                    return;
                }

                seen_id_paths.insert_or_assign(*knownId, std::string{ relative_path });
            }

            out_batch.push_back(OutsideFileChange
            {
                .RelativeDiskPath = std::string{ relative_path },
                .ExistingDiskPath = knownIt->second.RelativeDiskPath,
                .FileText = *text,
                .FileHash = fileHash,
                .KnownId = knownId,
                .LastWrittenRevision = knownIt->second.LastRevision,
                .Deleted = false,
                .IsMove = true,
                .ContentChanged = !matchesKnown,
            });
            return;
        }

        if (knownId.has_value())
        {
            const auto dupIt = seen_id_paths.find(*knownId);
            if (dupIt != seen_id_paths.end())
            {
                out_batch.push_back(OutsideFileChange
                {
                    .RelativeDiskPath = std::string{ relative_path },
                    .ExistingDiskPath = dupIt->second,
                    .FileHash = fileHash,
                    .KnownId = knownId,
                    .IsDuplicateConflict = true,
                });
                return;
            }

            seen_id_paths.insert_or_assign(*knownId, std::string{ relative_path });
        }

        if (knownIt->second.RelativeDiskPath.empty())
        {
            if (matchesKnown)
            {
                knownIt->second.RelativeDiskPath = std::string{ relative_path };
                return;
            }

            out_batch.push_back(OutsideFileChange
            {
                .RelativeDiskPath = std::string{ relative_path },
                .FileText = *text,
                .FileHash = fileHash,
                .KnownId = knownId,
                .LastWrittenRevision = knownIt->second.LastRevision,
                .Deleted = false,
            });
            return;
        }

        if (matchesKnown)
        {
            return;
        }

        out_batch.push_back(OutsideFileChange
        {
            .RelativeDiskPath = std::string{ relative_path },
            .FileText = *text,
            .FileHash = fileHash,
            .KnownId = knownId,
            .LastWrittenRevision = knownIt->second.LastRevision,
            .Deleted = false,
        });
        return;
    }

    if (knownId.has_value())
    {
        const auto dupIt = seen_id_paths.find(*knownId);
        if (dupIt != seen_id_paths.end())
        {
            out_batch.push_back(OutsideFileChange
            {
                .RelativeDiskPath = std::string{ relative_path },
                .ExistingDiskPath = dupIt->second,
                .FileHash = fileHash,
                .KnownId = knownId,
                .IsDuplicateConflict = true,
            });
            return;
        }

        seen_id_paths.insert_or_assign(*knownId, std::string{ relative_path });
    }

    if (knownIt != knownById.end() && knownIt->second.Deleted)
    {
        out_batch.push_back(OutsideFileChange
        {
            .RelativeDiskPath = std::string{ relative_path },
            .FileText = *text,
            .FileHash = fileHash,
            .KnownId = std::nullopt,
            .LastWrittenRevision = Revision{ 0 },
            .Deleted = false,
        });
        return;
    }

    out_batch.push_back(OutsideFileChange
    {
        .RelativeDiskPath = std::string{ relative_path },
        .FileText = *text,
        .FileHash = fileHash,
        .KnownId = knownId,
        .LastWrittenRevision = Revision{ 0 },
        .Deleted = false,
    });
}

void FileWatcher::emitBatch(std::span<const OutsideFileChange> batch)
{
    if (batch.empty())
    {
        return;
    }

    std::vector<uint64_t> acceptedRevisions(batch.size(), 0u);

    if (batchCallback != nullptr)
    {
        batchCallback(userData, batch, acceptedRevisions);
    }
    else if (callback != nullptr)
    {
        for (size_t i = 0; i < batch.size(); ++i)
        {
            const OutsideFileChange& change = batch[i];
            if (change.Deleted || change.IsDuplicateConflict)
            {
                continue;
            }

            callback(userData,
                     change.RelativeDiskPath,
                     change.FileText,
                     change.FileHash,
                     change.KnownId,
                     change.LastWrittenRevision);
            acceptedRevisions[i] = 1u;
        }
    }

    for (size_t i = 0; i < batch.size(); ++i)
    {
        if (acceptedRevisions[i] == 0u || batch[i].IsDuplicateConflict)
        {
            continue;
        }

        const OutsideFileChange& change = batch[i];
        if (change.Deleted)
        {
            if (change.KnownId.has_value())
            {
                knownById.insert_or_assign(*change.KnownId, KnownFileInfo
                {
                    .RelativeDiskPath = change.RelativeDiskPath,
                    .LastHash = {},
                    .LastRevision = Revision{ acceptedRevisions[i] },
                    .Deleted = true,
                    .HasPendingWrite = false,
                    .PendingHash = {},
                    .PendingRevision = {},
                });
            }
            continue;
        }

        const std::optional<AssetId> id =
            change.KnownId.has_value() ? change.KnownId : TryParseAssetIdFromText(change.FileText);
        if (id.has_value())
        {
            knownById.insert_or_assign(*id, KnownFileInfo
            {
                .RelativeDiskPath = change.RelativeDiskPath,
                .LastHash = change.FileHash,
                .LastRevision = Revision{ acceptedRevisions[i] },
                .Deleted = false,
                .HasPendingWrite = false,
                .PendingHash = {},
                .PendingRevision = {},
            });
        }
    }
}

void FileWatcher::scanAllFiles()
{
    drainAcks();

    std::error_code ec;
    if (!std::filesystem::exists(assetsRoot, ec) || !std::filesystem::is_directory(assetsRoot, ec))
    {
        return;
    }

    std::vector<std::pair<std::filesystem::path, std::string>> files;

    for (const std::filesystem::directory_entry& entry :
         std::filesystem::recursive_directory_iterator(assetsRoot, ec))
    {
        if (ec)
        {
            break;
        }

        if (!entry.is_regular_file(ec))
        {
            continue;
        }

        std::string relPath = NormalizeRelativePath(assetsRoot, entry.path());
        if (relPath.ends_with(".vy.json"))
        {
            files.emplace_back(entry.path(), std::move(relPath));
        }
    }

    std::ranges::sort(files,
                      [](const auto& left, const auto& right)
                      {
                          return left.second < right.second;
                      });

    std::vector<std::string> presentPaths;
    presentPaths.reserve(files.size());
    for (const auto& [_, relPath] : files)
    {
        presentPaths.push_back(relPath);
    }

    foundation::DenseHashMap<AssetId, std::string, AssetIdHasher> seenIdPaths;
    std::vector<OutsideFileChange> batch;

    for (const auto& [fullPath, relPath] : files)
    {
        inspectFile(fullPath, relPath, presentPaths, seenIdPaths, batch);
    }

    for (auto it = knownById.begin(); it != knownById.end(); ++it)
    {
        if (it->second.Deleted || it->second.RelativeDiskPath.empty())
        {
            continue;
        }

        if (seenIdPaths.contains(it->first))
        {
            continue;
        }

        if (std::ranges::binary_search(presentPaths, it->second.RelativeDiskPath))
        {
            continue;
        }

        batch.push_back(OutsideFileChange
        {
            .RelativeDiskPath = it->second.RelativeDiskPath,
            .FileText = {},
            .FileHash = {},
            .KnownId = it->first,
            .LastWrittenRevision = it->second.LastRevision,
            .Deleted = true,
        });
    }

    emitBatch(batch);
}

void FileWatcher::onWatchEventStatic(void* user_data,
                                     foundation::io::DirectoryWatchEventKind kind,
                                     std::string_view relative_path)
{
    auto* self = static_cast<FileWatcher*>(user_data);
    self->onWatchEvent(kind, relative_path);
}

void FileWatcher::onWatchEvent(foundation::io::DirectoryWatchEventKind kind,
                               std::string_view /*relative_path*/)
{
    switch (kind)
    {
    case foundation::io::DirectoryWatchEventKind::FileChanged:
        drainAcks();
        markDirty();
        break;
    case foundation::io::DirectoryWatchEventKind::OverflowOrRescan:
        handleExplicitRescan();
        break;
    case foundation::io::DirectoryWatchEventKind::IdleTick:
        handleIdleTick();
        break;
    case foundation::io::DirectoryWatchEventKind::Invalid:
        break;
    }
}

void FileWatcher::markDirty() noexcept
{
    pendingDirty = true;
    lastEventTime = std::chrono::steady_clock::now();
}

void FileWatcher::handleExplicitRescan()
{
    drainAcks();

    const uint64_t scanTarget = requestedScanSeq.load(std::memory_order_acquire);
    const uint64_t completed = completedScanSeq.load(std::memory_order_relaxed);

    if (isGitIndexLockPresent())
    {
        markDirty();
        if (scanTarget > completed)
        {
            completedScanSeq.store(scanTarget, std::memory_order_release);
            completedScanSeq.notify_all();
        }
        return;
    }

    pendingDirty = false;
    scanAllFiles();

    if (scanTarget > completed)
    {
        completedScanSeq.store(scanTarget, std::memory_order_release);
        completedScanSeq.notify_all();
    }
}

void FileWatcher::handleIdleTick()
{
    drainAcks();

    const uint64_t scanTarget = requestedScanSeq.load(std::memory_order_acquire);
    const uint64_t completed = completedScanSeq.load(std::memory_order_relaxed);
    if (scanTarget > completed)
    {
        handleExplicitRescan();
        return;
    }

    if (!pendingDirty)
    {
        return;
    }

    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    if (isGitIndexLockPresent())
    {
        lastEventTime = now;
        return;
    }

    if ((now - lastEventTime) < std::chrono::milliseconds(quietWindowMs))
    {
        return;
    }

    pendingDirty = false;
    scanAllFiles();
}
} // namespace vy
