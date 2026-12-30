#include "verity/IndexWriter.hpp"
#include "containers/DenseHashMap.hpp"
#include "verity/AssetFile.hpp"
#include "verity/BlobStore.hpp"
#include "verity/Snapshot.hpp"
#include <chrono>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vy
{
namespace
{
    [[nodiscard]] bool EndsWithVyJson(std::string_view path) noexcept
    {
        constexpr std::string_view k_Suffix = ".vy.json";
        return path.size() > k_Suffix.size() && path.ends_with(k_Suffix);
    }

    [[nodiscard]] bool IsHexString(std::string_view text) noexcept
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

    struct ParsedAssetFilePath
    {
        std::string LogicalPath;
        std::string Slug;
    };

    // Matches AssetIndex.cpp::ComputeLogicalPathAndSlug so incremental updates match Rebuild() row-for-row.
    [[nodiscard]] ParsedAssetFilePath ComputeLogicalPathAndSlug(std::string_view relative_path)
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
} // namespace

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

            const ParsedAssetFilePath parsedPath = ComputeLogicalPathAndSlug(asset->DiskPath);
            IndexedAssetUpdate update;
            update.Header = asset->Document.Header;
            update.LogicalPath = parsedPath.LogicalPath;
            update.DiskPath = asset->DiskPath;
            update.Slug = parsedPath.Slug;
            update.Revision = static_cast<int64_t>(asset->AssetRevision.Value);
            update.ReadOnly = asset->Document.ReadOnly;

            if (asset->ContentHash.IsValid())
            {
                update.FileHash = asset->ContentHash.ToHex();
                update.Refs = asset->Refs;
                update.Blobs = asset->Blobs;
            }
            else
            {
                const AssetWriteResult writeResult = WriteAssetDocument(asset->Document);

                if (writeResult.Succeeded())
                {
                    const std::span<const std::byte> bytes =
                        std::as_bytes(std::span<const char>{ writeResult.JsonText });
                    update.FileHash = ComputeBlobDigest(bytes).ToHex();

                    AssetReadResult readResult = ReadAssetDocument(writeResult.JsonText, registry);

                    if (readResult.Succeeded())
                    {
                        update.Refs = std::move(readResult.Refs);
                        update.Blobs = std::move(readResult.Blobs);
                    }
                    else
                    {
                        update.Refs = asset->Refs;
                        update.Blobs = asset->Blobs;
                    }
                }
                else
                {
                    update.Refs = asset->Refs;
                    update.Blobs = asset->Blobs;
                }
            }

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

    const uint64_t newFlushTarget = flushRequestedSeq.load(std::memory_order_acquire);

    if (newFlushTarget > flushCompletedSeq.load(std::memory_order_relaxed))
    {
        flushCompletedSeq.store(newFlushTarget, std::memory_order_release);
        flushCompletedSeq.notify_all();
    }
}
} // namespace vy
