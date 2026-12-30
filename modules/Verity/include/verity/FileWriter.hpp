#pragma once
#ifndef DIAMOND_DOGS_VERITY_FILE_WRITER_HPP
#define DIAMOND_DOGS_VERITY_FILE_WRITER_HPP
#include "containers/SpscRing.hpp"
#include "verity/VerityIds.hpp"
#include <atomic>
#include <cstdint>
#include <filesystem>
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

struct FileWrittenAck
{
    AssetId Id{};
    BlobDigest WrittenHash{};
    uint64_t WrittenRevision{ 0 };
    uint8_t WasDelete{ 0 };
    uint8_t Padding[7]{};
};
static_assert(std::is_trivially_copyable_v<FileWrittenAck>);

using FileWrittenAckFn = void (*)(void* user_data, const FileWrittenAck& ack);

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

private:
    void runLoop();
    void signalWake() noexcept;
    void waitForWake(int32_t timeout_ms) noexcept;

    const Committer& committer;
    std::filesystem::path assetsRoot;
    int32_t debounceMs{ 0 };
    std::atomic<FileWrittenAckFn> ackCallback{ nullptr };
    std::atomic<void*> ackUserData{ nullptr };
    SpscRing<FileWriteRequest, 1024> requestRing;
    std::atomic<bool> stopRequested{ false };
    std::atomic<bool> running{ false };
    std::atomic<uint64_t> requestedFlushSeq{ 0 };
    std::atomic<uint64_t> completedFlushSeq{ 0 };
    std::atomic<int64_t> completedWrites{ 0 };
    void* wakeHandle{ nullptr };
#if !defined(_WIN32)
    void* wakeWriteHandle{ nullptr };
#endif
    std::thread writerThread;
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_FILE_WRITER_HPP
