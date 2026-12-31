#include "verity/EpochReclaimer.hpp"
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>

namespace vy
{
EpochReclaimer::~EpochReclaimer()
{
    const SlotBlock* block = &headBlock;

    while (block != nullptr)
    {
        for (const ReaderSlot& slot : block->Slots)
        {
            assert(slot.ActiveEpoch.load(std::memory_order_acquire) == k_InactiveEpoch);
            assert(!slot.Claimed.load(std::memory_order_acquire));
        }

        block = block->Next.load(std::memory_order_relaxed);
    }

    for (const RetiredEntry& entry : retired)
    {
        if (entry.Destroy != nullptr && entry.Object != nullptr)
        {
            entry.Destroy(entry.Object);
        }
    }

    retired.clear();

    SlotBlock* heapBlock = headBlock.Next.load(std::memory_order_relaxed);

    while (heapBlock != nullptr)
    {
        SlotBlock* next = heapBlock->Next.load(std::memory_order_relaxed);
        delete heapBlock;
        heapBlock = next;
    }

    headBlock.Next.store(nullptr, std::memory_order_relaxed);
}

ReaderSlot* EpochReclaimer::AcquireSlot() noexcept
{
    SlotBlock* block = &headBlock;

    while (true)
    {
        for (ReaderSlot& slot : block->Slots)
        {
            bool expected = false;

            if (slot.Claimed.compare_exchange_strong(
                    expected,
                    true,
                    std::memory_order_acq_rel,
                    std::memory_order_relaxed))
            {
                return &slot;
            }
        }

        SlotBlock* next = block->Next.load(std::memory_order_acquire);

        if (next == nullptr)
        {
            SlotBlock* fresh = new SlotBlock{};
            fresh->Slots[0].Claimed.store(true, std::memory_order_relaxed);
            SlotBlock* expectedNull = nullptr;

            if (block->Next.compare_exchange_strong(
                    expectedNull,
                    fresh,
                    std::memory_order_acq_rel,
                    std::memory_order_acquire))
            {
                return &fresh->Slots[0];
            }

            delete fresh;
            block = expectedNull;
        }
        else
        {
            block = next;
        }
    }
}

void EpochReclaimer::ReleaseSlot(ReaderSlot* slot) noexcept
{
    assert(slot != nullptr);
    slot->ActiveEpoch.store(k_InactiveEpoch, std::memory_order_release);
    slot->Claimed.store(false, std::memory_order_release);
}

void EpochReclaimer::PinEpoch(ReaderSlot* slot, uint64_t epoch) noexcept
{
    assert(slot != nullptr);
    slot->ActiveEpoch.store(epoch, std::memory_order_seq_cst);
}

void EpochReclaimer::UnpinEpoch(ReaderSlot* slot) noexcept
{
    assert(slot != nullptr);
    slot->ActiveEpoch.store(k_InactiveEpoch, std::memory_order_release);
}

void EpochReclaimer::Retire(uint64_t retired_at_epoch, void* object, void (*destroy)(void*) noexcept)
{
    if (object == nullptr || destroy == nullptr)
    {
        return;
    }

    retired.push_back(RetiredEntry
    {
        .RetiredAtEpoch = retired_at_epoch,
        .Object = object,
        .Destroy = destroy,
    });
}

uint64_t EpochReclaimer::MinActiveEpoch() const noexcept
{
    uint64_t minEpoch = k_InactiveEpoch;
    const SlotBlock* block = &headBlock;

    while (block != nullptr)
    {
        for (const ReaderSlot& slot : block->Slots)
        {
            const uint64_t epoch = slot.ActiveEpoch.load(std::memory_order_seq_cst);

            if (epoch < minEpoch)
            {
                minEpoch = epoch;
            }
        }

        block = block->Next.load(std::memory_order_acquire);
    }

    return minEpoch;
}

int32_t EpochReclaimer::Reclaim() noexcept
{
    if (retired.empty())
    {
        return 0;
    }

    const uint64_t minEpoch = MinActiveEpoch();
    const int32_t entryCount = static_cast<int32_t>(retired.size());
    int32_t reclaimedCount = 0;
    int32_t writeIndex = 0;

    for (int32_t readIndex = 0; readIndex < entryCount; ++readIndex)
    {
        RetiredEntry& entry = retired[static_cast<size_t>(readIndex)];

        if (entry.RetiredAtEpoch < minEpoch)
        {
            entry.Destroy(entry.Object);
            ++reclaimedCount;
        }
        else
        {
            if (writeIndex != readIndex)
            {
                retired[static_cast<size_t>(writeIndex)] = entry;
            }

            ++writeIndex;
        }
    }

    retired.resize(static_cast<size_t>(writeIndex));
    return reclaimedCount;
}

int32_t EpochReclaimer::PendingRetiredCount() const noexcept
{
    return static_cast<int32_t>(retired.size());
}
} // namespace vy
