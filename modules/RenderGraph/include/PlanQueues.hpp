#pragma once
#ifndef DIAMOND_DOGS_LOOM_PLAN_QUEUES_HPP
#define DIAMOND_DOGS_LOOM_PLAN_QUEUES_HPP
#include "FramePlan.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// PlanQueues.cpp: async compute. Cuts one Tick's work into segments per queue, so that a cross-queue hazard becomes a
// timeline wait at a segment start. Barriers stay as PlanBarriers planned them; each goes to the lanes that use its copy.
namespace loom
{
    class CompiledGraph;

    // The last accesses of one copy (or of the LoomFrame buffer), as segment timeline values, carried from Tick to Tick.
    // WriteValue 0: no write yet. ReadValues: the last read on each lane since the write.
    struct CopyQueueSync
    {
        QueueLane WriteLane{ QueueLane::Graphics };
        uint64_t WriteValue{ 0u };
        std::array<uint64_t, k_QueueLaneCount> ReadValues{ 0u, 0u };
    };

    // NextValues: the value that each lane's next segment signals. Copies: one entry per copy, then one for LoomFrame.
    struct QueueSyncState
    {
        std::array<uint64_t, k_QueueLaneCount> NextValues{ 1u, 1u };
        std::vector<CopyQueueSync> Copies;
    };

    // What the backend knows that the plan does not. PassLanes[pass]: the lane each pass runs on (Graphics for every
    // pass when there is no compute queue). ReadsFrameConstants[pass]: 1 when the pass binds LoomFrame.
    // WritesFrameConstants: the graphics lane writes LoomFrame at frame start. FrameStartWrites: the copies that the
    // graphics lane writes at frame start, before the clears (the debug poison fills).
    struct QueueInputs
    {
        std::span<const QueueLane> PassLanes;
        std::span<const uint8_t> ReadsFrameConstants;
        bool WritesFrameConstants{ false };
        std::span<const int32_t> FrameStartWrites;
    };

    // Sizes `state` and the plan's scratch for the graph.
    void PrepareQueueSync(const CompiledGraph& compiled, QueueSyncState& state, FramePlan& plan);

    // Call after PlanBarriers, once per submitted frame. Fills Segments, RunSegments, BarrierSegments and the first and
    // last segment of each lane, and moves `state` to the state after them. The graphics lane always has a segment:
    // its first one holds the frame-start work (LoomFrame, the poison fills, the clears), and its last one the frame-end
    // batch. A segment waits only on segments that come before it in this plan or in an earlier Tick, so no submit
    // order can deadlock.
    void PlanQueues(const CompiledGraph& compiled, const QueueInputs& inputs, int64_t frame_index, QueueSyncState& state,
                    FramePlan& plan);

}

#endif // !DIAMOND_DOGS_LOOM_PLAN_QUEUES_HPP
