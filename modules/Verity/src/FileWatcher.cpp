#include "verity/FileWatcher.hpp"
#include "io/DirectoryWatcher.hpp"
#include "io/TextFile.hpp"
#include "nlohmann/json_fwd.hpp"
#include "verity/FileWriter.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityIds.hpp"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

namespace vy
{
namespace
{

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
    callback{ callback_fn },
    userData{ user_data }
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

    scanAllFiles();
}

void FileWatcher::drainAcks() noexcept
{
    while (const std::optional<FileWrittenAck> ack = ackRing.TryPop())
    {
        if (ack->WasDelete != 0)
        {
            const auto it = knownById.find(ack->Id);
            if (it != knownById.end())
            {
                it->second.Deleted = true;
                it->second.LastRevision = Revision{ ack->WrittenRevision };
            }
            else
            {
                knownById.insert_or_assign(ack->Id, KnownFileInfo
                {
                    .RelativeDiskPath = {},
                    .LastHash = {},
                    .LastRevision = Revision{ ack->WrittenRevision },
                    .Deleted = true,
                });
            }
            continue;
        }

        const auto it = knownById.find(ack->Id);
        if (it != knownById.end())
        {
            it->second.Deleted = false;
            it->second.LastHash = ack->WrittenHash;
            it->second.LastRevision = Revision{ ack->WrittenRevision };
        }
        else
        {
            knownById.insert_or_assign(ack->Id, KnownFileInfo
            {
                .RelativeDiskPath = {},
                .LastHash = ack->WrittenHash,
                .LastRevision = Revision{ ack->WrittenRevision },
                .Deleted = false,
            });
        }
    }
}

void FileWatcher::inspectFile(const std::filesystem::path& full_path, std::string_view relative_path)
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
    if (knownIt == knownById.end())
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

    if (knownIt != knownById.end())
    {
        if (knownIt->second.LastHash == fileHash)
        {
            return;
        }

        if (knownIt->second.Deleted)
        {
            knownIt->second.Deleted = false;
            knownIt->second.LastHash = fileHash;
            knownIt->second.RelativeDiskPath = std::string{ relative_path };

            if (callback != nullptr)
            {
                callback(userData, relative_path, *text, fileHash, std::nullopt, Revision{ 0 });
            }
            return;
        }

        const Revision lastRev = knownIt->second.LastRevision;
        knownIt->second.LastHash = fileHash;
        knownIt->second.RelativeDiskPath = std::string{ relative_path };

        if (callback != nullptr)
        {
            callback(userData, relative_path, *text, fileHash, knownId, lastRev);
        }
        return;
    }

    if (callback != nullptr)
    {
        callback(userData, relative_path, *text, fileHash, knownId, Revision{ 0 });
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

        const std::string relPath = NormalizeRelativePath(assetsRoot, entry.path());
        inspectFile(entry.path(), relPath);
    }
}

void FileWatcher::onWatchEventStatic(void* user_data,
                                     foundation::io::DirectoryWatchEventKind kind,
                                     std::string_view relative_path)
{
    auto* self = static_cast<FileWatcher*>(user_data);
    self->onWatchEvent(kind, relative_path);
}

void FileWatcher::onWatchEvent(foundation::io::DirectoryWatchEventKind kind,
                               std::string_view relative_path)
{
    switch (kind)
    {
    case foundation::io::DirectoryWatchEventKind::FileChanged:
        handleFileChanged(relative_path);
        break;
    case foundation::io::DirectoryWatchEventKind::OverflowOrRescan:
        drainAndScan(true);
        break;
    case foundation::io::DirectoryWatchEventKind::IdleTick:
        drainAndScan(false);
        break;
    case foundation::io::DirectoryWatchEventKind::Invalid:
        break;
    }
}

void FileWatcher::handleFileChanged(std::string_view relative_path)
{
    drainAcks();

    const std::filesystem::path relPath{ relative_path };
    const std::filesystem::path fullPath = assetsRoot / relPath;
    const std::string normalizedRel = relPath.generic_string();
    inspectFile(fullPath, normalizedRel);
}

void FileWatcher::drainAndScan(bool force_scan)
{
    drainAcks();

    const uint64_t scanTarget = requestedScanSeq.load(std::memory_order_acquire);
    const uint64_t completed = completedScanSeq.load(std::memory_order_relaxed);
    if (!force_scan && scanTarget <= completed)
    {
        return;
    }

    scanAllFiles();

    if (scanTarget > completed)
    {
        completedScanSeq.store(scanTarget, std::memory_order_release);
        completedScanSeq.notify_all();
    }
}
} // namespace vy
