#include "verity/FileWriter.hpp"
#include "containers/DenseHashMap.hpp"
#include "io/TextFile.hpp"
#include "verity/Committer.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityIds.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <optional>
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
    using SteadyClock = std::chrono::steady_clock;

    struct PendingEntry
    {
        SteadyClock::time_point Deadline{};
        uint64_t RevisionValue{ 0 };
        uint8_t IsDelete{ 0 };
    };

    void FillAckDiskPath(FileWrittenAck& ack, std::string_view disk_path) noexcept
    {
        if (disk_path.empty() || disk_path.size() > static_cast<size_t>(k_MaxAckDiskPathLen))
        {
            ack.DiskPathLength = 0;
            return;
        }

        std::memcpy(ack.DiskPath, disk_path.data(), disk_path.size());
        ack.DiskPathLength = static_cast<uint16_t>(disk_path.size());
    }
} // namespace

FileWriter::FileWriter(const Committer& _committer,
                       std::filesystem::path assets_root,
                       int32_t debounce_ms) :
    committer{ _committer },
    assetsRoot{ std::move(assets_root) },
    debounceMs{ std::max<int32_t>(0, debounce_ms) }
{
}

FileWriter::~FileWriter()
{
    Stop();
}

void FileWriter::SetAckCallback(FileWrittenAckFn callback, void* user_data) noexcept
{
    ackUserData.store(user_data, std::memory_order_release);
    ackCallback.store(callback, std::memory_order_release);
}

void FileWriter::SetErrorCallback(FileWriteErrorFn callback, void* user_data) noexcept
{
    errorUserData.store(user_data, std::memory_order_release);
    errorCallback.store(callback, std::memory_order_release);
}

void FileWriter::Start()
{
    bool expected = false;
    if (!running.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        return;
    }

    stopRequested.store(false, std::memory_order_release);
    writerThread = std::thread([this]() { runLoop(); });
}

void FileWriter::Stop()
{
    if (!running.load(std::memory_order_acquire))
    {
        return;
    }

    stopRequested.store(true, std::memory_order_release);
    wakeEvent.Signal();

    if (writerThread.joinable())
    {
        writerThread.join();
    }

    running.store(false, std::memory_order_release);
}

bool FileWriter::Enqueue(const FileWriteRequest& request) noexcept
{
    if (!requestRing.TryPush(request))
    {
        return false;
    }

    wakeEvent.Signal();
    return true;
}

void FileWriter::FlushNow()
{
    if (!running.load(std::memory_order_acquire))
    {
        return;
    }

    const uint64_t target = requestedFlushSeq.fetch_add(1, std::memory_order_acq_rel) + 1;
    wakeEvent.Signal();

    uint64_t current = completedFlushSeq.load(std::memory_order_acquire);
    while (current < target)
    {
        if (!running.load(std::memory_order_acquire))
        {
            break;
        }

        completedFlushSeq.wait(current, std::memory_order_acquire);
        current = completedFlushSeq.load(std::memory_order_acquire);
    }
}

int64_t FileWriter::CompletedWriteCount() const noexcept
{
    return completedWrites.load(std::memory_order_acquire);
}

bool FileWriter::HasPendingWrites() const noexcept
{
    return pendingWriteCount.load(std::memory_order_acquire) > 0;
}

int64_t FileWriter::PendingWriteCount() const noexcept
{
    return pendingWriteCount.load(std::memory_order_acquire);
}

int64_t FileWriter::FailedWriteCount() const noexcept
{
    return failedWrites.load(std::memory_order_acquire);
}

void FileWriter::runLoop()
{
    foundation::DenseHashMap<AssetId, PendingEntry, AssetIdHasher> pending;
    foundation::DenseHashMap<AssetId, std::string, AssetIdHasher> knownDiskPaths;
    foundation::DenseHashMap<AssetId, BlobDigest, AssetIdHasher> knownDiskHashes;
    const int32_t retryMs = std::clamp<int32_t>(debounceMs, 25, 250);
    bool didStopFlush = false;

    {
        SnapshotHandle initialSnap = committer.ReadSnapshot();

        if (initialSnap.IsValid())
        {
            knownDiskPaths.reserve(initialSnap->Assets.size());
            knownDiskHashes.reserve(initialSnap->Assets.size());

            for (const auto& entry : initialSnap->Assets)
            {
                if (entry.second != nullptr && !entry.second->DiskPath.empty())
                {
                    knownDiskPaths.insert_or_assign(entry.first, entry.second->DiskPath);
                    knownDiskHashes.insert_or_assign(entry.first, entry.second->ContentHash);
                }
            }
        }

        initialSnap.Reset();
    }

    const auto emitAck = [this](const FileWrittenAck& ack) noexcept
    {
        const FileWrittenAckFn cb = ackCallback.load(std::memory_order_acquire);

        if (cb != nullptr)
        {
            cb(ackUserData.load(std::memory_order_acquire), ack);
        }
    };

    const auto emitError = [this](const AssetId& id, std::string_view disk_path, std::string_view message) noexcept
    {
        const FileWriteErrorFn cb = errorCallback.load(std::memory_order_acquire);

        if (cb != nullptr)
        {
            cb(errorUserData.load(std::memory_order_acquire), id, disk_path, message);
        }
    };

    std::vector<std::pair<AssetId, PendingEntry>> retryEntries;

    const auto processDelete = [this, &knownDiskPaths, &knownDiskHashes, &emitAck, &emitError, &retryEntries, retryMs](
                                   const AssetId& id,
                                   const PendingEntry& entry)
    {
        BlobDigest prevHash{};
        const auto hashIt = knownDiskHashes.find(id);

        if (hashIt != knownDiskHashes.end())
        {
            prevHash = hashIt->second;
        }

        std::string deletedDiskPath;
        const auto pathIt = knownDiskPaths.find(id);

        if (pathIt != knownDiskPaths.end())
        {
            deletedDiskPath = pathIt->second;
            const std::filesystem::path oldPath = assetsRoot / pathIt->second;
            std::error_code ec;
            std::filesystem::remove(oldPath, ec);

            if (ec)
            {
                std::error_code existsEc;
                const bool stillExists = std::filesystem::exists(oldPath, existsEc);

                if (stillExists || existsEc)
                {
                    emitError(id, pathIt->second, "Failed to delete asset file on disk; will retry.");
                    failedWrites.fetch_add(1, std::memory_order_release);
                    PendingEntry retryEntry = entry;
                    retryEntry.Deadline = SteadyClock::now() + std::chrono::milliseconds(retryMs);
                    retryEntries.emplace_back(id, retryEntry);
                    return;
                }
            }

            knownDiskPaths.erase(pathIt);
        }

        knownDiskHashes.erase(id);
        FileWrittenAck deleteAck
        {
            .Id = id,
            .PreviousHash = prevHash,
            .WrittenHash = {},
            .WrittenRevision = entry.RevisionValue,
            .Phase = FileWritePhase::PostDeleteSuccess,
            .WasDelete = 1,
        };
        FillAckDiskPath(deleteAck, deletedDiskPath);
        emitAck(deleteAck);
        completedWrites.fetch_add(1, std::memory_order_release);
    };

    const auto processEntry = [this, &knownDiskPaths, &knownDiskHashes, &emitAck, &emitError, &processDelete, &retryEntries, retryMs](
                                  const AssetId& id,
                                  const PendingEntry& entry)
    {
        if (entry.IsDelete != 0)
        {
            processDelete(id, entry);
            return;
        }

        const SnapshotHandle snap = committer.ReadSnapshot();
        const AssetSnapshot* asset = snap.IsValid() ? snap->Find(id) : nullptr;

        if (asset == nullptr)
        {
            processDelete(id, entry);
            return;
        }

        BlobDigest prevHash{};
        const auto hashIt = knownDiskHashes.find(id);

        if (hashIt != knownDiskHashes.end())
        {
            prevHash = hashIt->second;
        }

        const std::filesystem::path targetPath = assetsRoot / asset->DiskPath;
        std::error_code ec;
        std::filesystem::create_directories(targetPath.parent_path(), ec);

        // Pre-announce the host write so FileWatcher knows (Id, WrittenHash) before OS events fire.
        FileWrittenAck preWriteAck
        {
            .Id = id,
            .PreviousHash = prevHash,
            .WrittenHash = asset->ContentHash,
            .WrittenRevision = asset->AssetRevision.Value,
            .Phase = FileWritePhase::PreWrite,
            .WasDelete = 0,
        };
        FillAckDiskPath(preWriteAck, asset->DiskPath);
        emitAck(preWriteAck);

        if (foundation::io::ReplaceTextFile(targetPath, asset->CanonicalJson))
        {
            const auto pathIt = knownDiskPaths.find(id);

            if (pathIt != knownDiskPaths.end() && pathIt->second != asset->DiskPath)
            {
                std::error_code removeEc;
                std::filesystem::remove(assetsRoot / pathIt->second, removeEc);
            }

            knownDiskPaths.insert_or_assign(id, asset->DiskPath);
            knownDiskHashes.insert_or_assign(id, asset->ContentHash);
            FileWrittenAck postWriteAck
            {
                .Id = id,
                .PreviousHash = prevHash,
                .WrittenHash = asset->ContentHash,
                .WrittenRevision = asset->AssetRevision.Value,
                .Phase = FileWritePhase::PostWriteSuccess,
                .WasDelete = 0,
            };
            FillAckDiskPath(postWriteAck, asset->DiskPath);
            emitAck(postWriteAck);
            completedWrites.fetch_add(1, std::memory_order_release);
        }
        else
        {
            FileWrittenAck failAck
            {
                .Id = id,
                .PreviousHash = prevHash,
                .WrittenHash = asset->ContentHash,
                .WrittenRevision = asset->AssetRevision.Value,
                .Phase = FileWritePhase::PostWriteFailed,
                .WasDelete = 0,
            };
            FillAckDiskPath(failAck, asset->DiskPath);
            emitAck(failAck);
            emitError(id, asset->DiskPath, "Failed to replace asset file on disk; will retry.");
            failedWrites.fetch_add(1, std::memory_order_release);
            PendingEntry retryEntry = entry;
            retryEntry.Deadline = SteadyClock::now() + std::chrono::milliseconds(retryMs);
            retryEntries.emplace_back(id, retryEntry);
        }
    };

    for (;;)
    {
        const SteadyClock::time_point now = SteadyClock::now();
        // Capture flushTarget before draining so callers waiting on later enqueues are not woken early.
        const uint64_t flushTarget = requestedFlushSeq.load(std::memory_order_acquire);
        const bool isStopping = stopRequested.load(std::memory_order_acquire);
        bool drainedAny = false;

        while (const std::optional<FileWriteRequest> req = requestRing.TryPop())
        {
            drainedAny = true;
            const PendingEntry nextEntry
            {
                .Deadline = now + std::chrono::milliseconds(debounceMs),
                .RevisionValue = req->RevisionValue,
                .IsDelete = req->IsDelete,
            };
            pending.insert_or_assign(req->Id, nextEntry);
        }

        const bool flushAll = (flushTarget > completedFlushSeq.load(std::memory_order_relaxed)) || isStopping;

        std::vector<std::pair<AssetId, PendingEntry>> dueEntries;
        dueEntries.reserve(pending.size());

        for (auto it = pending.begin(); it != pending.end();)
        {
            if (flushAll || it->second.Deadline <= now)
            {
                dueEntries.emplace_back(it->first, it->second);
                it = pending.erase(it);
            }
            else
            {
                ++it;
            }
        }

        retryEntries.clear();

        for (const auto& [id, entry] : dueEntries)
        {
            processEntry(id, entry);
        }

        for (const auto& [id, retryEntry] : retryEntries)
        {
            if (pending.find(id) == pending.end())
            {
                pending.insert_or_assign(id, retryEntry);
            }
        }

        pendingWriteCount.store(static_cast<int64_t>(pending.size()), std::memory_order_release);

        if (flushTarget > completedFlushSeq.load(std::memory_order_relaxed))
        {
            completedFlushSeq.store(flushTarget, std::memory_order_release);
            completedFlushSeq.notify_all();
        }

        if (isStopping && !drainedAny && (pending.empty() || didStopFlush))
        {
            break;
        }

        if (isStopping)
        {
            didStopFlush = true;
        }

        int32_t waitMs = -1;

        if (!pending.empty())
        {
            const SteadyClock::time_point postNow = SteadyClock::now();
            SteadyClock::time_point earliest = pending.begin()->second.Deadline;

            for (const auto& entry : pending)
            {
                if (entry.second.Deadline < earliest)
                {
                    earliest = entry.second.Deadline;
                }
            }

            if (earliest <= postNow)
            {
                waitMs = 0;
            }
            else
            {
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(earliest - postNow).count();
                waitMs = static_cast<int32_t>(std::max<int64_t>(1, ms));
            }
        }

        if (waitMs != 0)
        {
            static_cast<void>(wakeEvent.Wait(waitMs));
        }
    }
}
} // namespace vy
