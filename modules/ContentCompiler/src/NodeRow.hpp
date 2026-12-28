#pragma once
#ifndef DIAMOND_DOGS_CC_NODE_ROW_HPP
#define DIAMOND_DOGS_CC_NODE_ROW_HPP
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include <cstdint>
#include <vector>

namespace cc
{
    enum class NodeState : uint8_t
    {
        Invalid = 0,
        Idle,
        Waiting,
        // In Executor::memoryQueue with no unresolved input and no coroutine yet.
        Queued,
        // Spawned on scheduler, awaiting coroutine start.
        Ready,
        Running,
        // Run() has ended and the outputs exist, but the GPU does not have the work yet, so it can still fail.
        Recorded,
        Succeeded,
        Failed,
    };

    // Whether ArtifactStore has the outputs of a Succeeded row.
    enum class StoreState : uint8_t
    {
        Invalid = 0,
        NotStored,
        // The row keeps its outputs until the write ends.
        Writing,
        Stored,
        WriteFailed,
    };

    struct NodeRow
    {
        NodeState State{ NodeState::Idle };
        // Active roots plus Waiting/Queued/Ready/Running dependent edges.
        int32_t Wanted{ 0 };
        // Unfinished input edges (Kahn in-degree).
        int32_t Unresolved{ 0 };
        // One entry per edge of an unfinished row. EarlyDependents no longer wait for a Recorded row (GpuInputUse), and
        // still fail with it. Each one stays on the list until it releases its inputs.
        std::vector<RecipeId> Dependents;
        std::vector<RecipeId> EarlyDependents;
        Transience Strongest{ Transience::Invalid };
        // Populated when Recorded or Succeeded; owned in Executor::artifacts.
        std::vector<ArtifactRef> Outputs;
        StoreState Store{ StoreState::NotStored };
        ContentError Error;
        // Valid only while Running (points into the active coroutine frame).
        Context* Run{ nullptr };
        uint64_t OutputBytes{ 0 };
        // Intrusive LRU links for Executor's list of results that nobody wants.
        RecipeId OlderUnused;
        RecipeId NewerUnused;
        bool IsUnused{ false };
    };
}

#endif // !DIAMOND_DOGS_CC_NODE_ROW_HPP
