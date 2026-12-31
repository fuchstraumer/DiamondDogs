#pragma once
#ifndef DIAMOND_DOGS_VERITY_EPOCH_RECLAIMER_HPP
#define DIAMOND_DOGS_VERITY_EPOCH_RECLAIMER_HPP
#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <vector>

namespace vy
{
/** @brief Maximum number of concurrent reader slots tracked by an EpochReclaimer. */
inline constexpr int32_t k_MaxEpochReaders = 64;

/** @brief Sentinel epoch stored in slots that are not currently pinning any snapshot. */
inline constexpr uint64_t k_InactiveEpoch = std::numeric_limits<uint64_t>::max();

/** @brief Cache-line-isolated reader slot in the LMDB-style epoch table. */
struct alignas(64) ReaderSlot
{
    std::atomic<uint64_t> ActiveEpoch{ k_InactiveEpoch };
    std::atomic<bool> Claimed{ false };
};

/** @brief Lock-free epoch-based reclamation table for immutable snapshots.
 *  Reader methods are thread-safe across any number of concurrent readers using linked blocks of
 *  k_MaxEpochReaders slots; Retire, Reclaim, and PendingRetiredCount are called only by the committer thread. */
class EpochReclaimer
{
public:
    EpochReclaimer() noexcept = default;
    ~EpochReclaimer();

    EpochReclaimer(const EpochReclaimer&) = delete;
    EpochReclaimer& operator=(const EpochReclaimer&) = delete;
    EpochReclaimer(EpochReclaimer&&) = delete;
    EpochReclaimer& operator=(EpochReclaimer&&) = delete;

    /** @brief Claims a free reader slot with a CAS loop, allocating a new block when existing blocks are full. */
    [[nodiscard]] ReaderSlot* AcquireSlot() noexcept;

    /** @brief Unpins and releases a previously claimed reader slot. */
    void ReleaseSlot(ReaderSlot* slot) noexcept;

    /** @brief Pins an epoch in the given slot with sequential consistency. */
    void PinEpoch(ReaderSlot* slot, uint64_t epoch) noexcept;

    /** @brief Clears the pinned epoch in the given slot. */
    void UnpinEpoch(ReaderSlot* slot) noexcept;

    /** @brief Queues an object for destruction once all readers have moved past retired_at_epoch. */
    void Retire(uint64_t retired_at_epoch, void* object, void (*destroy)(void*) noexcept);

    /** @brief Typed wrapper around Retire that deletes a const T pointer. */
    template<typename T>
    void RetireObject(uint64_t retired_at_epoch, const T* object)
    {
        if (object == nullptr)
        {
            return;
        }

        Retire(retired_at_epoch, const_cast<T*>(object), &destroyTyped<T>);
    }

    /** @brief Returns the minimum active epoch across all slots, or k_InactiveEpoch when none are pinned. */
    [[nodiscard]] uint64_t MinActiveEpoch() const noexcept;

    /** @brief Destroys every retired object with RetiredAtEpoch < MinActiveEpoch() and returns the count. */
    int32_t Reclaim() noexcept;

    /** @brief Returns the number of retired objects awaiting reclamation. */
    [[nodiscard]] int32_t PendingRetiredCount() const noexcept;

private:
    struct RetiredEntry
    {
        uint64_t RetiredAtEpoch{ 0 };
        void* Object{ nullptr };
        void (*Destroy)(void*) noexcept { nullptr };
    };

    template<typename T>
    static void destroyTyped(void* object) noexcept
    {
        delete static_cast<T*>(object);
    }

    struct SlotBlock
    {
        std::array<ReaderSlot, k_MaxEpochReaders> Slots{};
        std::atomic<SlotBlock*> Next{ nullptr };
    };

    SlotBlock headBlock{};
    std::vector<RetiredEntry> retired;
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_EPOCH_RECLAIMER_HPP
