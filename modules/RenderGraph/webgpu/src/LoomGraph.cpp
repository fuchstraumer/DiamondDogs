#include "LoomGraph.hpp"
#include "CompiledGraph.hpp"
#include "DecideRuns.hpp"
#include "FramePlan.hpp"
#include "GraphImpl.hpp"
#include "LoomKeys.hpp"
#include "Realize.hpp"
#include "TargetExtents.hpp"
#include "Targets.hpp"
#include "PassTimers.hpp"
#include "Records.hpp"
#include "ResourceBarriers.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiContext.hpp"
#include "RhiResourceFlags.hpp"
#include "Tick.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace loom
{

namespace
{

    bool IsImported(const CompiledData& data, int32_t row, ResourceKind kind);
    void SupplyRow(GraphImpl& graph, int32_t row, rhi::ResourceFuture<GraphicsResource>&& future,
                   rhi::ImageLayout initial_layout);
    GraphicsResource ObjectOfRow(const GraphImpl& graph, int32_t row);

}

    std::string_view ToString(RealizeError error) noexcept
    {
        switch (error)
        {
        case RealizeError::Invalid:
            return "Invalid";
        case RealizeError::FrameSlotCount:
            return "FrameSlotCount";
        case RealizeError::TimestampsUnset:
            return "TimestampsUnset";
        case RealizeError::CodeNotWgsl:
            return "CodeNotWgsl";
        case RealizeError::PassKindNotYet:
            return "PassKindNotYet";
        case RealizeError::ResourceKindNotYet:
            return "ResourceKindNotYet";
        case RealizeError::PlacementNotBound:
            return "PlacementNotBound";
        case RealizeError::BindingNotYet:
            return "BindingNotYet";
        case RealizeError::BindGroupLayoutFailed:
            return "BindGroupLayoutFailed";
        case RealizeError::PipelineLayoutFailed:
            return "PipelineLayoutFailed";
        case RealizeError::ShaderCreateFailed:
            return "ShaderCreateFailed";
        case RealizeError::PipelineCreateFailed:
            return "PipelineCreateFailed";
        case RealizeError::ParamsBufferFailed:
            return "ParamsBufferFailed";
        case RealizeError::BindGroupMaxExceeded:
            return "BindGroupMaxExceeded";
        case RealizeError::ConditionalRenderingUnavailable:
            return "ConditionalRenderingUnavailable";
        case RealizeError::FrameTargetUnbound:
            return "FrameTargetUnbound";
        case RealizeError::SettleUnset:
            return "SettleUnset";
        case RealizeError::RasterStateUnavailable:
            return "RasterStateUnavailable";
        case RealizeError::AttachmentSizesDiffer:
            return "AttachmentSizesDiffer";
        case RealizeError::DrawIndirectCountUnavailable:
            return "DrawIndirectCountUnavailable";
        }

        return "Invalid";
    }

    RealizeResult Graph::Realize(CompiledGraph&& compiled, const RealizeInputs& inputs)
    {
        if (inputs.FrameSlots < 1)
        {
            return std::unexpected(RealizeError::FrameSlotCount);
        }

        if (inputs.Timestamps == PassTimestamps::Invalid)
        {
            return std::unexpected(RealizeError::TimestampsUnset);
        }

        if (!inputs.Context.IsValid() || inputs.Context.Backend() != rhi::RhiBackend::WebGpu)
        {
            return std::unexpected(RealizeError::Invalid);
        }

        const RealizeError unsupported = CheckSupported(compiled.Data(), inputs);

        if (unsupported != RealizeError::Invalid)
        {
            return std::unexpected(unsupported);
        }

        auto impl = std::make_unique<GraphImpl>(std::move(compiled), inputs);
        // the pipelines bake each target's format
        BindTargets(*impl, inputs.FrameTargets);
        RealizeError error = CreatePipelines(*impl);

        if (error != RealizeError::Invalid)
        {
            return std::unexpected(error);
        }

        CreatePassRuntimes(*impl);
        error = CreateParamsBuffer(*impl);

        if (error != RealizeError::Invalid)
        {
            return std::unexpected(error);
        }

        CreateResources(*impl);
        PrepareCoreState(*impl);

        if (inputs.Timestamps == PassTimestamps::On && impl->Device.HasFeature(wgpu::FeatureName::TimestampQuery))
        {
            impl->Timers = std::make_unique<PassTimers>(impl->Device, impl->Compiled.Data());
        }

        return std::unique_ptr<Graph>(new Graph(std::move(impl)));
    }

    Graph::Graph(std::unique_ptr<GraphImpl> impl) noexcept : impl{ std::move(impl) }
    {
    }

    Graph::~Graph() = default;

    TickResult Graph::Tick(std::chrono::duration<double> delta_time)
    {
        GraphImpl& graph = *impl;

        graph.RefusedSeconds += delta_time.count();

        if (*graph.FramesInFlight >= graph.FrameSlots)
        {
            return TickResult{ .Status = TickStatus::NoFrameSlot };
        }

        // LoomFrame's time counts every Tick, whether or not it submits
        const double deltaSeconds = std::exchange(graph.RefusedSeconds, 0.0);
        graph.TimeSeconds += deltaSeconds;
        graph.FrameConstants.DeltaTime = static_cast<float>(deltaSeconds);

        if (graph.Timers)
        {
            graph.Timers->Collect();
        }

        UpdateTargets(graph, deltaSeconds);
        PollRows(graph);
        PollPipelines(graph);
        RefreshSync(graph);
        DecideRuns(graph.Compiled, graph.States, graph.Results->States, graph.Controls, graph.Sync, graph.FrameIndex,
                   graph.Plan);

        const int32_t ran = static_cast<int32_t>(graph.Plan.Runs.size());
        const TickResult counts{ .Status = TickStatus::Invalid, .Ran = ran, .Skipped = graph.Compiled.PassCount() - ran };

        // a target that clears to its fallback is work, even with no pass to run
        const auto clears = [](TargetAction action)
        {
            return action == TargetAction::Clear;
        };

        if (ran == 0 && std::ranges::none_of(graph.Plan.TargetActions, clears))
        {
            return TickResult{ .Status = TickStatus::NothingToRun, .Ran = 0, .Skipped = counts.Skipped };
        }

        if (!graph.Params.CheckRuns(graph.Compiled, graph.Plan, graph.Sink))
        {
            return TickResult{ .Status = TickStatus::Failed, .Ran = 0, .Skipped = counts.Skipped };
        }

        // nothing is recorded yet, so a target that cannot be acquired loses nothing
        if (!AcquireTargets(graph))
        {
            return TickResult{ .Status = TickStatus::TargetNotReady, .Ran = 0, .Skipped = counts.Skipped };
        }

        FlushHostRows(graph);
        UploadParams(graph);
        UpdateBindGroups(graph);

        if (!SubmitFrame(graph))
        {
            ReleaseTargets(graph);
            return TickResult{ .Status = TickStatus::Failed, .Ran = 0, .Skipped = counts.Skipped };
        }

        PresentTargets(graph);
        MarkContents(graph);
        CommitRuns(graph.Compiled, graph.Plan, graph.Controls);
        ++graph.FrameIndex;

        return TickResult{ .Status = TickStatus::Submitted, .Ran = counts.Ran, .Skipped = counts.Skipped };
    }

    bool Graph::Ready()
    {
        GraphImpl& graph = *impl;
        PollRows(graph);
        PollPipelines(graph);

        const auto isReady = [](PipelineReadiness state)
        {
            return state == PipelineReadiness::Ready;
        };

        if (!std::ranges::all_of(graph.Results->States, isReady))
        {
            return false;
        }

        const CompiledData& data = graph.Compiled.Data();

        for (int32_t row = 0; row < static_cast<int32_t>(data.Frozen.Resources.size()); ++row)
        {
            const ResourceReadiness readiness = graph.States[row].Readiness;
            const bool exists = readiness == ResourceReadiness::Created || readiness == ResourceReadiness::Complete;

            // Tick makes an image sized from a target once the target reports an extent
            if (!exists && TargetOfImage(data, row) < 0)
            {
                return false;
            }
        }

        return true;
    }

    void Graph::Write(ResourceKey<Buffer> resource, std::span<const std::byte> bytes, std::source_location where)
    {
        const int32_t changed = impl->Host.Write(resource.ToRef(), bytes, where, impl->Sink);

        if (changed >= 0)
        {
            MarkRowChanged(impl->Compiled, changed, impl->Controls);
        }
    }

    void Graph::Supply(ResourceKey<Buffer> resource, rhi::ResourceFuture<GraphicsResource>&& future)
    {
        const int32_t row = impl->Compiled.ResourceIndexOf(resource.ToRef());

        if (!IsImported(impl->Compiled.Data(), row, ResourceKind::Buffer))
        {
            return;
        }

        SupplyRow(*impl, row, std::move(future), rhi::ImageLayout::Undefined);
    }

    void Graph::Supply(ResourceKey<Image> resource, rhi::ResourceFuture<GraphicsResource>&& future,
                       ImageUsageBits usage_at_handoff)
    {
        const int32_t row = impl->Compiled.ResourceIndexOf(resource.ToRef());

        if (!IsImported(impl->Compiled.Data(), row, ResourceKind::Image))
        {
            return;
        }

        SupplyRow(*impl, row, std::move(future), ImageLayoutOfUsage(usage_at_handoff));
    }

    void Graph::Enable(PassKey pass, bool enabled)
    {
        const int32_t index = impl->Compiled.PassIndexOf(pass);

        if (index >= 0)
        {
            impl->Controls[index].Enabled = enabled;
        }
    }

    GraphicsResource Graph::BufferOf(ResourceKey<Buffer> resource) const noexcept
    {
        return ObjectOfRow(*impl, impl->Compiled.ResourceIndexOf(resource.ToRef()));
    }

    GraphicsResource Graph::ImageOf(ResourceKey<Image> resource) const noexcept
    {
        return ObjectOfRow(*impl, impl->Compiled.ResourceIndexOf(resource.ToRef()));
    }

    bool Graph::SetRenderScale(FrameTargetKey target, float scale)
    {
        const int32_t index = FrameTargetIndexOf(impl->Compiled.Data(), target.ToRef());
        return index >= 0 && loom::SetRenderScale(impl->Targets[index].Extents, scale);
    }

    std::optional<TargetExtents> Graph::ExtentsOf(FrameTargetKey target) const noexcept
    {
        const int32_t index = FrameTargetIndexOf(impl->Compiled.Data(), target.ToRef());

        if (index < 0)
        {
            return std::nullopt;
        }

        return impl->Targets[index].Extents;
    }

    const FramePlan& Graph::LastPlan() const noexcept
    {
        return impl->Plan;
    }

    const CompiledGraph& Graph::Compiled() const noexcept
    {
        return impl->Compiled;
    }

    std::optional<rhi::GpuTimingBlock> Graph::LatestTimings() const
    {
        return impl->Timers ? impl->Timers->Latest() : std::nullopt;
    }

    void Graph::setParams(KeyRef params, std::span<const std::byte> bytes, uint32_t alignment, std::source_location where)
    {
        const int32_t changed = impl->Params.Set(params, bytes, alignment, where, impl->Sink);

        if (changed != k_ParamsUnchanged)
        {
            MarkParamsChanged(impl->Compiled, changed, impl->Controls);
        }
    }

    bool Graph::Trigger(PassKey pass, std::source_location where)
    {
        return TriggerKey(impl->Compiled, pass.ToRef(), impl->Controls, where, impl->Sink, impl->UnknownTriggers);
    }

    bool Graph::Trigger(SequenceKey sequence, std::source_location where)
    {
        return TriggerKey(impl->Compiled, sequence.ToRef(), impl->Controls, where, impl->Sink, impl->UnknownTriggers);
    }

    bool Graph::Trigger(PassGroupKey group, std::source_location where)
    {
        return TriggerKey(impl->Compiled, group.ToRef(), impl->Controls, where, impl->Sink, impl->UnknownTriggers);
    }

    bool Graph::CancelTrigger(PassKey pass, std::source_location where)
    {
        return CancelTriggerKey(impl->Compiled, pass.ToRef(), impl->Controls, where, impl->Sink, impl->UnknownTriggers);
    }

    bool Graph::CancelTrigger(SequenceKey sequence, std::source_location where)
    {
        return CancelTriggerKey(impl->Compiled, sequence.ToRef(), impl->Controls, where, impl->Sink, impl->UnknownTriggers);
    }

    bool Graph::CancelTrigger(PassGroupKey group, std::source_location where)
    {
        return CancelTriggerKey(impl->Compiled, group.ToRef(), impl->Controls, where, impl->Sink, impl->UnknownTriggers);
    }

    std::string Graph::ExplainLastTick() const
    {
        return loom::ExplainLastTick(impl->Compiled, impl->Plan);
    }

namespace
{

    bool IsImported(const CompiledData& data, int32_t row, ResourceKind kind)
    {
        if (row < 0)
        {
            return false;
        }

        const FrozenResource& frozen = data.Frozen.Resources[row];
        return frozen.Kind == kind && frozen.Origin == ResourceOrigin::Imported;
    }

    void SupplyRow(GraphImpl& graph,
                   int32_t row,
                   rhi::ResourceFuture<GraphicsResource>&& future,
                   rhi::ImageLayout initial_layout)
    {
        graph.Rows[row].Future = std::move(future);
        graph.Rows[row].KindMismatch = false;
        graph.Rows[row].ImportChecked = false;
        graph.States[row].Readiness = ResourceReadiness::Pending;
        ++graph.States[row].Epoch;
        graph.States[row].InitialLayout = initial_layout;
        ++graph.SupplyGeneration;
        graph.AllRowsSettled = false;
        MarkRowChanged(graph.Compiled, row, graph.Controls);
    }

    GraphicsResource ObjectOfRow(const GraphImpl& graph, int32_t row)
    {
        if (row < 0)
        {
            return GraphicsResource::Null();
        }

        const int32_t copy = CopyOf(graph.Compiled.Data(), row, graph.FrameIndex, true);
        const rhi::ResourceFuture<GraphicsResource>& future = FutureOfCopy(graph, copy);
        const rhi::FutureState state = future.State();
        const bool exists = state == rhi::FutureState::Created || state == rhi::FutureState::Complete;
        return exists ? future.Get() : GraphicsResource::Null();
    }

}

}
