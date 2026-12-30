#include "verity/EpochReclaimer.hpp"
#include <algorithm>
#include <cassert>

namespace vy
{
EpochReclaimer::~EpochReclaimer()
{
    for (const ReaderSlot& slot : slots)
    {
        assert(slot.ActiveEpoch.load(std::memory_order_acquire) == k_InactiveEpoch);
        assert(!slot.Claimed.load(std::memory_order_acquire));
    }

    for (const RetiredEntry& entry : retired)
    {
        if (entry.Destroy != nullptr && entry.Object != nullptr)
        {
            entry.Destroy(entry.Object);
        }
    }

    retired.clear();
}

int32_t EpochReclaimer::AcquireSlot() noexcept
{
    for (int32_t index = 0; index < k_MaxEpochReaders; ++index)
    {
        bool expected = false;

        if (slots[static_cast<size_t>(index)].Claimed.compare_exchange_strong(
                expected,
                true,
                std::memory_order_acq_rel,
                std::memory_order_relaxed))
        {
            return index;
        }
    }

    assert(false && "EpochReclaimer: all reader slots are exhausted");
    return -1;
}

void EpochReclaimer::ReleaseSlot(int32_t slot_index) noexcept
{
    assert(slot_index >= 0 && slot_index < k_MaxEpochReaders);
    ReaderSlot& slot = slots[static_cast<size_t>(slot_index)];
    slot.ActiveEpoch.store(k_InactiveEpoch, std::memory_order_release);
    slot.Claimed.store(false, std::memory_order_release);
}

void EpochReclaimer::PinEpoch(int32_t slot_index, uint64_t epoch) noexcept
{
    assert(slot_index >= 0 && slot_index < k_MaxEpochReaders);
    slots[static_cast<size_t>(slot_index)].ActiveEpoch.store(epoch, std::memory_order_seq_cst);
}

void EpochReclaimer::UnpinEpoch(int32_t slot_index) noexcept
{
    assert(slot_index >= 0 && slot_index < k_MaxEpochReaders);
    slots[static_cast<size_t>(slot_index)].ActiveEpoch.store(k_InactiveEpoch, std::memory_order_release);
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

    for (const ReaderSlot& slot : slots)
    {
        const uint64_t epoch = slot.ActiveEpoch.load(std::memory_order_seq_cst);

        if (epoch < minEpoch)
        {
            minEpoch = epoch;
        }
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
