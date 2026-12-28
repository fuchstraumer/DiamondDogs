#include "Targets.hpp"
#include "CompiledGraph.hpp"
#include "DecideRuns.hpp"
#include "FramePlan.hpp"
#include "FrameTarget.hpp"
#include "GraphImpl.hpp"
#include "Realize.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "TargetExtents.hpp"
#include "compile/CompiledData.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace loom
{

namespace
{

    // A new image for one copy of an OfTarget image
    struct NewImage
    {
        int32_t Copy{ -1 };
        rhi::ResourceFuture<GraphicsResource> Future;
    };

    // Makes every copy of every OfTarget image of `target` at the new allocation extent, and swaps them in at once:
    // WebGPU creates a texture inside the call, and keeps an old one alive while a submit uses it.
    void ReallocateTarget(GraphImpl& graph, int32_t target);
    void DestroyIfMade(GraphImpl& graph, const rhi::ResourceFuture<GraphicsResource>& future);
    // The row's objects changed, so its bind groups and its WhenInputsChange readers start again
    void StartRowEpoch(GraphImpl& graph, int32_t row);

}

void BindTargets(GraphImpl& graph, std::span<const FrameTargetBinding> bindings)
{
    const CompiledData& data = graph.Compiled.Data();
    graph.Targets.resize(data.FrameTargets.size());

    for (size_t target = 0u; target < graph.Targets.size(); ++target)
    {
        const uint64_t key = data.Frozen.FrameTargets[target].Key.Hash;

        const auto boundHere = [key](const FrameTargetBinding& binding)
        {
            return binding.Key.Hash == key;
        };

        graph.Targets[target].Target = &std::ranges::find_if(bindings, boundHere)->Target;
    }
}

void UpdateTargets(GraphImpl& graph, double delta_seconds)
{
    for (int32_t target = 0; target < static_cast<int32_t>(graph.Targets.size()); ++target)
    {
        TargetRuntime& runtime = graph.Targets[target];
        const ExtentChange change = UpdateTargetExtents(runtime.Extents, runtime.Target->CurrentExtent(), delta_seconds,
                                                        graph.SettleSeconds, runtime.Target->ResizeFinished());

        if (change == ExtentChange::Reallocate)
        {
            ReallocateTarget(graph, target);
        }
    }
}

bool AcquireTargets(GraphImpl& graph)
{
    for (size_t target = 0u; target < graph.Targets.size(); ++target)
    {
        if (graph.Plan.TargetActions[target] == TargetAction::Skip)
        {
            continue;
        }

        TargetRuntime& runtime = graph.Targets[target];
        runtime.Acquired = runtime.Target->TryAcquire();

        if (!runtime.Acquired.has_value())
        {
            ReleaseTargets(graph);
            return false;
        }
    }

    return true;
}

void ReleaseTargets(GraphImpl& graph)
{
    for (TargetRuntime& runtime : graph.Targets)
    {
        if (runtime.Acquired.has_value())
        {
            runtime.Target->Release();
            runtime.Acquired.reset();
        }
    }
}

void PresentTargets(GraphImpl& graph)
{
    for (TargetRuntime& runtime : graph.Targets)
    {
        if (runtime.Acquired.has_value())
        {
            runtime.Target->Present();
            runtime.Acquired.reset();
        }
    }
}

namespace
{

    void ReallocateTarget(GraphImpl& graph, int32_t target)
    {
        const CompiledData& data = graph.Compiled.Data();
        TargetExtents& extents = graph.Targets[target].Extents;
        const Extent2D allocation = extents.Pending.IsEmpty() ? extents.Allocation : extents.Pending;
        std::vector<NewImage> images;

        for (int32_t copy = 0; copy < static_cast<int32_t>(data.CopyRows.size()); ++copy)
        {
            const int32_t row = data.CopyRows[copy];

            if (!IsFrameTargetRow(data, row) && TargetOfImage(data, row) == target)
            {
                images.push_back(NewImage{ .Copy = copy, .Future = CreateTargetImage(graph, row, allocation) });
            }
        }

        const auto hasFailed = [](const NewImage& image)
        {
            return image.Future.State() == rhi::FutureState::Failed;
        };

        // the first images have no old ones to keep, so their rows report the failure (LM702)
        const bool keepOld = !extents.Pending.IsEmpty() && std::ranges::any_of(images, hasFailed);

        if (keepOld)
        {
            for (const NewImage& image : images)
            {
                DestroyIfMade(graph, image.Future);
            }

            DropPendingAllocation(extents);
            return;
        }

        int32_t lastRow = -1;

        for (NewImage& image : images)
        {
            rhi::ResourceFuture<GraphicsResource>& current = FutureOfCopy(graph, image.Copy);
            DestroyIfMade(graph, current);
            current = std::move(image.Future);
            const int32_t row = data.CopyRows[image.Copy];

            if (row != lastRow)
            {
                StartRowEpoch(graph, row);
                lastRow = row;
            }
        }

        [[maybe_unused]] const ExtentChange committed = CommitAllocation(extents);
    }

    void DestroyIfMade(GraphImpl& graph, const rhi::ResourceFuture<GraphicsResource>& future)
    {
        const rhi::FutureState state = future.State();

        if (state == rhi::FutureState::Created || state == rhi::FutureState::Complete)
        {
            [[maybe_unused]] const rhi::OperationFuture destroyed = graph.Resources.DestroyResource(future.Get());
        }
    }

    void StartRowEpoch(GraphImpl& graph, int32_t row)
    {
        ++graph.States[row].Epoch;
        graph.States[row].Readiness = ResourceReadiness::Pending;
        graph.AllRowsSettled = false;
        ++graph.SupplyGeneration;
        MarkRowChanged(graph.Compiled, row, graph.Controls);
    }

}

}
