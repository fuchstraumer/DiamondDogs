#include "MemoryQueue.hpp"
#include "ContentTypes.hpp"
#include "system/MemoryInfo.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace
{
    constexpr uint64_t k_ReservedPartOfRam = 8;
    constexpr std::array<uint64_t cc::MemoryAmounts::*, 2> k_Amounts
    {
        &cc::MemoryAmounts::GpuBytes,
        &cc::MemoryAmounts::RamBytes,
    };

    void AddTo(cc::MemoryAmounts& sum, const cc::MemoryAmounts& added) noexcept;
}

namespace cc
{

uint64_t DefaultRamBudget(const foundation::system::SystemMemory& memory) noexcept
{
    const uint64_t available = std::min(memory.AvailableRamBytes, memory.AvailableCommitBytes);
    const uint64_t reserved = memory.TotalRamBytes / k_ReservedPartOfRam;

    return available > reserved ? available - reserved : 0;
}

void MemoryQueue::SetGpuBudget(uint64_t bytes) noexcept
{
    budget.GpuBytes = bytes;
}

void MemoryQueue::SetRamBudget(uint64_t bytes) noexcept
{
    budget.RamBytes = bytes;
}

void MemoryQueue::Add(RecipeId recipe, const MemoryAmounts& need)
{
    assert(!need.IsZero() && "a run that needs no memory does not queue");

    waiting.push_back(Entry{ recipe, need, nextOrder });
    ++nextOrder;
}

void MemoryQueue::Remove(RecipeId recipe)
{
    const auto found = std::ranges::find(waiting, recipe, &Entry::Recipe);
    assert(found != waiting.end() && "the run is not in the queue");

    waiting.erase(found);
}

std::optional<RecipeId> MemoryQueue::TakeNext()
{
    const MemoryAmounts held = Held();
    // an amount is closed when the first run that waits for it would start later because a younger run took some
    std::array<bool, k_Amounts.size()> isClosed{};
    std::array<bool, k_Amounts.size()> hasFirst{};

    for (auto entry = waiting.begin(); entry != waiting.end(); ++entry)
    {
        bool canStart = true;

        for (size_t index = 0; index < k_Amounts.size(); ++index)
        {
            const bool needsIt = entry->Need.*k_Amounts[index] > 0;
            canStart = canStart && !(needsIt && isClosed[index]) && fitsBeside(held, entry->Need, k_Amounts[index]);
        }

        if (canStart)
        {
            return start(entry);
        }

        for (size_t index = 0; index < k_Amounts.size(); ++index)
        {
            if (entry->Need.*k_Amounts[index] > 0 && !hasFirst[index])
            {
                hasFirst[index] = true;
                isClosed[index] = !isHeldBackByOlderRuns(*entry);
            }
        }
    }

    return std::nullopt;
}

void MemoryQueue::Release(RecipeId recipe)
{
    std::erase_if(holding, [recipe](const Entry& entry)
    {
        return entry.Recipe == recipe;
    });
}

bool MemoryQueue::HasWaiting() const noexcept
{
    return !waiting.empty();
}

MemoryAmounts MemoryQueue::Held() const noexcept
{
    MemoryAmounts held;

    for (const Entry& entry : holding)
    {
        AddTo(held, entry.Need);
    }

    return held;
}

bool MemoryQueue::fitsBeside(const MemoryAmounts& held, const MemoryAmounts& need,
                             uint64_t MemoryAmounts::* amount) const noexcept
{
    const uint64_t heldBytes = held.*amount;
    const uint64_t neededBytes = need.*amount;
    const uint64_t budgetBytes = budget.*amount;

    // a run larger than the budget still starts, but alone
    if (neededBytes == 0 || heldBytes == 0)
    {
        return true;
    }

    // a sum could wrap, because a kind may state any number
    return heldBytes <= budgetBytes && neededBytes <= budgetBytes - heldBytes;
}

bool MemoryQueue::isHeldBackByOlderRuns(const Entry& entry) const noexcept
{
    MemoryAmounts heldByOlder;

    for (const Entry& holder : holding)
    {
        if (holder.Order < entry.Order)
        {
            AddTo(heldByOlder, holder.Need);
        }
    }

    return std::ranges::any_of(k_Amounts, [&](uint64_t MemoryAmounts::* amount)
    {
        return !fitsBeside(heldByOlder, entry.Need, amount);
    });
}

RecipeId MemoryQueue::start(std::vector<Entry>::iterator entry)
{
    const Entry started = *entry;
    waiting.erase(entry);
    holding.push_back(started);

    return started.Recipe;
}

}

namespace
{
    void AddTo(cc::MemoryAmounts& sum, const cc::MemoryAmounts& added) noexcept
    {
        for (uint64_t cc::MemoryAmounts::* const amount : k_Amounts)
        {
            sum.*amount += added.*amount;
        }
    }
}
