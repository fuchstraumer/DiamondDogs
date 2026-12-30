#include "verity/FileWriter.hpp"
#include "containers/DenseHashMap.hpp"
#include "io/TextFile.hpp"
#include "verity/Committer.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityIds.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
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

void FileWriter::runLoop()
{
    foundation::DenseHashMap<AssetId, PendingEntry, AssetIdHasher> pending;
    foundation::DenseHashMap<AssetId, std::string, AssetIdHasher> knownDiskPaths;

    {
        SnapshotHandle initialSnap = committer.ReadSnapshot();
        if (initialSnap.IsValid())
        {
            knownDiskPaths.reserve(initialSnap->Assets.size());
            for (const auto& entry : initialSnap->Assets)
            {
                if (entry.second != nullptr && !entry.second->DiskPath.empty())
                {
                    knownDiskPaths.insert_or_assign(entry.first, entry.second->DiskPath);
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

    const auto processEntry = [this, &knownDiskPaths, &emitAck](const AssetId& id, const PendingEntry& entry)
    {
        if (entry.IsDelete != 0)
        {
            const auto pathIt = knownDiskPaths.find(id);
            if (pathIt != knownDiskPaths.end())
            {
                std::error_code ec;
                std::filesystem::remove(assetsRoot / pathIt->second, ec);
                knownDiskPaths.erase(pathIt);
            }

            emitAck(FileWrittenAck
            {
                .Id = id,
                .WrittenHash = {},
                .WrittenRevision = entry.RevisionValue,
                .WasDelete = 1,
            });
            completedWrites.fetch_add(1, std::memory_order_release);
            return;
        }

        const SnapshotHandle snap = committer.ReadSnapshot();
        const AssetSnapshot* asset = snap.IsValid() ? snap->Find(id) : nullptr;
        if (asset == nullptr)
        {
            const auto pathIt = knownDiskPaths.find(id);
            if (pathIt != knownDiskPaths.end())
            {
                std::error_code ec;
                std::filesystem::remove(assetsRoot / pathIt->second, ec);
                knownDiskPaths.erase(pathIt);
            }

            emitAck(FileWrittenAck
            {
                .Id = id,
                .WrittenHash = {},
                .WrittenRevision = entry.RevisionValue,
                .WasDelete = 1,
            });
            completedWrites.fetch_add(1, std::memory_order_release);
            return;
        }

        const std::filesystem::path targetPath = assetsRoot / asset->DiskPath;
        std::error_code ec;
        std::filesystem::create_directories(targetPath.parent_path(), ec);

        // Pre-announce the host write so FileWatcher knows (Id, WrittenHash) before OS events fire.
        emitAck(FileWrittenAck
        {
            .Id = id,
            .WrittenHash = asset->ContentHash,
            .WrittenRevision = asset->AssetRevision.Value,
            .WasDelete = 0,
        });

        if (foundation::io::ReplaceTextFile(targetPath, asset->CanonicalJson))
        {
            const auto pathIt = knownDiskPaths.find(id);
            if (pathIt != knownDiskPaths.end() && pathIt->second != asset->DiskPath)
            {
                std::error_code removeEc;
                std::filesystem::remove(assetsRoot / pathIt->second, removeEc);
            }

            knownDiskPaths.insert_or_assign(id, asset->DiskPath);
            completedWrites.fetch_add(1, std::memory_order_release);
        }
    };

    for (;;)
    {
        const SteadyClock::time_point now = SteadyClock::now();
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

        const uint64_t flushTarget = requestedFlushSeq.load(std::memory_order_acquire);
        const bool flushAll = (flushTarget > completedFlushSeq.load(std::memory_order_relaxed)) ||
                              stopRequested.load(std::memory_order_acquire);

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

        for (const auto& [id, entry] : dueEntries)
        {
            processEntry(id, entry);
        }

        if (flushTarget > completedFlushSeq.load(std::memory_order_relaxed))
        {
            completedFlushSeq.store(flushTarget, std::memory_order_release);
            completedFlushSeq.notify_all();
        }

        if (stopRequested.load(std::memory_order_acquire) && !drainedAny && pending.empty())
        {
            break;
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
