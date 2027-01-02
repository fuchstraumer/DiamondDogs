#include "tick/Submit.hpp"
#include "CommandBuffer.hpp"
#include "CompiledGraph.hpp"
#include "FramePlan.hpp"
#include "GpuTimers.hpp"
#include "GraphImpl.hpp"
#include "LoomFrame.hpp"
#include "Queue.hpp"
#include "ResourceFuture.hpp"
#include "RhiFlags.hpp"
#include "RhiHandle.hpp"
#include "RhiTypes.hpp"
#include "Semaphore.hpp"
#include "compile/CompiledData.hpp"
#include "record/Passes.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace loom
{

namespace
{

    size_t LaneIndex(QueueLane lane);

    // Records one command buffer per segment, in plan order, into graph.SegmentCommandBuffers
    bool RecordSegments(GraphImpl& graph, FrameSlotRuntime& slot, int32_t frame_slot, uint64_t signal_value);

    // A span over the semaphores pushed since `first`. SegmentSemaphores never grows past its reserve during a
    // submit, so the span stays valid.
    std::span<const rhi::SemaphoreSubmitInfo> SemaphoresSince(const GraphImpl& graph, size_t first);

    // One batch per segment, into GraphicsBatches and ComputeBatches. A lane's first segment also waits for the
    // lane's outside waits (and the acquires, on graphics); the graphics lane's last segment also signals each
    // acquired target's render-done semaphore.
    void BuildSegmentBatches(GraphImpl& graph);

    // The most semaphores one submit can push: two per segment and the join, every outside wait, every target
    size_t SemaphoresNeeded(const GraphImpl& graph);

    // Adds `blocks` to `merged`: a block of a later frame replaces it, a block of the same frame adds its scopes
    // Copies, not moves, so that `merged` and the taken blocks both keep their Timings capacity
    void MergeTimings(std::optional<rhi::GpuTimingBlock>& merged, const std::vector<rhi::GpuTimingBlock>& blocks);

    // One more semaphore wait for the submit. A second wait on the same timeline keeps the larger value: tickets only
    // grow, so the larger one covers the smaller.
    void AddWait(std::vector<rhi::SemaphoreSubmitInfo>& waits, const rhi::GpuWait& wait);

    // CC-R2: every row a running pass uses that is Created and not Complete waits for its completion, from any
    // timeline, and each supplier wait that is pending on the lane goes in too (and into graph.SubmittedWaits). One wait
    // per semaphore, at the highest value. With a lane, only the runs on that lane count, and the
    // acquired targets only on the graphics lane.
    void GatherWaits(GraphImpl& graph, std::optional<QueueLane> lane, std::vector<rhi::SemaphoreSubmitInfo>& waits);

}

bool SubmitFrame(GraphImpl& graph, int32_t frame_slot, uint64_t signal_value)
{
    FrameSlotRuntime& slot = graph.FrameSlots[frame_slot];
    graph.SubmittedWaits.clear();
    GatherWaits(graph, std::nullopt, graph.WaitScratch);

    if (slot.Pool.Reset().IsFailure())
    {
        return false;
    }

    rhi::CommandBuffer commandBuffer(slot.Pool.GetCommandBuffer(0u));

    if (commandBuffer.Begin().IsFailure())
    {
        return false;
    }

    const bool recorded = RecordFrame(graph, commandBuffer, frame_slot, signal_value, -1);

    if (commandBuffer.End().IsFailure() || !recorded)
    {
        return false;
    }

    // the timeline, and each acquired target's render-done semaphore for its present
    std::array<rhi::SemaphoreSubmitInfo, k_LoomMaxFrameTargets + 1u> signals
    {
        rhi::SemaphoreSubmitInfo{ graph.Timeline.Handle(), signal_value, rhi::PipelineStage::AllCommands },
        rhi::SemaphoreSubmitInfo{ rhi::BinarySemaphoreHandle{}, rhi::PipelineStage::AllCommands },
        rhi::SemaphoreSubmitInfo{ rhi::BinarySemaphoreHandle{}, rhi::PipelineStage::AllCommands },
        rhi::SemaphoreSubmitInfo{ rhi::BinarySemaphoreHandle{}, rhi::PipelineStage::AllCommands },
        rhi::SemaphoreSubmitInfo{ rhi::BinarySemaphoreHandle{}, rhi::PipelineStage::AllCommands },
    };

    size_t signalCount = 1u;

    for (const TargetRuntime& target : graph.Targets)
    {
        if (target.Acquired.has_value() && target.Acquired->RenderDone.IsValid())
        {
            signals[signalCount] = rhi::SemaphoreSubmitInfo{ target.Acquired->RenderDone, rhi::PipelineStage::AllCommands };
            ++signalCount;
        }
    }

    const rhi::CommandBufferHandle commandBufferHandle = commandBuffer.Handle();

    const rhi::SubmitInfo submit
    {
        std::span<const rhi::SemaphoreSubmitInfo>{ graph.WaitScratch },
        std::span<const rhi::CommandBufferHandle>{ &commandBufferHandle, 1u },
        std::span<const rhi::SemaphoreSubmitInfo>{ signals.data(), signalCount }
    };

    return rhi::QueueSubmit(graph.Queue, submit).IsSuccess();
}

bool SubmitSegments(GraphImpl& graph, int32_t frame_slot, uint64_t signal_value)
{
    FrameSlotRuntime& slot = graph.FrameSlots[frame_slot];
    graph.SubmittedWaits.clear();
    GatherWaits(graph, QueueLane::Graphics, graph.WaitScratch);
    GatherWaits(graph, QueueLane::Compute, graph.ComputeWaitScratch);

    if (slot.Pool.Reset().IsFailure() || slot.ComputePool->Reset().IsFailure())
    {
        return false;
    }

    if (!RecordSegments(graph, slot, frame_slot, signal_value))
    {
        return false;
    }

    graph.SegmentSemaphores.clear();
    graph.SegmentSemaphores.reserve(SemaphoresNeeded(graph));
    graph.GraphicsBatches.clear();
    graph.ComputeBatches.clear();
    BuildSegmentBatches(graph);

    // the join: no command buffer; waits for the compute lane's last segment, then signals the frame's value
    const size_t firstWait = graph.SegmentSemaphores.size();
    const int32_t lastCompute = graph.Plan.LastSegments[LaneIndex(QueueLane::Compute)];

    if (lastCompute >= 0)
    {
        graph.SegmentSemaphores.emplace_back(graph.ComputeSegments->Handle(), graph.Plan.Segments[lastCompute].Value,
                                             rhi::PipelineStage::AllCommands);
    }

    const std::span<const rhi::SemaphoreSubmitInfo> joinWaits = SemaphoresSince(graph, firstWait);
    const size_t firstSignal = graph.SegmentSemaphores.size();
    graph.SegmentSemaphores.emplace_back(graph.Timeline.Handle(), signal_value, rhi::PipelineStage::AllCommands);
    graph.GraphicsBatches.push_back(rhi::SubmitInfo{ joinWaits, {}, SemaphoresSince(graph, firstSignal) });

    // a graphics segment may wait for a compute value that is submitted after it: timeline semaphores allow that
    if (rhi::QueueSubmit(graph.Queue, std::span<const rhi::SubmitInfo>{ graph.GraphicsBatches }).IsFailure())
    {
        return false;
    }

    if (graph.ComputeBatches.empty())
    {
        return true;
    }

    return rhi::QueueSubmit(graph.ComputeQueue, std::span<const rhi::SubmitInfo>{ graph.ComputeBatches }).IsSuccess();
}

void DropSubmittedWaits(GraphImpl& graph)
{
    const auto isPending = [](bool pending)
    {
        return pending;
    };

    const bool lanes = graph.ComputeQueue.IsValid();

    for (UploadWait& upload : graph.UploadWaits)
    {
        for (size_t lane = 0u; lane < k_QueueLaneCount; ++lane)
        {
            // the test that GatherWaits made
            const bool submitted = !lanes || graph.Plan.FirstSegments[lane] >= 0;
            upload.Pending[lane] = upload.Pending[lane] && !submitted;
        }
    }

    for (const SubmittedWait& submitted : graph.SubmittedWaits)
    {
        RowRuntime& row = graph.Rows[submitted.Row];
        row.SupplierWaitPending[LaneIndex(submitted.Lane)] = false;

        if (row.SupplierWait.Value != 0u && std::ranges::none_of(row.SupplierWaitPending, isPending))
        {
            row.SupplierWait = rhi::GpuWait{};
            --graph.SupplierWaitRows;
        }
    }
}

void CollectTimings(GraphImpl& graph, uint64_t completed)
{
    if (!graph.Timers.has_value())
    {
        return;
    }

    graph.Timers->Collect(completed + 1u);

    if (!graph.ComputeTimers.has_value())
    {
        return;
    }

    // graphics first, so that a frame's merged scopes list the graphics lane, then the compute lane
    graph.ComputeTimers->Collect(completed + 1u);
    graph.Timers->TakeCompleted(graph.TakenTimings);
    MergeTimings(graph.MergedTimings, graph.TakenTimings);
    graph.ComputeTimers->TakeCompleted(graph.TakenTimings);
    MergeTimings(graph.MergedTimings, graph.TakenTimings);
}

namespace
{

    size_t LaneIndex(QueueLane lane)
    {
        return static_cast<size_t>(lane);
    }

    bool RecordSegments(GraphImpl& graph, FrameSlotRuntime& slot, int32_t frame_slot, uint64_t signal_value)
    {
        const FramePlan& plan = graph.Plan;
        graph.SegmentCommandBuffers.clear();
        std::array<uint32_t, k_QueueLaneCount> used{ 0u, 0u };

        for (int32_t segment = 0; segment < static_cast<int32_t>(plan.Segments.size()); ++segment)
        {
            const QueueLane lane = plan.Segments[segment].Lane;
            uint32_t& next = used[LaneIndex(lane)];

            if (next >= graph.SegmentBuffers)
            {
                return false;
            }

            rhi::CommandPool& pool = lane == QueueLane::Graphics ? slot.Pool : *slot.ComputePool;
            rhi::CommandBuffer commandBuffer(pool.GetCommandBuffer(next));
            ++next;

            if (commandBuffer.Begin().IsFailure())
            {
                return false;
            }

            const bool recorded = RecordFrame(graph, commandBuffer, frame_slot, signal_value, segment);

            if (commandBuffer.End().IsFailure() || !recorded)
            {
                return false;
            }

            graph.SegmentCommandBuffers.push_back(commandBuffer.Handle());
        }

        return true;
    }

    std::span<const rhi::SemaphoreSubmitInfo> SemaphoresSince(const GraphImpl& graph, size_t first)
    {
        return std::span<const rhi::SemaphoreSubmitInfo>{ graph.SegmentSemaphores.data() + first,
                                                          graph.SegmentSemaphores.size() - first };
    }

    void BuildSegmentBatches(GraphImpl& graph)
    {
        const FramePlan& plan = graph.Plan;

        for (int32_t segment = 0; segment < static_cast<int32_t>(plan.Segments.size()); ++segment)
        {
            const QueueSegment& planned = plan.Segments[segment];
            const bool graphics = planned.Lane == QueueLane::Graphics;
            const size_t firstWait = graph.SegmentSemaphores.size();

            if (segment == plan.FirstSegments[LaneIndex(planned.Lane)])
            {
                const std::vector<rhi::SemaphoreSubmitInfo>& outside = graphics ? graph.WaitScratch : graph.ComputeWaitScratch;
                graph.SegmentSemaphores.insert(graph.SegmentSemaphores.end(), outside.begin(), outside.end());
            }

            if (planned.WaitValue > 0u)
            {
                const rhi::TimelineSemaphore& other = graphics ? *graph.ComputeSegments : *graph.GraphicsSegments;
                graph.SegmentSemaphores.emplace_back(other.Handle(), planned.WaitValue, rhi::PipelineStage::AllCommands);
            }

            const std::span<const rhi::SemaphoreSubmitInfo> waits = SemaphoresSince(graph, firstWait);
            const size_t firstSignal = graph.SegmentSemaphores.size();
            const rhi::TimelineSemaphore& own = graphics ? *graph.GraphicsSegments : *graph.ComputeSegments;
            graph.SegmentSemaphores.emplace_back(own.Handle(), planned.Value, rhi::PipelineStage::AllCommands);

            if (graphics && segment == plan.LastSegments[LaneIndex(QueueLane::Graphics)])
            {
                for (const TargetRuntime& target : graph.Targets)
                {
                    if (target.Acquired.has_value() && target.Acquired->RenderDone.IsValid())
                    {
                        graph.SegmentSemaphores.emplace_back(target.Acquired->RenderDone, rhi::PipelineStage::AllCommands);
                    }

                }
            }

            const rhi::SubmitInfo batch
            {
                waits,
                std::span<const rhi::CommandBufferHandle>{ &graph.SegmentCommandBuffers[segment], 1u },
                SemaphoresSince(graph, firstSignal)
            };

            (graphics ? graph.GraphicsBatches : graph.ComputeBatches).push_back(batch);
        }
    }

    size_t SemaphoresNeeded(const GraphImpl& graph)
    {
        return graph.Plan.Segments.size() * 2u + 2u + graph.WaitScratch.size() + graph.ComputeWaitScratch.size() +
               graph.Targets.size();
    }

    void MergeTimings(std::optional<rhi::GpuTimingBlock>& merged, const std::vector<rhi::GpuTimingBlock>& blocks)
    {
        for (const rhi::GpuTimingBlock& block : blocks)
        {
            if (!merged.has_value())
            {
                merged.emplace();
            }

            if (block.Submission > merged->Submission)
            {
                *merged = block;
                continue;
            }

            if (block.Submission < merged->Submission)
            {
                continue;
            }

            merged->Timings.insert(merged->Timings.end(), block.Timings.begin(), block.Timings.end());
            merged->TopLevelNanoseconds += block.TopLevelNanoseconds;
            merged->DroppedScopes += block.DroppedScopes;
        }

    }

    void AddWait(std::vector<rhi::SemaphoreSubmitInfo>& waits, const rhi::GpuWait& wait)
    {
        if (wait.Value == 0u || !wait.Submitted)
        {
            return;
        }

        const rhi::SemaphoreSubmitInfo candidate{ wait.Semaphore, wait.Value, rhi::PipelineStage::AllCommands };

        for (rhi::SemaphoreSubmitInfo& existing : waits)
        {
            if (existing.Semaphore == candidate.Semaphore)
            {
                existing.Value = std::max(existing.Value, candidate.Value);
                return;
            }

        }

        waits.push_back(candidate);
    }

    void GatherWaits(GraphImpl& graph, std::optional<QueueLane> lane, std::vector<rhi::SemaphoreSubmitInfo>& waits)
    {
        waits.clear();
        // a graph with one lane submits it to the graphics queue
        const QueueLane waitLane = lane.value_or(QueueLane::Graphics);
        const bool graphics = waitLane == QueueLane::Graphics;

        // an acquired image is ready only when its acquire semaphore signals
        for (const TargetRuntime& target : graph.Targets)
        {
            if (graphics && target.Acquired.has_value() && target.Acquired->Acquired.IsValid())
            {
                waits.push_back(rhi::SemaphoreSubmitInfo{ target.Acquired->Acquired, rhi::PipelineStage::AllCommands });
            }
        }

        // a lane with no segment submits nothing, so its wait stays for a later frame
        const bool submits = !lane.has_value() || graph.Plan.FirstSegments[LaneIndex(waitLane)] >= 0;

        for (const UploadWait& upload : graph.UploadWaits)
        {
            if (submits && upload.Pending[LaneIndex(waitLane)])
            {
                AddWait(waits, upload.Wait);
            }
        }

        if (graph.CreatedRowCount == 0u && graph.SupplierWaitRows == 0u)
        {
            return;
        }

        const CompiledData& data = graph.Compiled.Data();

        for (const int32_t passIndex : graph.Plan.Runs)
        {
            if (lane.has_value() && graph.PassLanes[passIndex] != *lane)
            {
                continue;
            }

            const CompiledPass& pass = data.Passes[passIndex];

            for (int32_t useIndex = pass.FirstUse; useIndex < pass.FirstUse + pass.UseCount; ++useIndex)
            {
                const int32_t row = data.Uses[useIndex].Resource;

                // a frame target's wait is its acquire semaphore, above
                if (IsFrameTargetRow(data, row))
                {
                    continue;
                }

                const ResourceReadiness readiness = graph.States[row].Readiness;

                if (readiness == ResourceReadiness::Created)
                {
                    AddWait(waits, graph.Rows[row].Future.Completion());
                }

                // the supplier's outside work counts whether or not the contents are on the GPU yet
                const bool exists = readiness == ResourceReadiness::Created || readiness == ResourceReadiness::Complete;

                if (exists && graph.Rows[row].SupplierWaitPending[LaneIndex(waitLane)])
                {
                    AddWait(waits, graph.Rows[row].SupplierWait);
                    graph.SubmittedWaits.push_back(SubmittedWait{ .Row = row, .Lane = waitLane });
                }
            }
        }
    }

}

}
