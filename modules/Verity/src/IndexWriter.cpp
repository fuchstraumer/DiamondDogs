#include "verity/IndexWriter.hpp"
#include "verity/AssetPath.hpp"
#include "containers/DenseHashMap.hpp"
#include "verity/Snapshot.hpp"
#include <cassert>
#include <chrono>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vy
{
IndexWriter::IndexWriter(const Committer& _committer,
                         const TypeRegistry& _registry,
                         std::filesystem::path _db_path) :
    committer{ _committer },
    registry{ _registry },
    dbPath{ std::move(_db_path) }
{
}

IndexWriter::~IndexWriter()
{
    Stop();
}

void IndexWriter::Start()
{
    bool expected = false;

    if (!running.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        return;
    }

    stopping.store(false, std::memory_order_release);
    workerThread = std::thread([this]()
    {
        workerLoop();
    });
}

void IndexWriter::Stop()
{
    bool expected = true;

    if (!running.compare_exchange_strong(expected, false, std::memory_order_acq_rel))
    {
        return;
    }

    stopping.store(true, std::memory_order_release);
    wakeCounter.fetch_add(1u, std::memory_order_release);
    wakeCounter.notify_one();

    if (workerThread.joinable())
    {
        workerThread.join();
    }
}

bool IndexWriter::Enqueue(const IndexWriteRequest& request) noexcept
{
    if (!ring.TryPush(request))
    {
        return false;
    }

    wakeCounter.fetch_add(1u, std::memory_order_release);
    wakeCounter.notify_one();
    return true;
}

void IndexWriter::FlushNow()
{
    if (!running.load(std::memory_order_acquire))
    {
        return;
    }

    const uint64_t target = flushRequestedSeq.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    wakeCounter.fetch_add(1u, std::memory_order_release);
    wakeCounter.notify_one();

    while (true)
    {
        const uint64_t completed = flushCompletedSeq.load(std::memory_order_acquire);

        if (completed >= target)
        {
            break;
        }

        if (!running.load(std::memory_order_acquire))
        {
            break;
        }

        flushCompletedSeq.wait(completed, std::memory_order_acquire);
    }
}

int64_t IndexWriter::CompletedBatchCount() const noexcept
{
    return completedBatchCount.load(std::memory_order_acquire);
}

int64_t IndexWriter::TotalItemsApplied() const noexcept
{
    return totalItemsApplied.load(std::memory_order_acquire);
}

void IndexWriter::workerLoop()
{
    AssetIndex index;
    (void)index.Open(dbPath);

    uint32_t lastSeenWake = 0u;

    while (true)
    {
        drainAndApplyBatch(index, true);

        if (stopping.load(std::memory_order_acquire))
        {
            drainAndApplyBatch(index, false);
            break;
        }

        const uint32_t currentWake = wakeCounter.load(std::memory_order_acquire);

        if (currentWake == lastSeenWake)
        {
            wakeCounter.wait(currentWake, std::memory_order_acquire);
        }

        lastSeenWake = wakeCounter.load(std::memory_order_acquire);
    }

    index.Close();
}

void IndexWriter::drainAndApplyBatch(AssetIndex& index, bool allow_coalesce)
{
    const uint64_t flushTarget = flushRequestedSeq.load(std::memory_order_acquire);
    static_cast<void>(registry);

    std::vector<IndexWriteRequest> rawItems;
    std::optional<IndexWriteRequest> firstItem = ring.TryPop();

    if (!firstItem.has_value())
    {
        if (flushTarget > flushCompletedSeq.load(std::memory_order_relaxed))
        {
            flushCompletedSeq.store(flushTarget, std::memory_order_release);
            flushCompletedSeq.notify_all();
        }

        return;
    }

    rawItems.push_back(*firstItem);

    // Brief coalescing window when neither flushing nor stopping so bursts share one transaction.
    if (allow_coalesce &&
        !stopping.load(std::memory_order_acquire) &&
        flushTarget <= flushCompletedSeq.load(std::memory_order_relaxed))
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    while (std::optional<IndexWriteRequest> next = ring.TryPop())
    {
        rawItems.push_back(*next);
    }

    foundation::DenseHashMap<AssetId, IndexWriteRequest, AssetIdHasher> latestById;
    latestById.reserve(rawItems.size());

    for (const IndexWriteRequest& req : rawItems)
    {
        if (req.Id.IsValid())
        {
            latestById.insert_or_assign(req.Id, req);
        }
    }

    std::vector<IndexedAssetUpdate> updates;
    std::vector<AssetId> deletedIds;
    updates.reserve(latestById.size());

    if (!latestById.empty())
    {
        // Acquire one SnapshotHandle, extract all needed updates, and release before SQLite I/O.
        SnapshotHandle snap = committer.ReadSnapshot();

        for (const auto& [assetId, req] : latestById)
        {
            if (req.IsDelete != 0u)
            {
                deletedIds.push_back(assetId);
                continue;
            }

            const AssetSnapshot* asset = snap->Find(assetId);

            if (asset == nullptr)
            {
                deletedIds.push_back(assetId);
                continue;
            }

            const detail::ParsedAssetFilePath parsedPath = detail::ComputeLogicalPathAndSlug(asset->DiskPath);
            IndexedAssetUpdate update;
            update.Header = asset->Document.Header;
            update.LogicalPath = parsedPath.LogicalPath;
            update.DiskPath = asset->DiskPath;
            update.Slug = parsedPath.Slug;
            update.Revision = static_cast<int64_t>(asset->AssetRevision.Value);
            update.ReadOnly = asset->Document.ReadOnly;

            assert(asset->ContentHash.IsValid());
            update.FileHash = asset->ContentHash.ToHex();
            update.Refs = asset->Refs;
            update.Blobs = asset->Blobs;

            updates.push_back(std::move(update));
        }

        snap.Reset();
    }

    const int64_t itemCount = static_cast<int64_t>(updates.size() + deletedIds.size());

    if (itemCount > 0 && index.IsOpen())
    {
        const IndexResult applyResult = index.ApplyBatch(updates, deletedIds);

        if (applyResult.Succeeded())
        {
            completedBatchCount.fetch_add(1, std::memory_order_release);
            totalItemsApplied.fetch_add(itemCount, std::memory_order_release);
        }
    }

    if (flushTarget > flushCompletedSeq.load(std::memory_order_relaxed))
    {
        flushCompletedSeq.store(flushTarget, std::memory_order_release);
        flushCompletedSeq.notify_all();
    }
}
} // namespace vy
