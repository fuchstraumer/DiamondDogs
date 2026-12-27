#include "GpuMemoryQueue.hpp"
#include "ContentTypes.hpp"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <optional>
#include <vector>

namespace cc
{

void GpuMemoryQueue::SetBudget(uint64_t bytes) noexcept
{
    budget = bytes;
}

void GpuMemoryQueue::Add(RecipeId recipe, uint64_t bytes)
{
    assert(bytes > 0 && "a run that needs no memory does not queue");

    waiting.push_back(Entry{ recipe, bytes, nextOrder });
    ++nextOrder;
}

void GpuMemoryQueue::Remove(RecipeId recipe)
{
    const auto found = std::ranges::find(waiting, recipe, &Entry::Recipe);
    assert(found != waiting.end() && "the run is not in the queue");

    waiting.erase(found);
}

std::optional<RecipeId> GpuMemoryQueue::TakeNext()
{
    if (waiting.empty())
    {
        return std::nullopt;
    }

    const uint64_t held = HeldBytes();
    const auto fits = [this, held](const Entry& entry)
    {
        return fitsBeside(held, entry.Bytes);
    };
    const auto oldest = waiting.begin();

    if (holding.empty() || fits(*oldest))
    {
        return start(oldest);
    }

    // a smaller run may pass only while the oldest could not start anyway. otherwise a stream of small runs could
    // keep a large one waiting forever
    if (!isHeldBackByOlderRuns(*oldest))
    {
        return std::nullopt;
    }

    const auto smaller = std::ranges::find_if(waiting, fits);

    return smaller != waiting.end() ? start(smaller) : std::nullopt;
}

void GpuMemoryQueue::Release(RecipeId recipe)
{
    std::erase_if(holding, [recipe](const Entry& entry)
    {
        return entry.Recipe == recipe;
    });
}

uint64_t GpuMemoryQueue::HeldBytes() const noexcept
{
    uint64_t held = 0;

    for (const Entry& entry : holding)
    {
        held += entry.Bytes;
    }

    return held;
}

bool GpuMemoryQueue::fitsBeside(uint64_t held_bytes, uint64_t bytes) const noexcept
{
    // a sum could wrap, because a kind may state any number
    return held_bytes <= budget && bytes <= budget - held_bytes;
}

bool GpuMemoryQueue::isHeldBackByOlderRuns(const Entry& entry) const noexcept
{
    uint64_t olderBytes = 0;

    for (const Entry& holder : holding)
    {
        if (holder.Order < entry.Order)
        {
            olderBytes += holder.Bytes;
        }
    }

    return olderBytes > 0 && !fitsBeside(olderBytes, entry.Bytes);
}

std::optional<RecipeId> GpuMemoryQueue::start(std::vector<Entry>::iterator entry)
{
    const Entry started = *entry;
    waiting.erase(entry);
    holding.push_back(started);

    return started.Recipe;
}

}
