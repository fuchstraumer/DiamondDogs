#pragma once
#ifndef DIAMOND_DOGS_VERITY_FILE_WRITER_HPP
#define DIAMOND_DOGS_VERITY_FILE_WRITER_HPP
#include "containers/SpscRing.hpp"
#include "threading/WakeEvent.hpp"
#include "verity/VerityIds.hpp"
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <thread>
#include <type_traits>

namespace vy
{
class Committer;

struct FileWriteRequest
{
    AssetId Id{};
    uint64_t RevisionValue{ 0 };
    uint8_t IsDelete{ 0 };
    uint8_t Padding[7]{};
};
static_assert(std::is_trivially_copyable_v<FileWriteRequest>);

enum class FileWritePhase : uint8_t
{
    Invalid = 0,
    PreWrite = 1,
    PostWriteSuccess = 2,
    PostWriteFailed = 3,
    PostDeleteSuccess = 4,
};

static constexpr int32_t k_MaxAckDiskPathLen{ 256 };

struct FileWrittenAck
{
    AssetId Id{};
    BlobDigest PreviousHash{};
    BlobDigest WrittenHash{};
    uint64_t WrittenRevision{ 0 };
    FileWritePhase Phase{ FileWritePhase::Invalid };
    uint8_t WasDelete{ 0 };
    uint16_t DiskPathLength{ 0 };
    uint8_t Padding[4]{};
    char DiskPath[k_MaxAckDiskPathLen]{};
};
static_assert(std::is_trivially_copyable_v<FileWrittenAck>);

using FileWrittenAckFn = void (*)(void* user_data, const FileWrittenAck& ack);
using FileWriteErrorFn = void (*)(void* user_data,
                                  const AssetId& id,
                                  std::string_view disk_path,
                                  std::string_view message);

/** @brief Debounced background writer that atomically persists committed asset snapshots to disk. */
class FileWriter
{
public:
    FileWriter(const Committer& _committer,
               std::filesystem::path assets_root,
               int32_t debounce_ms);
    ~FileWriter();

    FileWriter(const FileWriter&) = delete;
    FileWriter& operator=(const FileWriter&) = delete;

    /** @brief Registers a callback invoked on the writer thread after each write or delete completes. */
    void SetAckCallback(FileWrittenAckFn callback, void* user_data) noexcept;

    /** @brief Registers a callback invoked on the writer thread when a write or delete fails. */
    void SetErrorCallback(FileWriteErrorFn callback, void* user_data) noexcept;

    /** @brief Starts the writer thread. Idempotent. */
    void Start();

    /** @brief Flushes pending entries and stops the writer thread. Idempotent. */
    void Stop();

    /** @brief Queues an asset write or delete request from the single producer thread. */
    [[nodiscard]] bool Enqueue(const FileWriteRequest& request) noexcept;

    /** @brief Forces immediate persistence of all queued and pending writes and waits for completion. */
    void FlushNow();

    /** @brief Returns the total number of completed write and delete operations. */
    [[nodiscard]] int64_t CompletedWriteCount() const noexcept;

    /** @brief Returns true when any write or delete operations remain pending or awaiting retry. */
    [[nodiscard]] bool HasPendingWrites() const noexcept;

    /** @brief Returns the number of write or delete operations currently pending or awaiting retry. */
    [[nodiscard]] int64_t PendingWriteCount() const noexcept;

    /** @brief Returns the total number of failed write and delete attempts. */
    [[nodiscard]] int64_t FailedWriteCount() const noexcept;

private:
    void runLoop();

    const Committer& committer;
    std::filesystem::path assetsRoot;
    int32_t debounceMs{ 0 };
    // todo-ship: Which of these can be combined into one atomic128, so that supported
    // platforms cut atomic ops in half?
    std::atomic<FileWrittenAckFn> ackCallback{ nullptr };
    std::atomic<void*> ackUserData{ nullptr };
    std::atomic<FileWriteErrorFn> errorCallback{ nullptr };
    std::atomic<void*> errorUserData{ nullptr };
    SpscRing<FileWriteRequest, 1024> requestRing;
    std::atomic<bool> stopRequested{ false };
    std::atomic<bool> running{ false };
    std::atomic<uint64_t> requestedFlushSeq{ 0 };
    std::atomic<uint64_t> completedFlushSeq{ 0 };
    std::atomic<int64_t> completedWrites{ 0 };
    std::atomic<int64_t> pendingWriteCount{ 0 };
    std::atomic<int64_t> failedWrites{ 0 };
    foundation::threading::WakeEvent wakeEvent;
    std::thread writerThread;
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_FILE_WRITER_HPP
