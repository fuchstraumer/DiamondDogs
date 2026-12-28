#include "tick/Targets.hpp"
#include "CompiledGraph.hpp"
#include "DecideRuns.hpp"
#include "FramePlan.hpp"
#include "GraphImpl.hpp"
#include "Realize.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "Semaphore.hpp"
#include "TargetExtents.hpp"
#include "compile/CompiledData.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace loom
{

namespace
{

    // A first allocation, a swap: the row's objects changed, so its barrier state, its descriptors and the
    // WhenInputsChange readers start again
    void StartRowEpoch(GraphImpl& graph, int32_t row);

    // Makes every copy of every OfTarget image of `target` at the new allocation extent. A copy that has no object
    // yet (the first allocation) takes it at once; the others wait in NextImages for one swap.
    void ReallocateTarget(GraphImpl& graph, int32_t target);

    // One Tick swaps every new image of `target` in, once all of them exist (step 7, round 2 Q1)
    void SwapTargetImages(GraphImpl& graph, int32_t target);

}

void RetireObjects(GraphImpl& graph)
{
    const rhi::GpuWait after{ .Semaphore = graph.Timeline.Handle(), .Value = graph.LastSignaled, .Submitted = true };

    // an object can be destroyed once it exists; the GPU may still read it until the last submit passes
    const auto destroyIfMade = [&graph, &after](rhi::ResourceFuture<GraphicsResource>& future)
    {
        const rhi::FutureState state = future.State();

        if (state == rhi::FutureState::Pending)
        {
            return false;
        }

        if (state == rhi::FutureState::Complete || state == rhi::FutureState::Created)
        {
            graph.Destroys.push_back(graph.LastSignaled > 0u ? graph.Resources.DestroyResource(future.Get(), after)
                                                              : graph.Resources.DestroyResource(future.Get()));
        }

        return true;
    };

    std::erase_if(graph.Retired, destroyIfMade);

    const auto finished = [](const rhi::OperationFuture& destroy)
    {
        return destroy.State() != rhi::FutureState::Pending;
    };

    std::erase_if(graph.Destroys, finished);
}

void UpdateTargets(GraphImpl& graph, double delta_seconds)
{
    for (int32_t target = 0; target < static_cast<int32_t>(graph.Targets.size()); ++target)
    {
        TargetRuntime& runtime = graph.Targets[target];
        const Extent2D reported = runtime.Target->CurrentExtent();
        const ExtentChange change = UpdateTargetExtents(runtime.Extents, reported, delta_seconds, graph.SettleSeconds,
                                                        runtime.Target->ResizeFinished());

        if (change == ExtentChange::Reallocate)
        {
            ReallocateTarget(graph, target);
        }

        SwapTargetImages(graph, target);
    }
}

bool AcquireTargets(GraphImpl& graph)
{
    const CompiledData& data = graph.Compiled.Data();
    const rhi::GpuWait lastSubmit{ .Semaphore = graph.Timeline.Handle(), .Value = graph.LastSignaled,
                                   .Submitted = graph.LastSignaled > 0u };

    for (size_t target = 0u; target < graph.Targets.size(); ++target)
    {
        TargetRuntime& runtime = graph.Targets[target];
        const TargetAction action = graph.Plan.TargetActions[target];

        if (action == TargetAction::Skip || runtime.Acquired.has_value())
        {
            continue;
        }

        runtime.Acquired = runtime.Target->TryAcquire(lastSubmit);

        if (!runtime.Acquired.has_value())
        {
            ReleaseTargets(graph);
            return false;
        }

        // the acquired image owes nothing to earlier frames, and starts Undefined
        ResourceState& state = graph.States[data.FrameTargets[target].Row];
        ++state.Epoch;
        state.InitialLayout = rhi::ImageLayout::Undefined;
        state.FinalLayout = runtime.Target->FinalLayout();
    }

    return true;
}

// Nothing is recorded for a Tick that could not acquire every target: give back what it acquired, where the target can
void ReleaseTargets(GraphImpl& graph)
{
    for (TargetRuntime& runtime : graph.Targets)
    {
        if (runtime.Acquired.has_value() && runtime.Target->Release())
        {
            runtime.Acquired.reset();
        }
    }
}

void PresentTargets(GraphImpl& graph)
{
    for (TargetRuntime& runtime : graph.Targets)
    {
        if (!runtime.Acquired.has_value())
        {
            continue;
        }

        runtime.Target->Present();
        runtime.Acquired.reset();
        runtime.Presented = true;
    }
}

namespace
{

    void StartRowEpoch(GraphImpl& graph, int32_t row)
    {
        ++graph.States[row].Epoch;
        graph.States[row].Readiness = ResourceReadiness::Pending;
        graph.States[row].InitialLayout = rhi::ImageLayout::Undefined;
        graph.AllRowsSettled = false;
        ++graph.SupplyGeneration;
        MarkRowChanged(graph.Compiled, row, graph.Controls);
    }

    void ReallocateTarget(GraphImpl& graph, int32_t target)
    {
        const CompiledData& data = graph.Compiled.Data();
        // the first allocation is at once; a later one makes its images at Pending, and Allocation follows at the swap
        const TargetExtents& extents = graph.Targets[target].Extents;
        const Extent2D allocation = extents.Pending.IsEmpty() ? extents.Allocation : extents.Pending;
        int32_t lastFirstAllocated = -1;

        for (int32_t copy = 0; copy < static_cast<int32_t>(data.CopyRows.size()); ++copy)
        {
            const int32_t row = data.CopyRows[copy];

            if (IsFrameTargetRow(data, row) || TargetOfImage(data, row) != target)
            {
                continue;
            }

            rhi::ResourceFuture<GraphicsResource> image = CreateTargetImage(graph, row, copy, allocation);
            rhi::ResourceFuture<GraphicsResource>& current = FutureOfCopy(graph, copy);

            if (current.State() == rhi::FutureState::Invalid)
            {
                current = std::move(image);

                if (row != lastFirstAllocated)
                {
                    StartRowEpoch(graph, row);
                    lastFirstAllocated = row;
                }

                continue;
            }

            // a resize that settles again before its images swapped in: its images are not needed
            const auto sameCopy = [copy](const NextImage& next)
            {
                return next.Copy == copy;
            };

            const auto pending = std::ranges::find_if(graph.NextImages, sameCopy);

            if (pending != graph.NextImages.end())
            {
                graph.Retired.push_back(std::move(pending->Future));
                pending->Future = std::move(image);
                continue;
            }

            graph.NextImages.push_back(NextImage{ .Copy = copy, .Future = std::move(image) });
        }
    }

    void SwapTargetImages(GraphImpl& graph, int32_t target)
    {
        const CompiledData& data = graph.Compiled.Data();

        const auto ofTarget = [&data, target](const NextImage& next)
        {
            return TargetOfImage(data, data.CopyRows[next.Copy]) == target;
        };

        bool any = false;
        bool failed = false;

        for (const NextImage& next : graph.NextImages)
        {
            if (!ofTarget(next))
            {
                continue;
            }

            const rhi::FutureState state = next.Future.State();
            any = true;

            if (state == rhi::FutureState::Pending || state == rhi::FutureState::Invalid)
            {
                return;
            }

            failed = failed || state == rhi::FutureState::Failed;
        }

        if (!any)
        {
            return;
        }

        int32_t lastRow = -1;

        for (NextImage& next : graph.NextImages)
        {
            if (!ofTarget(next))
            {
                continue;
            }

            // a failed create keeps the old images and the old allocation: the next settle tries again
            if (failed)
            {
                graph.Retired.push_back(std::move(next.Future));
                continue;
            }

            rhi::ResourceFuture<GraphicsResource>& current = FutureOfCopy(graph, next.Copy);
            graph.Retired.push_back(std::move(current));
            current = std::move(next.Future);
            const int32_t row = data.CopyRows[next.Copy];

            if (row != lastRow)
            {
                StartRowEpoch(graph, row);
                lastRow = row;
            }
        }

        std::erase_if(graph.NextImages, ofTarget);
        TargetExtents& extents = graph.Targets[target].Extents;

        if (failed)
        {
            DropPendingAllocation(extents);
            return;
        }

        [[maybe_unused]] const ExtentChange committed = CommitAllocation(extents);
    }

}

}
