#pragma once
#ifndef DIAMOND_DOGS_CC_MEMORY_QUEUE_HPP
#define DIAMOND_DOGS_CC_MEMORY_QUEUE_HPP
#include "ContentTypes.hpp"
#include <cstdint>
#include <optional>
#include <vector>

namespace foundation::system
{
    struct SystemMemory;
}

namespace cc
{

/** Two amounts that are never exchanged for each other: a run that waits for one does not wait for the other. */
struct MemoryAmounts
{
    uint64_t GpuBytes{ 0 };
    uint64_t RamBytes{ 0 };

    [[nodiscard]] constexpr bool IsZero() const noexcept
    {
        return GpuBytes == 0 && RamBytes == 0;
    }
};

/** Returns the RAM that runs may use together: what is available now, less an eighth of the machine's RAM for
 * everything else. Read the numbers while no run holds RAM, or that memory is subtracted twice. */
[[nodiscard]] uint64_t DefaultRamBudget(const foundation::system::SystemMemory& memory) noexcept;

/** Decides which of the runs that need memory may start, so that the runs in progress fit both budgets together. A
 * run gets all that it needs or nothing, so two runs never wait for each other. Single-threaded, and starts nothing
 * itself: the executor calls TakeNext() after every other call. */
class MemoryQueue
{
public:
    /** Runs that already hold memory keep it, also when they no longer fit. */
    void SetGpuBudget(uint64_t bytes) noexcept;
    void SetRamBudget(uint64_t bytes) noexcept;

    /** Adds a run to the end of the queue. */
    void Add(RecipeId recipe, const MemoryAmounts& need);
    /** Removes a run that has not started. */
    void Remove(RecipeId recipe);

    /** Returns the next run that may start, which then holds its memory until Release(). A run that needs more than a
     * whole budget starts when no other run holds that memory. */
    [[nodiscard]] std::optional<RecipeId> TakeNext();
    /** Frees the memory of the oldest run of this recipe, or does nothing if none holds memory. A recipe can run again
     * while the GPU still works on its first run. */
    void Release(RecipeId recipe);

    [[nodiscard]] bool HasWaiting() const noexcept;
    [[nodiscard]] MemoryAmounts Held() const noexcept;

private:
    struct Entry
    {
        RecipeId Recipe;
        MemoryAmounts Need;
        // position in the order of Add() calls. a run that started before an older one has passed it
        uint64_t Order{ 0 };
    };

    // Compares one of the two amounts.
    [[nodiscard]] bool fitsBeside(const MemoryAmounts& held, const MemoryAmounts& need,
                                  uint64_t MemoryAmounts::* amount) const noexcept;
    [[nodiscard]] bool isHeldBackByOlderRuns(const Entry& entry) const noexcept;
    [[nodiscard]] RecipeId start(std::vector<Entry>::iterator entry);

    // oldest first
    std::vector<Entry> waiting;
    std::vector<Entry> holding;
    MemoryAmounts budget;
    uint64_t nextOrder{ 0 };
};

}

#endif // !DIAMOND_DOGS_CC_MEMORY_QUEUE_HPP
