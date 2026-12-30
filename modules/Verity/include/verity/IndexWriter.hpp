#pragma once
#ifndef DIAMOND_DOGS_VERITY_INDEX_WRITER_HPP
#define DIAMOND_DOGS_VERITY_INDEX_WRITER_HPP
#include "containers/SpscRing.hpp"
#include "verity/AssetIndex.hpp"
#include "verity/Committer.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <thread>
#include <type_traits>

namespace vy
{
/** @brief Trivially copyable work item queued from the committer thread to IndexWriter. */
struct IndexWriteRequest
{
    AssetId Id{};
    uint64_t RevisionValue{ 0 };
    uint8_t IsDelete{ 0 };
    uint8_t Padding[7]{};
};

static_assert(std::is_trivially_copyable_v<IndexWriteRequest>);

/** @brief Dedicated single-writer background thread that batches AssetIndex updates in SQLite WAL mode. */
class IndexWriter
{
public:
    IndexWriter(const Committer& _committer,
                const TypeRegistry& _registry,
                std::filesystem::path _db_path);
    ~IndexWriter();

    IndexWriter(const IndexWriter&) = delete;
    IndexWriter& operator=(const IndexWriter&) = delete;
    IndexWriter(IndexWriter&&) = delete;
    IndexWriter& operator=(IndexWriter&&) = delete;

    /** @brief Opens the SQLite index connection and starts the writer thread. Idempotent. */
    void Start();

    /** @brief Drains pending items, closes the SQLite connection, and joins the writer thread. Idempotent. */
    void Stop();

    /** @brief Enqueues a write request into the lock-free SPSC ring. Returns false when full. */
    [[nodiscard]] bool Enqueue(const IndexWriteRequest& request) noexcept;

    /** @brief Blocks until all previously enqueued items have been committed to SQLite. */
    void FlushNow();

    /** @brief Returns the number of SQLite ApplyBatch transactions completed so far. */
    [[nodiscard]] int64_t CompletedBatchCount() const noexcept;

    /** @brief Returns the total number of deduplicated asset items applied to SQLite. */
    [[nodiscard]] int64_t TotalItemsApplied() const noexcept;

private:
    static constexpr uint32_t k_RingCapacity = 1024u;

    void workerLoop();
    void drainAndApplyBatch(AssetIndex& index, bool allow_coalesce);

    const Committer& committer;
    const TypeRegistry& registry;
    std::filesystem::path dbPath;
    SpscRing<IndexWriteRequest, k_RingCapacity> ring;
    std::atomic<uint32_t> wakeCounter{ 0u };
    std::atomic<uint64_t> flushRequestedSeq{ 0u };
    std::atomic<uint64_t> flushCompletedSeq{ 0u };
    std::atomic<int64_t> completedBatchCount{ 0 };
    std::atomic<int64_t> totalItemsApplied{ 0 };
    std::atomic<bool> running{ false };
    std::atomic<bool> stopping{ false };
    std::thread workerThread;
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_INDEX_WRITER_HPP
