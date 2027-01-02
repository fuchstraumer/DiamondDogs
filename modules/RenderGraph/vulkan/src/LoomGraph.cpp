#include "LoomGraph.hpp"
#include "AddressBlocks.hpp"
#include "alias/Packing.hpp"
#include "GpuTimers.hpp"
#include "FramePlan.hpp"
#include "LoomKeys.hpp"
#include "LoomDeviceLimits.hpp"
#include "Realize.hpp"
#include "GraphImpl.hpp"
#include "Records.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiHandle.hpp"
#include "DecideRuns.hpp"
#include "PlanBarriers.hpp"
#include "PlanQueues.hpp"
#include "ParamsStore.hpp"
#include "ResourceBarriers.hpp"
#include "SoleQueue.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiFlags.hpp"
#include "CompiledGraph.hpp"
#include "Device.hpp"
#include "ResourceContext.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include "record/Barriers.hpp"
#include "tick/Polling.hpp"
#include "tick/Submit.hpp"
#include "tick/Targets.hpp"
#include "tick/Uploads.hpp"
#include <span>
#include <cstddef>
#include <source_location>
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace loom
{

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

    // A new object for an imported row: a new epoch, so its barrier state starts again from `initial_layout`.
    void SupplyRow(GraphImpl& graph, int32_t row, rhi::ResourceFuture<GraphicsResource>&& future,
                   rhi::ImageLayout initial_layout, const rhi::GpuWait& supplier_wait)
    {
        graph.Rows[row].Future = std::move(future);

        if (graph.Rows[row].SupplierWait.Value != 0u)
        {
            --graph.SupplierWaitRows;
        }

        const bool waits = supplier_wait.Value != 0u && supplier_wait.Submitted;

        if (waits)
        {
            ++graph.SupplierWaitRows;
        }

        // only a graph with a compute queue has a second lane to wait on
        graph.Rows[row].SupplierWait = waits ? supplier_wait : rhi::GpuWait{};
        graph.Rows[row].SupplierWaitPending = { waits, waits && graph.ComputeQueue.IsValid() };
        graph.Rows[row].KindMismatch = false;
        graph.Rows[row].ImportChecked = false;
        graph.States[row].Readiness = ResourceReadiness::Pending;
        ++graph.States[row].Epoch;
        graph.States[row].InitialLayout = initial_layout;
        graph.AllRowsSettled = false; // vital: if we don't update this, poll won't run!
        ++graph.SupplyGeneration; // reset supply generation for this row
        MarkRowChanged(graph.Compiled, row, graph.Controls);

    }

    // For a history ring: the copy that the last submitted frame wrote.
    GraphicsResource ObjectOfRow(const GraphImpl& graph, int32_t row)
    {
        if (row < 0)
        {
            return GraphicsResource::Null();
        }

        const int32_t copy = CopyOf(graph.Compiled.Data(), row, graph.FrameIndex, true);
        const int32_t hostRow = graph.Host.IndexOf(row);
        const int64_t lastFrame = std::max(graph.FrameIndex - 1, int64_t{ 0 });
        const rhi::ResourceFuture<GraphicsResource>& future = hostRow >= 0 ? HostCopyOf(graph, hostRow, lastFrame).Future :
                                                                             FutureOfCopy(graph, copy);
        const rhi::FutureState state = future.State();
        const bool exists = state == rhi::FutureState::Created || state == rhi::FutureState::Complete;
        return exists ? future.Get() : GraphicsResource::Null();
    }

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
        case RealizeError::CodeNotSpirv:
            return "CodeNotSpirv";
        case RealizeError::PassKindNotYet:
            return "PassKindNotYet";
        case RealizeError::ResourceKindNotYet:
            return "ResourceKindNotYet";
        case RealizeError::PlacementNotBound:
            return "PlacementNotBound";
        case RealizeError::BindingNotYet:
            return "BindingNotYet";
        case RealizeError::DescriptorLayoutFailed:
            return "DescriptorLayoutFailed";
        case RealizeError::PipelineLayoutFailed:
            return "PipelineLayoutFailed";
        case RealizeError::ShaderCreateFailed:
            return "ShaderCreateFailed";
        case RealizeError::DescriptorPoolFailed:
            return "DescriptorPoolFailed";
        case RealizeError::CommandPoolFailed:
            return "CommandPoolFailed";
        case RealizeError::FrameTargetUnbound:
            return "FrameTargetUnbound";
        case RealizeError::SettleUnset:
            return "SettleUnset";
        case RealizeError::DrawStateUnavailable:
            return "DrawStateUnavailable";
        case RealizeError::AliasingUnset:
            return "AliasingUnset";
        case RealizeError::DebugModesNotBuilt:
            return "DebugModesNotBuilt";
        case RealizeError::ConditionalRenderingUnavailable:
            return "ConditionalRenderingUnavailable";
        case RealizeError::MeshShaderUnavailable:
            return "MeshShaderUnavailable";
        case RealizeError::DeviceAddressesUnavailable:
            return "DeviceAddressesUnavailable";
        case RealizeError::SoleQueueUnusable:
            return "SoleQueueUnusable";
        case RealizeError::SoleQueueGraphicsWork:
            return "SoleQueueGraphicsWork";
        case RealizeError::DescriptorTableUnavailable:
            return "DescriptorTableUnavailable";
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

        if (inputs.Aliasing == MemoryAliasing::Invalid)
        {
            return std::unexpected(RealizeError::AliasingUnset);
        }

        const LoomDebugModes& debug = inputs.Debug;
        const bool anyDebugMode = debug.FullBarriers || debug.HostFence || debug.Poison || debug.PoisonImports;

        if (anyDebugMode && LOOM_DEBUG_MODES_ENABLED == 0)
        {
            return std::unexpected(RealizeError::DebugModesNotBuilt);
        }

        const RealizeError unsupported = CheckSupported(compiled.Data(), inputs);

        if (unsupported != RealizeError::Invalid)
        {
            return std::unexpected(unsupported);
        }

        // on a failure below, GraphImpl's destructor frees what was made so far
        auto impl = std::make_unique<GraphImpl>(std::move(compiled), inputs);
        RealizeError error = CreatePipelines(*impl);

        if (error == RealizeError::Invalid)
        {
            error = CreateDescriptors(*impl, inputs.FrameSlots);
        }

        if (error == RealizeError::Invalid)
        {
            PrepareSoleQueue(*impl, inputs);
            PrepareAsyncCompute(*impl, inputs);
            error = CreateFrameSlots(*impl, inputs.FrameSlots);
        }

        if (error != RealizeError::Invalid)
        {
            return std::unexpected(error);
        }

        CreateAddressBlocks(*impl, inputs.FrameSlots);
        CreateResources(*impl, inputs.Aliasing);
        error = PrepareTargets(*impl, inputs);

        if (error != RealizeError::Invalid)
        {
            return std::unexpected(error);
        }

        PrepareCoreState(*impl);
        PrepareBarrierAspects(*impl);
        impl->DebugBarrierPass.assign(static_cast<size_t>(impl->Compiled.PassCount()), uint8_t{ 1u });
        impl->PoisonEveryFrame.assign(static_cast<size_t>(impl->Compiled.Data().RowCount), uint8_t{ 0u });

        for (const AliasCandidate& candidate : impl->Compiled.Data().AliasCandidates)
        {
            if (candidate.Class == AliasClass::Buffer)
            {
                impl->PoisonEveryFrame[candidate.Row] = 1u;
            }

        }

        if (inputs.Timestamps == PassTimestamps::On)
        {
            // async compute: one block per segment, so a frame can use every command buffer of its slot
            const bool async = impl->ComputeQueue.IsValid();
            const uint32_t blocksPerFrame = async ? impl->SegmentBuffers : 1u;

            const rhi::GpuTimersCreateInfo timersInfo
            {
                .QueueFamily = impl->QueueFamily,
                .BlockCount = (static_cast<uint32_t>(inputs.FrameSlots) + 1u) * blocksPerFrame,
                .MaxScopesPerBlock = static_cast<uint32_t>(impl->Compiled.PassCount()),
            };

            impl->Timers.emplace(inputs.Device, timersInfo);

            // RecordFrame opens one scope per pass each frame, so each name is hashed once here
            const std::vector<FrozenPass>& frozenPasses = impl->Compiled.Data().Frozen.Passes;
            impl->PassTimerHashes.reserve(frozenPasses.size());

            for (const FrozenPass& frozenPass : frozenPasses)
            {
                impl->PassTimerHashes.push_back(rhi::HashGpuTimerName(frozenPass.Key.Name));
            }


            // a compute family with no timestamp bits makes these inactive: its scopes record nothing (explain says so)
            if (async)
            {
                rhi::GpuTimersCreateInfo computeInfo = timersInfo;
                computeInfo.QueueFamily = impl->ComputeFamily;
                impl->ComputeTimers.emplace(inputs.Device, computeInfo);
            }
        }

        impl->TimelineRegistration = inputs.Resources.RegisterConsumerTimeline(impl->Timeline.Handle());
        return std::unique_ptr<Graph>(new Graph(std::move(impl)));
    }

    Graph::Graph(std::unique_ptr<GraphImpl> impl) noexcept : impl{ std::move(impl) }
    {
    }

    Graph::~Graph() = default;

    TickResult Graph::Tick(std::chrono::duration<double> delta_time)
    {
        GraphImpl& graph = *impl;
        const double deltaSeconds = delta_time.count();

        // LoomFrame's time counts every Tick, whether or not it submits
        graph.TimeSeconds += deltaSeconds;
        graph.DeltaSeconds = static_cast<float>(deltaSeconds);
        const int32_t frameSlot = static_cast<int32_t>(graph.FrameIndex % static_cast<int64_t>(graph.FrameSlots.size()));
        FrameSlotRuntime& slot = graph.FrameSlots[frameSlot];
        uint64_t completed = 0u;

        if (graph.Timeline.GetValue(completed).IsFailure())
        {
            return TickResult{ .Status = TickStatus::Failed };
        }

        if (completed < slot.SignaledValue)
        {
            return TickResult{ .Status = TickStatus::NoFrameSlot };
        }

        CollectTimings(graph, completed);

        // step 7: retired objects, the target extents, and the OfTarget images that a settled resize made
        RetireObjects(graph);
        UpdateTargets(graph, deltaSeconds);
        CreatePlacedRows(graph);
        PollRows(graph);
        PollPipelines(graph);
        PollTimelineRegistration(graph);

        // the LoomFrame buffer must exist before a set names it; it is made at Realize, so this waits only at start
        const rhi::FutureState frameBuffer = graph.LoomFrameBuffer.State();
        const bool frameBufferMissing = frameBuffer != rhi::FutureState::Created && frameBuffer != rhi::FutureState::Complete;

        if (graph.HasLoomFrame && frameBufferMissing)
        {
            return TickResult{ .Status = TickStatus::NothingToRun, .Ran = 0, .Skipped = graph.Compiled.PassCount() };
        }

        const ResourceReadiness addressBlocks = PollAddressBlocks(graph);

        if (addressBlocks != ResourceReadiness::Complete)
        {
            const bool failed = addressBlocks == ResourceReadiness::Failed;
            return TickResult{ .Status = failed ? TickStatus::Failed : TickStatus::NothingToRun,
                               .Ran = 0,
                               .Skipped = graph.Compiled.PassCount() };
        }

        const DecideHints hints{ .AllRecordable = graph.AllRowsRecordable, .AllPipelinesReady = graph.AllPipelinesReady };
        DecideRuns(graph.Compiled, graph.States, graph.PipelineStates, graph.Controls, graph.Sync, graph.FrameIndex, hints,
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

        // nothing is recorded yet, so a target that cannot be acquired loses nothing (spec 5.1 step 4)
        if (!AcquireTargets(graph))
        {
            return TickResult{ .Status = TickStatus::TargetNotReady, .Ran = 0, .Skipped = counts.Skipped };
        }

        UpdateFrameConstants(graph);

        // LoomDebugModes::Poison: before PlanBarriers, because a poisoned image starts its epoch in General
        if (LOOM_DEBUG_MODES_ENABLED != 0 && graph.Debug.Poison)
        {
            PlanPoison(graph);
        }

        PlanBarriers(graph.Compiled, graph.States, graph.Sync, graph.Aliases, graph.FrameIndex, graph.Plan);

        if (graph.ComputeQueue.IsValid())
        {
            const QueueInputs queueInputs
            {
                .PassLanes = graph.PassLanes,
                .ReadsFrameConstants = graph.ReadsFrameConstants,
                .WritesFrameConstants = graph.HasLoomFrame,
                .FrameStartWrites = graph.PoisonCopies,
            };

            PlanQueues(graph.Compiled, queueInputs, graph.FrameIndex, graph.QueueSync, graph.Plan);
        }

        FlushHostRows(graph, frameSlot);
        WriteDescriptors(graph, frameSlot);

        const uint64_t signalValue = graph.LastSignaled + 1u;
        const bool submitted = graph.ComputeQueue.IsValid() ? SubmitSegments(graph, frameSlot, signalValue) :
                                                              SubmitFrame(graph, frameSlot, signalValue);

        if (!submitted)
        {
            return TickResult{ .Status = TickStatus::Failed, .Ran = 0, .Skipped = counts.Skipped };
        }

        DropSubmittedWaits(graph);
        slot.SignaledValue = signalValue;
        graph.LastSignaled = signalValue;

        // LoomDebugModes::HostFence: the one place where Tick blocks
        if (LOOM_DEBUG_MODES_ENABLED != 0 && graph.Debug.HostFence)
        {
            [[maybe_unused]] const bool finished = WaitForTimeline(graph, signalValue, UINT64_MAX);
        }
        PresentTargets(graph);
        CommitRuns(graph.Compiled, graph.Plan, graph.Controls);
        ++graph.FrameIndex;

        return TickResult{ .Status = TickStatus::Submitted, .Ran = counts.Ran, .Skipped = counts.Skipped };
    }

    bool Graph::WaitForFrameSlot(std::chrono::nanoseconds timeout)
    {
        const int64_t slotCount = static_cast<int64_t>(impl->FrameSlots.size());
        const FrameSlotRuntime& slot = impl->FrameSlots[impl->FrameIndex % slotCount];

        if (slot.SignaledValue == 0u)
        {
            return true;
        }

        return WaitForTimeline(*impl, slot.SignaledValue, static_cast<uint64_t>(timeout.count()));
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

        SupplyRow(*impl, row, std::move(future), rhi::ImageLayout::Undefined, rhi::GpuWait{});
    }

    void Graph::Supply(ResourceKey<Buffer> resource, rhi::ResourceFuture<GraphicsResource>&& future,
                       const rhi::GpuWait& supplier_wait)
    {
        const int32_t row = impl->Compiled.ResourceIndexOf(resource.ToRef());

        if (!IsImported(impl->Compiled.Data(), row, ResourceKind::Buffer))
        {
            return;
        }

        SupplyRow(*impl, row, std::move(future), rhi::ImageLayout::Undefined, supplier_wait);
    }

    void Graph::Supply(ResourceKey<Image> resource, rhi::ResourceFuture<GraphicsResource>&& future,
                       ImageUsageBits usage_at_handoff)
    {
        const int32_t row = impl->Compiled.ResourceIndexOf(resource.ToRef());

        if (!IsImported(impl->Compiled.Data(), row, ResourceKind::Image))
        {
            return;
        }

        SupplyRow(*impl, row, std::move(future), ImageLayoutOfUsage(usage_at_handoff), rhi::GpuWait{});
    }

    void Graph::Supply(ResourceKey<Image> resource, rhi::ResourceFuture<GraphicsResource>&& future,
                       ImageUsageBits usage_at_handoff, const rhi::GpuWait& supplier_wait)
    {
        const int32_t row = impl->Compiled.ResourceIndexOf(resource.ToRef());

        if (!IsImported(impl->Compiled.Data(), row, ResourceKind::Image))
        {
            return;
        }

        SupplyRow(*impl, row, std::move(future), ImageLayoutOfUsage(usage_at_handoff), supplier_wait);
    }

    bool Graph::WaitForUpload(const rhi::GpuWait& upload)
    {
        // an object that was created with no data has nothing to wait for
        if (upload.Value == 0u)
        {
            return true;
        }

        uint64_t reached = 0u;
        const VkResult read = vkGetSemaphoreCounterValue(impl->VulkanDevice, upload.Semaphore.As<VkSemaphore>(), &reached);

        // a wait for a value that the GPU has not reached would hold the whole queue
        if (read != VK_SUCCESS || reached < upload.Value)
        {
            return false;
        }

        const auto sameSemaphore = [&upload](const UploadWait& wait)
        {
            return wait.Wait.Semaphore == upload.Semaphore;
        };

        auto wait = std::ranges::find_if(impl->UploadWaits, sameSemaphore);

        if (wait == impl->UploadWaits.end())
        {
            wait = impl->UploadWaits.insert(wait, UploadWait{ .Wait = upload });
        }

        wait->Wait.Value = std::max(wait->Wait.Value, upload.Value);
        wait->Wait.Submitted = true;
        // only a graph with a compute queue has a second lane to wait on
        wait->Pending = { true, impl->ComputeQueue.IsValid() };
        return true;
    }

    void Graph::Enable(PassKey pass, bool enabled)
    {
        const int32_t index = impl->Compiled.PassIndexOf(pass);

        if (index >= 0)
        {
            impl->Controls[index].Enabled = enabled;
        }
    }

    rhi::TimelineSemaphoreHandle Graph::Timeline() const noexcept
    {
        return impl->Timeline.Handle();
    }

    uint64_t Graph::PendingValue() const noexcept
    {
        return impl->LastSignaled + 1u;
    }

    rhi::GpuWait Graph::LastSubmit() const noexcept
    {
        return rhi::GpuWait{ .Semaphore = impl->Timeline.Handle(), .Value = impl->LastSignaled, .Submitted = impl->LastSignaled > 0u };
    }

    GraphicsResource Graph::BufferOf(ResourceKey<Buffer> resource) const noexcept
    {
        return ObjectOfRow(*impl, impl->Compiled.ResourceIndexOf(resource.ToRef()));
    }

    GraphicsResource Graph::ImageOf(ResourceKey<Image> resource) const noexcept
    {
        return ObjectOfRow(*impl, impl->Compiled.ResourceIndexOf(resource.ToRef()));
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
        if (!impl->Timers.has_value())
        {
            return std::nullopt;
        }

        if (impl->ComputeQueue.IsValid())
        {
            return impl->MergedTimings;
        }

        return impl->Timers->Latest();
    }

    bool Graph::RunsAsyncCompute() const noexcept
    {
        return impl->ComputeQueue.IsValid();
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

    bool Graph::Ready()
    {
        GraphImpl& graph = *impl;
        CreatePlacedRows(graph);
        PollRows(graph);
        PollPipelines(graph);
        PollTimelineRegistration(graph);

        const auto isReady = [](PipelineReadiness state)
        {
            return state == PipelineReadiness::Ready;
        };

        if (!std::ranges::all_of(graph.PipelineStates, isReady) || PollAddressBlocks(graph) != ResourceReadiness::Complete)
        {
            return false;
        }

        const CompiledData& data = graph.Compiled.Data();

        for (int32_t row = 0; row < static_cast<int32_t>(graph.Rows.size()); ++row)
        {
            // Tick makes an image sized from a target once the target reports an extent
            if (TargetOfImage(data, row) >= 0)
            {
                continue;
            }

            const ResourceReadiness readiness = graph.States[row].Readiness;
            const bool exists = readiness == ResourceReadiness::Created || readiness == ResourceReadiness::Complete;

            if (!exists)
            {
                return false;
            }
        }

        return true;
    }

    const AliasLayout& Graph::Aliases() const noexcept
    {
        return impl->Aliases;
    }

    std::string Graph::ExplainAliasing() const
    {
        return ExplainAliases(impl->Compiled.Data(), impl->Aliases);
    }

    std::string Graph::ExplainLastTick() const
    {
        std::string text = loom::ExplainLastTick(impl->Compiled, impl->Plan);
        const FramePlan& plan = impl->Plan;

        if (impl->ComputeOnly)
        {
            text += "every pass is on RealizeInputs::SoleQueue\n";
            return text;
        }

        const auto asyncPass = [](const FrozenPass& pass)
        {
            return pass.Affinity == QueueAffinity::AsyncCompute;
        };

        if (!std::ranges::any_of(impl->Compiled.Data().Frozen.Passes, asyncPass))
        {
            return text;
        }

        if (!impl->ComputeQueue.IsValid())
        {
            text += "async compute: no compute queue in RealizeInputs, so the AsyncCompute passes ran on the graphics queue\n";
            return text;
        }

        // each run's lane and segment, then the segments and their waits
        for (size_t run = 0u; run < plan.Runs.size(); ++run)
        {
            const int32_t pass = plan.Runs[run];
            const bool compute = impl->PassLanes[pass] == QueueLane::Compute;
            text += std::format("  {} on {} segment {}\n", impl->Compiled.Data().Frozen.Passes[pass].Key.Name,
                                compute ? "compute" : "graphics", plan.RunSegments[run]);
        }

        for (size_t segment = 0u; segment < plan.Segments.size(); ++segment)
        {
            const QueueSegment& planned = plan.Segments[segment];
            const bool compute = planned.Lane == QueueLane::Compute;
            text += std::format("  segment {}: {} value {}, waits for {} value {}\n", segment,
                                compute ? "compute" : "graphics", planned.Value, compute ? "graphics" : "compute",
                                planned.WaitValue);
        }

        if (impl->ComputeTimers.has_value() && !impl->ComputeTimers->Active())
        {
            text += std::format("async compute: no timestamps on the compute queue ({})\n", impl->ComputeTimers->InactiveReason());
        }

        return text;
    }

    void Graph::SetDebugBarriers(int32_t first_pass, int32_t last_pass)
    {
        for (int32_t pass = 0; std::cmp_less(pass, impl->DebugBarrierPass.size()); ++pass)
        {
            const bool inRange = pass >= first_pass && pass <= last_pass;
            impl->DebugBarrierPass[pass] = inRange ? uint8_t{ 1u } : uint8_t{ 0u };
        }

    }

    void Graph::SetDebugBarriers(PassGroupKey group)
    {
        const KeyRef key = group.ToRef();
        const CompiledData& data = impl->Compiled.Data();

        for (int32_t pass = 0; std::cmp_less(pass, impl->DebugBarrierPass.size()); ++pass)
        {
            const std::vector<KeyRef>& groups = data.Frozen.Passes[pass].Groups;

            const auto sameKey = [&key](const KeyRef& candidate)
            {
                return candidate.Hash == key.Hash;
            };

            const bool inGroup = std::ranges::any_of(groups, sameKey);
            impl->DebugBarrierPass[pass] = inGroup ? uint8_t{ 1u } : uint8_t{ 0u };
        }

    }

    bool Graph::SetRenderScale(FrameTargetKey target, float scale)
    {
        const int32_t index = FrameTargetIndexOf(impl->Compiled.Data(), target.ToRef());

        if (index < 0)
        {
            return false;
        }

        return loom::SetRenderScale(impl->Targets[index].Extents, scale);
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

    ShaderDeviceLimits ShaderLimitsOf(const rhi::Device& device)
    {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(device.GetPhysicalDevice().As<VkPhysicalDevice>(), &properties);
        const VkPhysicalDeviceLimits& limits = properties.limits;

        return ShaderDeviceLimits
        {
            .MaxWorkgroupMemoryBytes = limits.maxComputeSharedMemorySize,
            .MaxInvocationsPerWorkgroup = limits.maxComputeWorkGroupInvocations,
            .MaxWorkgroupSizeX = limits.maxComputeWorkGroupSize[0],
            .MaxWorkgroupSizeY = limits.maxComputeWorkGroupSize[1],
            .MaxWorkgroupSizeZ = limits.maxComputeWorkGroupSize[2],
            .MaxPushConstantBytes = limits.maxPushConstantsSize,
        };
    }

    LayoutLimits LayoutLimitsOf(const rhi::Device& device)
    {
        // the mesh properties only when the device enabled the extension: they stay 0 otherwise
        VkPhysicalDeviceMeshShaderPropertiesEXT mesh{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT };
        VkPhysicalDeviceProperties2 properties2{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };

        if (device.HasExtension(VK_EXT_MESH_SHADER_EXTENSION_NAME))
        {
            properties2.pNext = &mesh;
        }

        vkGetPhysicalDeviceProperties2(device.GetPhysicalDevice().As<VkPhysicalDevice>(), &properties2);
        const VkPhysicalDeviceLimits& limits = properties2.properties.limits;

        return LayoutLimits
        {
            .MaxComputeWorkGroupCountX = limits.maxComputeWorkGroupCount[0],
            .MaxComputeWorkGroupCountY = limits.maxComputeWorkGroupCount[1],
            .MaxComputeWorkGroupCountZ = limits.maxComputeWorkGroupCount[2],
            .MaxColorAttachments = limits.maxColorAttachments,
            .MaxBoundDescriptorSets = limits.maxBoundDescriptorSets,
            .MaxPerStageDescriptorSamplers = limits.maxPerStageDescriptorSamplers,
            .MaxPerStageDescriptorUniformBuffers = limits.maxPerStageDescriptorUniformBuffers,
            .MaxPerStageDescriptorStorageBuffers = limits.maxPerStageDescriptorStorageBuffers,
            .MaxPerStageDescriptorSampledImages = limits.maxPerStageDescriptorSampledImages,
            .MaxPerStageDescriptorStorageImages = limits.maxPerStageDescriptorStorageImages,
            .MaxPerStageResources = limits.maxPerStageResources,
            .MaxUniformBufferRange = limits.maxUniformBufferRange,
            .MaxStorageBufferRange = limits.maxStorageBufferRange,
            .MaxImageDimension1D = limits.maxImageDimension1D,
            .MaxImageDimension2D = limits.maxImageDimension2D,
            .MaxImageDimension3D = limits.maxImageDimension3D,
            .MaxTaskWorkGroupCountX = mesh.maxTaskWorkGroupCount[0],
            .MaxTaskWorkGroupCountY = mesh.maxTaskWorkGroupCount[1],
            .MaxTaskWorkGroupCountZ = mesh.maxTaskWorkGroupCount[2],
            .MaxTaskWorkGroupTotalCount = mesh.maxTaskWorkGroupTotalCount,
            .MaxMeshWorkGroupCountX = mesh.maxMeshWorkGroupCount[0],
            .MaxMeshWorkGroupCountY = mesh.maxMeshWorkGroupCount[1],
            .MaxMeshWorkGroupCountZ = mesh.maxMeshWorkGroupCount[2],
            .MaxMeshWorkGroupTotalCount = mesh.maxMeshWorkGroupTotalCount,
        };
    }

}
