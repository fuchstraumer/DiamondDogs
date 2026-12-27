#pragma once
#ifndef DIAMOND_DOGS_CC_GPU_MEMORY_QUEUE_HPP
#define DIAMOND_DOGS_CC_GPU_MEMORY_QUEUE_HPP
#include "ContentTypes.hpp"
#include <cstdint>
#include <optional>
#include <vector>

namespace cc
{

/** Decides which of the runs that need GPU memory may start, so that the runs in progress fit a budget together.
 * Single-threaded, and starts nothing itself: the executor calls TakeNext() after every other call. */
class GpuMemoryQueue
{
public:
    /** Runs that already hold memory keep it, also when they no longer fit. */
    void SetBudget(uint64_t bytes) noexcept;

    /** Adds a run to the end of the queue. */
    void Add(RecipeId recipe, uint64_t bytes);
    /** Removes a run that has not started. */
    void Remove(RecipeId recipe);

    /** Returns the next run that may start, which then holds its memory until Release(). A run larger than the whole
     * budget starts when no other run holds memory. */
    [[nodiscard]] std::optional<RecipeId> TakeNext();
    /** Does nothing for a run that holds no memory. */
    void Release(RecipeId recipe);

    [[nodiscard]] uint64_t HeldBytes() const noexcept;

private:
    struct Entry
    {
        RecipeId Recipe;
        uint64_t Bytes{ 0 };
        // position in the order of Add() calls. a run that started before an older one has passed it
        uint64_t Order{ 0 };
    };

    [[nodiscard]] bool fitsBeside(uint64_t held_bytes, uint64_t bytes) const noexcept;
    [[nodiscard]] bool isHeldBackByOlderRuns(const Entry& entry) const noexcept;
    [[nodiscard]] std::optional<RecipeId> start(std::vector<Entry>::iterator entry);

    // oldest first
    std::vector<Entry> waiting;
    std::vector<Entry> holding;
    uint64_t budget{ 0 };
    uint64_t nextOrder{ 0 };
};

}

#endif // !DIAMOND_DOGS_CC_GPU_MEMORY_QUEUE_HPP
