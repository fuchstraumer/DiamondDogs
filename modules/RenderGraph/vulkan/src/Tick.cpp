#include "Tick.hpp"
#include "FramePlan.hpp"
#include "GpuTimers.hpp"
#include "GraphImpl.hpp"
#include "Records.hpp"
#include "ResourceFuture.hpp"
#include "RhiHandle.hpp"
#include "RhiTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiResourceFlags.hpp"
#include "ShaderLibraryTypes.hpp"
#include "VulkanMapping.hpp"
#include "CommandBuffer.hpp"
#include "CompiledGraph.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "math/MathStorage.hpp"
#include "Queue.hpp"
#include "ResourceTypes.hpp"
#include "bind/BoundGraph.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include "layout/LaidOutGraph.hpp"
#include "size/SizedGraph.hpp"
#include "LoomFormats.hpp"
#include "Declarations.hpp"
#include "DecideRuns.hpp"
#include "Device.hpp"
#include "FrameTarget.hpp"
#include "ResourceContext.hpp"
#include "Semaphore.hpp"
#include "LoomFrame.hpp"
#include "RasterRecording.hpp"
#include "Realize.hpp"
#include "RecordContext.hpp"
#include "TargetExtents.hpp"
#include <array>
#include <limits>
#include <vector>
#include <string_view>
#include <cstddef>
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <utility>

using namespace math;

// The backend's steps of one Tick (spec 5.1): poll, write the descriptor sets, record and submit. Graph::Tick
// (LoomGraph.cpp) runs them around the core's decisions. Every wait is a poll.
namespace loom
{

namespace
{
    // Q4: a Created future whose transfer is not submitted yet has nothing a submit may wait on, so it is Pending.
    ResourceReadiness ReadinessOf(const rhi::ResourceFuture<GraphicsResource>& future);
    // A history ring is as ready as its least ready copy: Failed, then Pending, then Created, then Complete.
    ResourceReadiness ReadinessOfRow(const GraphImpl& graph, int32_t row);
    // A host-written row: Complete once every slot's object is mapped and the app wrote the row, else Pending or Failed.
    // Asks for the mapping of each object that exists.
    ResourceReadiness ReadinessOfHostRow(GraphImpl& graph, int32_t host_row);
    // Makes each view of `row` for its current epoch, and gives the row's readiness with them: Pending while a view is
    // being made, Failed when one cannot be.
    ResourceReadiness ReadinessWithViews(GraphImpl& graph, int32_t row, ResourceReadiness readiness);
    // The plane shift (PlaneExtentShiftOf) of a view
    int32_t PlaneShiftOfView(const CompiledData& data, int32_t view);
    void ReportRow(GraphImpl& graph, DiagnosticCode code, int32_t row);
    // LM705 for a pipeline the compile thread could not make, against the pass whose slots gave its layout
    void ReportPipeline(GraphImpl& graph, int32_t pipeline);

    // What LM701 reports: the first field of the supplied object that breaks the import's promise. An empty
    // FieldName means the object keeps the promise.
    struct ImportMismatch
    {
        std::string_view FieldName;
        DiagnosticValueKind Kind{ DiagnosticValueKind::None };
        std::string_view ExpectedText;
        std::string_view ActualText;
        int64_t Expected{ 0 };
        int64_t Actual{ 0 };
    };

    ImportMismatch KindMismatchOf(std::string_view expected);
    ImportMismatch IntegerMismatch(std::string_view field_name, int64_t expected, int64_t actual);
    // A buffer: at least ByteSize bytes. An unknown size promises nothing.
    ImportMismatch CheckBufferImport(const CompiledData& data,
                                     int32_t row,
                                     const ResourceDescription& description);
    // An image: its format and layer count; for an Exact expectation, its extent and mip count too.
    ImportMismatch CheckImageImport(const CompiledData& data,
                                    int32_t row,
                                    const ResourceDescription& description);
    ImportMismatch CheckImport(const CompiledData& data,
                               int32_t row,
                               const ResourceDescription& description);
    void ReportMismatch(GraphImpl& graph, int32_t row, const ImportMismatch& mismatch);
    rhi::BufferHandle BufferOfRow(const GraphImpl& graph, int32_t row);

    // One batch, one vkCmdPipelineBarrier2 with one global barrier (plan decision B5). Every buffer uses concurrent
    // sharing, so a memory barrier over the union of the rows' scopes orders the same work as one barrier per row.
    // Images (step 6) need their own barriers for layout changes. ExplainLastTick still lists each row.
    // `segment` -1: every barrier of the batch. Otherwise only the barriers that PlanQueues gave to that segment.
    void RecordBatch(GraphImpl& graph, rhi::CommandBuffer& command_buffer, const BarrierBatch& batch, int32_t segment);
    // The aspects of an image row: depth (and stencil) for a depth format, color for the rest and for frame targets
    rhi::ImageAspect AspectOfRow(const CompiledData& data, int32_t row);

    // DispatchThreadsOver an image whose extent was unknown at Compile (an AnyExtent import): the threads cover its
    // width, height, and depth or layers, as Layout counts a known extent.
    // `shift` is a plane's (PlaneExtentShiftOf) for DispatchThreadsOver a view, and 0 otherwise
    UInt3 GroupsOverImage(const GraphImpl& graph, int32_t row, int32_t shift, const lodestone::WorkgroupSize& workgroup);

    // Zeroes each copy in plan.Clears: the whole buffer, or every mip and layer of an image (in General).
    void RecordClears(const GraphImpl& graph, rhi::CommandBuffer& command_buffer);
    bool RecordDispatch(GraphImpl& graph,
                        rhi::CommandBuffer& command_buffer,
                        int32_t pass_index,
                        int32_t frame_slot,
                        int32_t& bound_pipeline);
    // `segment` -1: the whole frame. Otherwise only the work of that segment (PlanQueues).
    bool RecordFrame(GraphImpl& graph,
                     rhi::CommandBuffer& command_buffer,
                     int32_t frame_slot,
                     uint64_t signal_value,
                     int32_t segment);
    // CC-R2: every row a running pass uses that is Created and not Complete waits for its completion, from any
    // timeline. One wait per semaphore, at the highest value. With a lane, only the runs on that lane count, and the
    // acquired targets only on the graphics lane.
    void GatherWaits(GraphImpl& graph, std::optional<QueueLane> lane, std::vector<rhi::SemaphoreSubmitInfo>& waits);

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

namespace
{

    // A first allocation, a swap: the row's objects changed, so its barrier state, its descriptors and the
    // WhenInputsChange readers start again
    void StartRowEpoch(GraphImpl& graph, int32_t row)
    {
        ++graph.States[row].Epoch;
        graph.States[row].Readiness = ResourceReadiness::Pending;
        graph.States[row].InitialLayout = rhi::ImageLayout::Undefined;
        graph.AllRowsSettled = false;
        ++graph.SupplyGeneration;
        MarkRowChanged(graph.Compiled, row, graph.Controls);
    }

    // Makes every copy of every OfTarget image of `target` at the new allocation extent. A copy that has no object
    // yet (the first allocation) takes it at once; the others wait in NextImages for one swap.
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

    // One Tick swaps every new image of `target` in, once all of them exist (step 7, round 2 Q1)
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

void UpdateFrameConstants(GraphImpl& graph)
{
    LoomFrameConstants& constants = graph.FrameConstants;
    constants.Time = static_cast<float>(graph.TimeSeconds);
    constants.DeltaTime = graph.DeltaSeconds;
    constants.FrameIndex = static_cast<uint32_t>(graph.FrameIndex);
    constants.TargetCount = static_cast<uint32_t>(graph.Targets.size());

    for (size_t target = 0u; target < graph.Targets.size(); ++target)
    {
        const TargetExtents& extents = graph.Targets[target].Extents;
        LoomTargetInfo& info = constants.Targets[target];
        info.TargetExtent = { static_cast<uint32_t>(extents.Target.Width), static_cast<uint32_t>(extents.Target.Height) };
        info.AllocationExtent = { static_cast<uint32_t>(extents.Allocation.Width), static_cast<uint32_t>(extents.Allocation.Height) };
        info.RenderExtent = { static_cast<uint32_t>(extents.Render.Width), static_cast<uint32_t>(extents.Render.Height) };

        const float width = static_cast<float>(std::max(extents.Allocation.Width, 1));
        const float height = static_cast<float>(std::max(extents.Allocation.Height, 1));
        info.RenderToAllocation = { static_cast<float>(extents.Render.Width) / width,
                                    static_cast<float>(extents.Render.Height) / height };
    }
}

void FlushHostRows(GraphImpl& graph, int32_t frame_slot)
{
    for (int32_t hostRow = 0; hostRow < graph.Host.Count(); ++hostRow)
    {
        const std::span<const std::byte> bytes = graph.Host.PendingBytes(hostRow, frame_slot);

        if (bytes.empty() || graph.States[graph.Host.RowOf(hostRow)].Readiness != ResourceReadiness::Complete)
        {
            continue;
        }

        std::memcpy(HostCopyOf(graph, hostRow, frame_slot).Mapped.Get(), bytes.data(), bytes.size());
        graph.Host.MarkFlushed(hostRow, frame_slot);
    }
}

// The compile thread's results (round 2 Q6): one acquire load per pipeline, until every pipeline has settled. The
// Tick thread reports LM705, once per failed pipeline, because the sink is not thread-safe.
void PrepareBarrierAspects(GraphImpl& graph)
{
    const CompiledData& data = graph.Compiled.Data();
    graph.CopyAspects.resize(data.CopyRows.size());

    for (size_t copy = 0u; copy < data.CopyRows.size(); ++copy)
    {
        graph.CopyAspects[copy] = static_cast<VkImageAspectFlags>(AspectOfRow(data, data.CopyRows[copy]));
    }
}

void PollPipelines(GraphImpl& graph)
{
    if (graph.AllPipelinesSettled)
    {
        return;
    }

    bool settled = true;
    bool ready = true;

    for (size_t pipeline = 0u; pipeline < graph.PipelineStates.size(); ++pipeline)
    {
        const PipelineReadiness state = graph.PipelineAtomics[pipeline].load(std::memory_order_acquire);
        graph.PipelineStates[pipeline] = state;
        ready = ready && state == PipelineReadiness::Ready;

        if (state == PipelineReadiness::Pending)
        {
            settled = false;
            continue;
        }

        if (state == PipelineReadiness::Failed && graph.PipelineReported[pipeline] == 0u)
        {
            ReportPipeline(graph, static_cast<int32_t>(pipeline));
            graph.PipelineReported[pipeline] = 1u;
        }
    }

    graph.AllPipelinesSettled = settled;
    graph.AllPipelinesReady = ready;
}

// Spec 5.1 step 2. LM701 and LM702 are reported once per epoch.
void PollRows(GraphImpl& graph)
{
    // If nothing has changed since the last tick and poll, don't scan each row again!
    if (graph.AllRowsSettled)
    {
        return;
    }

    uint32_t createdCount{ 0u };
    uint32_t settledCount{ 0u };
    uint32_t completeCount{ 0u };

    for (int32_t row = 0; std::cmp_less(row,graph.Rows.size()); ++row)
    {
        RowRuntime& runtime = graph.Rows[row];
        ResourceState& state = graph.States[row];

        if (state.Readiness == ResourceReadiness::Complete ||
            state.Readiness == ResourceReadiness::Failed)
        {
            ++settledCount;
            completeCount += state.Readiness == ResourceReadiness::Complete ? 1u : 0u;
            continue;
        }

        const bool wasRecordable = state.Readiness == ResourceReadiness::Created;
        const int32_t hostRow = graph.Host.IndexOf(row);
        state.Readiness = hostRow >= 0 ? ReadinessOfHostRow(graph, hostRow) : ReadinessOfRow(graph, row);

        const bool exists = state.Readiness == ResourceReadiness::Created ||
                            state.Readiness == ResourceReadiness::Complete;

        // a supplied object must keep its import's promise
        if (exists && !runtime.ImportChecked && !runtime.Owned && !runtime.KindMismatch)
        {
            const ImportMismatch mismatch = CheckImport(graph.Compiled.Data(), row, runtime.Future.Description());
            runtime.ImportChecked = true;
            runtime.KindMismatch = !mismatch.FieldName.empty();

            if (runtime.KindMismatch)
            {
                ReportMismatch(graph, row, mismatch);
                runtime.Reported = state.Epoch;
            }
        }

        if (runtime.KindMismatch)
        {
            state.Readiness = ResourceReadiness::Failed;
        }

        // the row's passes wait for the views of its current object, too
        if (exists && !runtime.KindMismatch)
        {
            state.Readiness = ReadinessWithViews(graph, row, state.Readiness);
        }

        // a BindArray element that becomes recordable replaces the filler: WriteDescriptors must look again
        const bool recordable = state.Readiness == ResourceReadiness::Created || state.Readiness == ResourceReadiness::Complete;

        if (recordable && !wasRecordable)
        {
            ++graph.SupplyGeneration;
        }

        if (state.Readiness == ResourceReadiness::Failed && runtime.Reported != state.Epoch)
        {
            ReportRow(graph, DiagnosticCode::LM702, row);
            runtime.Reported = state.Epoch;
        }

        if (state.Readiness == ResourceReadiness::Created)
        {
            ++createdCount;
        }
        else if (state.Readiness == ResourceReadiness::Complete ||
                 state.Readiness == ResourceReadiness::Failed)
        {
            ++settledCount;
            completeCount += state.Readiness == ResourceReadiness::Complete ? 1u : 0u;
        }
    }

    graph.CreatedRowCount = createdCount;
    graph.AllRowsSettled = std::cmp_equal(settledCount, graph.Rows.size());
    // the frame-target rows after Rows are always Created (Realize)
    graph.AllRowsRecordable = std::cmp_equal(createdCount + completeCount, graph.Rows.size());
}

namespace
{

    // One write for a whole BindArray slot. An element with no object to read takes the filler's view; the pass
    // waits for the filler, so it is recordable when the pass runs. The scratch was reserved for every element.
    void WriteArraySlot(GraphImpl& graph, const BindingSlot& slot, int32_t slot_index, VkDescriptorSet set)
    {
        const CompiledData& data = graph.Compiled.Data();
        const VkImageLayout layout = static_cast<VkImageLayout>(data.SlotLayouts[slot_index]);
        const size_t firstInfo = graph.ImageInfoScratch.size();

        const auto viewOf = [&graph, &data](int32_t row)
        {
            return reinterpret_cast<VkImageView>(FutureOfCopy(graph, CopyOf(data, row, graph.FrameIndex, false)).Get().VkViewHandle);
        };

        const VkImageView filler = viewOf(slot.Resource.Value);

        for (int32_t element = 0; std::cmp_less(element, slot.ArrayCount); ++element)
        {
            const int32_t row = data.ArrayElements[slot.FirstElement + element].Value;
            const ResourceReadiness readiness = graph.States[row].Readiness;
            const bool recordable = readiness == ResourceReadiness::Created || readiness == ResourceReadiness::Complete;
            graph.ImageInfoScratch.push_back(VkDescriptorImageInfo{ VK_NULL_HANDLE, recordable ? viewOf(row) : filler, layout });
        }

        graph.WriteScratch.push_back(VkWriteDescriptorSet
        {
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            nullptr,
            set,
            slot.Binding,
            0u,
            slot.ArrayCount,
            VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
            &graph.ImageInfoScratch[firstInfo],
            nullptr,
            nullptr
        });
    }

}

// A frame slot's sets are rewritten only where a row changed epoch since the last write. The GPU is done with the
// slot (Tick checked its timeline value), so its sets may change.
void WriteDescriptors(GraphImpl& graph, int32_t frame_slot)
{
    const CompiledData& data = graph.Compiled.Data();
    graph.WriteScratch.clear();
    graph.BufferInfoScratch.clear();
    graph.ImageInfoScratch.clear();

    for (const int32_t passIndex : graph.Plan.Runs)
    {
        const BoundPass& bound = data.BoundPasses[passIndex];
        const PassRuntime& pass = graph.Passes[passIndex];

        if (bound.SlotCount == 0)
        {
            continue;
        }
        
        const int32_t instance = SetInstanceOf(pass, frame_slot, graph.FrameIndex);

        if (graph.InstanceGenerations[pass.FirstInstance + instance] == graph.SupplyGeneration)
        {
            continue;
        }

        graph.InstanceGenerations[pass.FirstInstance + instance] = graph.SupplyGeneration;

        for (int32_t slotOffset = 0; slotOffset < bound.SlotCount; ++slotOffset)
        {
            const BindingSlot& slot = data.Slots[bound.FirstSlot + slotOffset];
            const int32_t slotIndex = bound.FirstSlot + slotOffset;
            const size_t epochIndex = pass.FirstWrittenEpoch + static_cast<size_t>(instance) * bound.SlotCount + slotOffset;
            uint32_t& written = graph.WrittenEpochs[epochIndex];

            // LoomFrame: one buffer for the graph's life, so each set is written once
            if (slot.BuiltIn == BuiltInBinding::LoomFrame)
            {
                if (written != 0u)
                {
                    continue;
                }

                written = 1u;
                const VkWriteDescriptorSet frame
                {
                    VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    nullptr,
                    graph.DescriptorSets[pass.FirstSet + static_cast<size_t>(instance) * pass.GroupCount + slot.Group],
                    slot.Binding,
                    0u,
                    1u,
                    VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                    nullptr,
                    &graph.BufferInfoScratch.emplace_back(VkDescriptorBufferInfo
                    {
                        reinterpret_cast<VkBuffer>(graph.LoomFrameBuffer.Get().VkHandle),
                        0u,
                        VK_WHOLE_SIZE
                    }),
                    nullptr
                };

                graph.WriteScratch.push_back(frame);
                continue;
            }

            const int32_t row = slot.Resource.Value;

            // BindArray: few slots, so each write of the instance writes every element again
            if (slot.FirstElement >= 0)
            {
                WriteArraySlot(graph, slot, slotIndex, graph.DescriptorSets[pass.FirstSet + static_cast<size_t>(instance) * pass.GroupCount + slot.Group]);
                continue;
            }

            if (written == graph.States[row].Epoch)
            {
                continue;
            }

            written = graph.States[row].Epoch;
            const VkDescriptorSet set = graph.DescriptorSets[pass.FirstSet + static_cast<size_t>(instance) * pass.GroupCount + slot.Group];
            const bool writable = data.SlotReflectedAccess[slotIndex] != ResourceAccess::Read;
            // a history ring's copy for this frame; an instance always meets the same copies (Phases)
            const GraphicsResource& object = FutureOfCopy(graph, CopyOf(data, row, graph.FrameIndex, slot.Previous)).Get();

            VkWriteDescriptorSet write
            {
                VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                nullptr,
                set,
                slot.Binding,
                0u,
                1u,
                *ToDescriptorType(slot.Kind, writable),
                nullptr,
                nullptr,
                nullptr
            };

            // the scratch was reserved for every slot, so these pointers stay valid
            switch (slot.Kind)
            {
            case lodestone::BindingKind::Texture:
                [[fallthrough]];
            case lodestone::BindingKind::StorageTexture:
                // a view's slot reads its own view of the parent (PollRows made it for this epoch)
                write.pImageInfo = &graph.ImageInfoScratch.emplace_back(VkDescriptorImageInfo
                {
                    VK_NULL_HANDLE,
                    reinterpret_cast<VkImageView>(slot.View >= 0 ? graph.Views[slot.View].Future.Get().VkViewHandle :
                                                                   object.VkViewHandle),
                    static_cast<VkImageLayout>(data.SlotLayouts[slotIndex])
                });

                break;
            case lodestone::BindingKind::Sampler:
                write.pImageInfo = &graph.ImageInfoScratch.emplace_back(VkDescriptorImageInfo
                {
                    reinterpret_cast<VkSampler>(object.VkSamplerHandle),
                    VK_NULL_HANDLE,
                    VK_IMAGE_LAYOUT_UNDEFINED
                });

                break;
            default:
                write.pBufferInfo = &graph.BufferInfoScratch.emplace_back(VkDescriptorBufferInfo
                {
                    reinterpret_cast<VkBuffer>(object.VkHandle),
                    0u,
                    VK_WHOLE_SIZE
                });

                break;
            }

            graph.WriteScratch.push_back(write);
        }
    }

    if (!graph.WriteScratch.empty())
    {
        vkUpdateDescriptorSets(graph.VulkanDevice, static_cast<uint32_t>(graph.WriteScratch.size()),
                                graph.WriteScratch.data(), 0u, nullptr);
    }
}

void PlanPoison(GraphImpl& graph)
{
    const CompiledData& data = graph.Compiled.Data();
    graph.PoisonCopies.clear();
    graph.PoisonImages.clear();

    for (int32_t copy = 0; std::cmp_less(copy, graph.Sync.size()); ++copy)
    {
        const int32_t row = data.CopyRows[copy];

        if (IsFrameTargetRow(data, row))
        {
            continue;
        }

        // a GPU fill would replace what the app wrote
        if (graph.Host.IndexOf(row) >= 0)
        {
            continue;
        }

        const FrozenResource& frozen = data.Frozen.Resources[row];
        const ResourceState& state = graph.States[row];
        const bool exists = state.Readiness == ResourceReadiness::Created || state.Readiness == ResourceReadiness::Complete;
        const bool declared = frozen.Origin == ResourceOrigin::Declared;
        const bool newEpoch = graph.Sync[copy].Epoch != state.Epoch;

        if (!exists)
        {
            continue;
        }

        // a buffer: each new object, and each frame for a Frame buffer that nothing persists (an alias candidate)
        if (frozen.Kind == ResourceKind::Buffer)
        {
            const bool everyFrame = graph.PoisonEveryFrame[row] != 0u;
            const bool chosen = declared || graph.Debug.PoisonImports;

            if (chosen && (newEpoch || everyFrame))
            {
                graph.PoisonCopies.push_back(copy);
            }

            continue;
        }

        // a color image of the graph's own, once per object: an import's layout and usage are its supplier's, and
        // vkCmdClearColorImage cannot write depth or stencil
        const bool color = AspectOfRow(data, row) == rhi::ImageAspect::Color;

        if (frozen.Kind != ResourceKind::Image || !declared || !newEpoch || !color)
        {
            continue;
        }

        graph.PoisonCopies.push_back(copy);
        graph.PoisonImages.push_back(rhi::ImageBarrier
        {
            .Image = rhi::ImageHandle{ reinterpret_cast<uint64_t>(ImageOfCopy(graph, copy)) },
            .SrcStages = rhi::PipelineStage::AllCommands,
            .SrcAccess = rhi::Access::MemoryRead | rhi::Access::MemoryWrite,
            .DstStages = rhi::PipelineStage::AllTransfer,
            .DstAccess = rhi::Access::TransferWrite,
            .OldLayout = rhi::ImageLayout::Undefined,
            .NewLayout = rhi::ImageLayout::General,
            .Range = rhi::ImageSubresourceRange{ .Aspects = rhi::ImageAspect::Color },
        });

        // the epoch starts here, in General, so PlanBarriers does not start it again from Undefined
        graph.Sync[copy] = ResourceSync{ .Layout = rhi::ImageLayout::General, .Epoch = state.Epoch };
    }

}

namespace
{

    // LoomDebugModes::Poison: the copies that PlanPoison chose. Every earlier command goes before the fills, and the
    // fills go before every later command, so the planned barriers need not know about them.
    void RecordPoison(const GraphImpl& graph, rhi::CommandBuffer& command_buffer)
    {
        if (graph.PoisonCopies.empty())
        {
            return;
        }

        const CompiledData& data = graph.Compiled.Data();
        const VkCommandBuffer vulkanCommandBuffer = command_buffer.Handle().As<VkCommandBuffer>();
        const uint32_t word = graph.Debug.PoisonWord;

        const rhi::GlobalBarrier beforeFills
        {
            .SrcStages = rhi::PipelineStage::AllCommands,
            .SrcAccess = rhi::Access::MemoryRead | rhi::Access::MemoryWrite,
            .DstStages = rhi::PipelineStage::AllTransfer,
            .DstAccess = rhi::Access::TransferWrite,
        };

        command_buffer.Barrier(rhi::DependencyInfo{ std::span<const rhi::GlobalBarrier>{ &beforeFills, 1u }, {},
                                                    std::span<const rhi::ImageBarrier>{ graph.PoisonImages } });

        VkClearColorValue poison{};
        poison.uint32[0] = word;
        poison.uint32[1] = word;
        poison.uint32[2] = word;
        poison.uint32[3] = word;
        const VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0u, VK_REMAINING_MIP_LEVELS, 0u, VK_REMAINING_ARRAY_LAYERS };

        for (const int32_t copy : graph.PoisonCopies)
        {
            if (data.Frozen.Resources[data.CopyRows[copy]].Kind == ResourceKind::Buffer)
            {
                const GraphicsResource& object = FutureOfCopy(graph, copy).Get();
                command_buffer.FillBuffer(rhi::BufferHandle{ object.VkHandle }, 0u, VK_WHOLE_SIZE, word);
                continue;
            }

            vkCmdClearColorImage(vulkanCommandBuffer, ImageOfCopy(graph, copy), VK_IMAGE_LAYOUT_GENERAL, &poison, 1u, &range);
        }

        const rhi::GlobalBarrier afterFills
        {
            .SrcStages = rhi::PipelineStage::AllTransfer,
            .SrcAccess = rhi::Access::TransferWrite,
            .DstStages = rhi::PipelineStage::AllCommands,
            .DstAccess = rhi::Access::MemoryRead | rhi::Access::MemoryWrite,
        };

        command_buffer.Barrier(rhi::DependencyInfo{ std::span<const rhi::GlobalBarrier>{ &afterFills, 1u }, {}, {} });
    }

} // namespace

bool SubmitFrame(GraphImpl& graph, int32_t frame_slot, uint64_t signal_value)
{
    FrameSlotRuntime& slot = graph.FrameSlots[frame_slot];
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

namespace
{

    size_t LaneIndex(QueueLane lane)
    {
        return static_cast<size_t>(lane);
    }

    // Records one command buffer per segment, in plan order, into graph.SegmentCommandBuffers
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

    // A span over the semaphores pushed since `first`. SegmentSemaphores never grows past its reserve during a
    // submit, so the span stays valid.
    std::span<const rhi::SemaphoreSubmitInfo> SemaphoresSince(const GraphImpl& graph, size_t first)
    {
        return std::span<const rhi::SemaphoreSubmitInfo>{ graph.SegmentSemaphores.data() + first,
                                                          graph.SegmentSemaphores.size() - first };
    }

    // One batch per segment, into GraphicsBatches and ComputeBatches. A lane's first segment also waits for the
    // lane's outside waits (and the acquires, on graphics); the graphics lane's last segment also signals each
    // acquired target's render-done semaphore.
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

    // The most semaphores one submit can push: two per segment and the join, every outside wait, every target
    size_t SemaphoresNeeded(const GraphImpl& graph)
    {
        return graph.Plan.Segments.size() * 2u + 2u + graph.WaitScratch.size() + graph.ComputeWaitScratch.size() +
               graph.Targets.size();
    }

}

bool SubmitSegments(GraphImpl& graph, int32_t frame_slot, uint64_t signal_value)
{
    FrameSlotRuntime& slot = graph.FrameSlots[frame_slot];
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

namespace
{

    // Adds `blocks` to `merged`: a block of a later frame replaces it, a block of the same frame adds its scopes
    // Copies, not moves, so that `merged` and the taken blocks both keep their Timings capacity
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

    ResourceReadiness ReadinessOf(const rhi::ResourceFuture<GraphicsResource>& future)
    {
        switch (future.State())
        {
        case rhi::FutureState::Created:
        {
            const rhi::GpuWait completion = future.Completion();
            const bool unsubmitted = completion.Value != 0u && !completion.Submitted;
            return unsubmitted ? ResourceReadiness::Pending : ResourceReadiness::Created;
        }
        case rhi::FutureState::Complete:
            return ResourceReadiness::Complete;
        case rhi::FutureState::Failed:
            return ResourceReadiness::Failed;
        case rhi::FutureState::Pending:
            [[fallthrough]];
        case rhi::FutureState::Invalid:
            break;
        }

        return ResourceReadiness::Pending;
    }

    int32_t PlaneShiftOfView(const CompiledData& data, int32_t view)
    {
        const FrozenView& frozen = data.Frozen.Views[view];
        const FrozenResource& parent = data.Frozen.Resources[frozen.Parent.Value];
        return PlaneExtentShiftOf(ImageFormatOf(data.Frozen, parent), frozen.Plane);
    }

    // The usages of a view's slots: storage for a storage image, sampled for a sampled one. RhiResources needs the
    // usages that the plane format supports, not the parent's: an NV12 image also has video usages.
    ImageUsageBits ViewUsageOf(const CompiledData& data, int32_t view)
    {
        ImageUsageBits usage = ImageUsageBits::Invalid;

        for (const BindingSlot& slot : data.Slots)
        {
            if (slot.View != view)
            {
                continue;
            }

            usage |= slot.Kind == lodestone::BindingKind::StorageTexture ? ImageUsageBits::ComputeShaderUAV :
                                                                           ImageUsageBits::ComputeShaderSRV;
        }

        return usage;
    }

    // The view's object for the parent's current object. An old view goes to Retired, which destroys it after the
    // last submit. The supplier may already have destroyed the old image, which retires its views; the destroy then
    // reports StaleResource, which is fine.
    void MakeView(GraphImpl& graph, int32_t view)
    {
        const CompiledData& data = graph.Compiled.Data();
        const FrozenView& frozen = data.Frozen.Views[view];
        const int32_t row = frozen.Parent.Value;
        ViewRuntime& runtime = graph.Views[view];

        if (runtime.Future.State() != rhi::FutureState::Invalid)
        {
            graph.Retired.push_back(std::move(runtime.Future));
        }

        const ResourceDescription& parent = graph.Rows[row].Future.Description();
        const lodestone::TextureFormat parentFormat = ImageFormatOf(data.Frozen, data.Frozen.Resources[row]);

        ImageViewCreateInfo info{};
        info.ViewType = ImageViewType::Type2D;
        info.Range = ImageRange
        {
            .AspectMask = frozen.Plane == 0 ? ImageAspectFlags::Plane0 : ImageAspectFlags::Plane1,
            .BaseMipLevel = 0u,
            .LevelCount = std::max(static_cast<uint32_t>(parent.MipLevels), 1u),
            .BaseArrayLayer = 0u,
            .LayerCount = std::max(static_cast<uint32_t>(parent.ArrayLayers), 1u),
        };
        info.FormatOverride = ToImageFormat(PlaneFormatOf(parentFormat, frozen.Plane));
        info.Usage = ViewUsageOf(data, view);

        runtime.Future = graph.Resources.CreateImageView(graph.Rows[row].Future.Get(), info);
        runtime.Epoch = graph.States[row].Epoch;
    }

    ResourceReadiness ReadinessWithViews(GraphImpl& graph, int32_t row, ResourceReadiness readiness)
    {
        const CompiledData& data = graph.Compiled.Data();

        for (int32_t view = 0; std::cmp_less(view, graph.Views.size()); ++view)
        {
            if (data.Frozen.Views[view].Parent.Value != row)
            {
                continue;
            }

            ViewRuntime& runtime = graph.Views[view];

            if (runtime.Future.State() == rhi::FutureState::Invalid || runtime.Epoch != graph.States[row].Epoch)
            {
                MakeView(graph, view);
            }

            const rhi::FutureState made = runtime.Future.State();

            if (made == rhi::FutureState::Failed)
            {
                return ResourceReadiness::Failed;
            }

            if (made != rhi::FutureState::Complete && made != rhi::FutureState::Created)
            {
                readiness = ResourceReadiness::Pending;
            }
        }

        return readiness;
    }

    ResourceReadiness ReadinessOfHostRow(GraphImpl& graph, int32_t host_row)
    {
        const size_t slotCount = graph.FrameSlots.size();
        const size_t first = static_cast<size_t>(host_row) * slotCount;
        bool mapped = true;

        for (size_t index = first; index < first + slotCount; ++index)
        {
            HostCopy& copy = graph.HostCopies[index];
            const ResourceReadiness made = ReadinessOf(copy.Future);

            if (made == ResourceReadiness::Failed || copy.Mapped.State() == rhi::FutureState::Failed)
            {
                return ResourceReadiness::Failed;
            }

            if (made == ResourceReadiness::Complete && copy.Mapped.State() == rhi::FutureState::Invalid)
            {
                copy.Mapped = graph.Resources.MapBuffer(copy.Future.Get(), graph.Host.ByteSizeOf(host_row), 0u);
            }

            mapped = mapped && copy.Mapped.State() == rhi::FutureState::Complete;
        }

        return mapped && graph.Host.IsWritten(host_row) ? ResourceReadiness::Complete : ResourceReadiness::Pending;
    }

    // A history ring is as ready as its least ready copy: Failed, then Pending, then Created, then Complete.
    ResourceReadiness ReadinessOfRow(const GraphImpl& graph, int32_t row)
    {
        const CompiledData& data = graph.Compiled.Data();
        ResourceReadiness readiness = ReadinessOf(graph.Rows[row].Future);

        for (int32_t extra = 1; extra < data.CopyCounts[row]; ++extra)
        {
            const ResourceReadiness copy = ReadinessOf(FutureOfCopy(graph, data.ExtraCopyBase[row] + extra - 1));
            const bool worse = copy == ResourceReadiness::Failed ||
                            (readiness != ResourceReadiness::Failed && static_cast<uint8_t>(copy) < static_cast<uint8_t>(readiness));

            if (worse)
            {
                readiness = copy;
            }
        }

        return readiness;
    }

    void ReportRow(GraphImpl& graph, DiagnosticCode code, int32_t row)
    {
        const FrozenResource& frozen = graph.Compiled.Data().Frozen.Resources[row];

        Diagnostic diag
        {
            .Code = code,
            .Severity = DefaultSeverityOf(code),
            .Where = frozen.Where,
            .Resource = frozen.Key,
        };

        graph.Sink.Report(diag);
    }

    void ReportPipeline(GraphImpl& graph, int32_t pipeline)
    {
        const CompiledData& data = graph.Compiled.Data();
        const FrozenPass& pass = data.Frozen.Passes[data.Pipelines[pipeline].LayoutPass];

        const auto isThisPipeline = [pipeline](const PipelineJob& job)
        {
            return job.Pipeline == pipeline;
        };

        const auto job = std::ranges::find_if(graph.PipelineJobs, isThisPipeline);
        const bool known = job != graph.PipelineJobs.end();

        Diagnostic diag
        {
            .Code = DiagnosticCode::LM705,
            .Severity = DefaultSeverityOf(DiagnosticCode::LM705),
            .Where = pass.Where,
            .Pass = pass.Key,
            .Actual = DiagnosticValue
            {
                .FieldName = "Result",
                .Kind = DiagnosticValueKind::Text,
                .Text = known ? job->FailureText : std::string_view{ "unknown" },
                .Integer = known ? job->FailureCode : 0,
                .Real = 0.0,
            },
        };

        graph.Sink.Report(diag);
    }

    ImportMismatch KindMismatchOf(std::string_view expected)
    {
        return ImportMismatch{ .FieldName = "Type",
                               .Kind = DiagnosticValueKind::Text,
                               .ExpectedText = expected,
                               .ActualText = "another kind" };
    }

    ImportMismatch IntegerMismatch(std::string_view field_name, int64_t expected, int64_t actual)
    {
        return ImportMismatch{ .FieldName = field_name,
                               .Kind = DiagnosticValueKind::Integer,
                               .Expected = expected,
                               .Actual = actual };
    }

    ImportMismatch CheckBufferImport(const CompiledData& data, int32_t row, const ResourceDescription& description)
    {
        if (description.Type != ResourceType::Buffer)
        {
            return KindMismatchOf("Buffer");
        }

        const int64_t promised = data.Sized.Resources[row].ByteSize;

        if (promised != k_UnknownByteSize && std::cmp_less(description.ByteSize,promised))
        {
            return IntegerMismatch("ByteSize", promised, static_cast<int64_t>(description.ByteSize));
        }

        return ImportMismatch{};
    }

    // An image: its format and layer count; for an Exact expectation, its extent and mip count too.
    ImportMismatch CheckImageImport(const CompiledData& data, int32_t row, const ResourceDescription& description)
    {
        if (description.Type != ResourceType::Image)
        {
            return KindMismatchOf("Image");
        }

        const ImageExpectation& expected = data.Frozen.Imports[data.Frozen.Resources[row].DeclarationIndex].Expectation;
        const std::optional<lodestone::TextureFormat> format = ToTextureFormat(description.Format);

        if (format != expected.Format)
        {
            return ImportMismatch{ .FieldName = "Format", .Kind = DiagnosticValueKind::Text,
                                   .ExpectedText = TextureFormatName(expected.Format),
                                   .ActualText = format.has_value() ? TextureFormatName(*format) : "no Lodestone format" };
        }

        if (description.ArrayLayers != expected.Layers)
        {
            return IntegerMismatch("Layers", expected.Layers, description.ArrayLayers);
        }

        if (expected.Kind != ImageExpectation::Kind::Exact)
        {
            return ImportMismatch{};
        }

        const std::array<ImportMismatch, 4u> exact
        {
            IntegerMismatch("Width", expected.Width, description.Width),
            IntegerMismatch("Height", expected.Height, description.Height),
            IntegerMismatch("Depth", expected.Depth, description.Depth),
            IntegerMismatch("MipLevels", expected.MipLevels, description.MipLevels),
        };

        for (const ImportMismatch& axis : exact)
        {
            if (axis.Expected != axis.Actual)
            {
                return axis;
            }
        }

        return ImportMismatch{};
    }

    ImportMismatch CheckImport(const CompiledData& data, int32_t row, const ResourceDescription& description)
    {

        if (data.Frozen.Resources[row].Kind == ResourceKind::Image)
        {
            return CheckImageImport(data, row, description);
        }

        return CheckBufferImport(data, row, description);
    }

    void ReportMismatch(GraphImpl& graph, int32_t row, const ImportMismatch& mismatch)
    {
        const FrozenResource& frozen = graph.Compiled.Data().Frozen.Resources[row];

        Diagnostic diag
        {
            .Code = DiagnosticCode::LM701,
            .Severity = DefaultSeverityOf(DiagnosticCode::LM701),
            .Where = frozen.Where,
            .Resource = frozen.Key,
        };

        diag.Expected = DiagnosticValue{ .FieldName = mismatch.FieldName, .Kind = mismatch.Kind,
                                         .Text = mismatch.ExpectedText, .Integer = mismatch.Expected };
        diag.Actual = DiagnosticValue{ .FieldName = mismatch.FieldName, .Kind = mismatch.Kind,
                                       .Text = mismatch.ActualText, .Integer = mismatch.Actual };
        graph.Sink.Report(diag);
    }

    rhi::BufferHandle BufferOfRow(const GraphImpl& graph, int32_t row)
    {
        return rhi::BufferHandle{ FutureOfCopy(graph, row).Get().VkHandle };
    }

    // The stages and accesses that a compute queue has
    constexpr rhi::PipelineStage k_ComputeLaneStages = rhi::PipelineStage::TopOfPipe | rhi::PipelineStage::DrawIndirect |
                                                       rhi::PipelineStage::ComputeShader | rhi::PipelineStage::AllTransfer |
                                                       rhi::PipelineStage::BottomOfPipe | rhi::PipelineStage::Host |
                                                       rhi::PipelineStage::AllCommands |
                                                       rhi::PipelineStage::ConditionalRendering | rhi::PipelineStage::Copy |
                                                       rhi::PipelineStage::Clear | rhi::PipelineStage::CopyIndirect;

    constexpr rhi::Access k_ComputeLaneAccesses = rhi::Access::IndirectCommandRead | rhi::Access::UniformRead |
                                                  rhi::Access::ShaderRead | rhi::Access::ShaderWrite |
                                                  rhi::Access::TransferRead | rhi::Access::TransferWrite |
                                                  rhi::Access::HostRead | rhi::Access::HostWrite |
                                                  rhi::Access::MemoryRead | rhi::Access::MemoryWrite |
                                                  rhi::Access::ConditionalRenderingRead | rhi::Access::ShaderSampledRead |
                                                  rhi::Access::ShaderStorageRead | rhi::Access::ShaderStorageWrite;

    // A barrier on the compute lane keeps only what a compute queue has. The part it drops is work on the graphics
    // queue, which the segment's semaphore wait already ordered. A scope that loses stages waits on all commands, so
    // that the barrier (a layout change) still chains after the wait.
    SyncScope ScopeOnLane(const SyncScope& scope, QueueLane lane)
    {
        if (lane == QueueLane::Graphics)
        {
            return scope;
        }

        const rhi::PipelineStage kept = scope.Stages & k_ComputeLaneStages;
        const rhi::Access accesses = scope.Accesses & k_ComputeLaneAccesses;

        if (kept == scope.Stages)
        {
            return SyncScope{ .Stages = kept, .Accesses = accesses };
        }

        return SyncScope{ .Stages = rhi::PipelineStage::AllCommands, .Accesses = accesses };
    }

    // The lane of a segment; the graphics lane for -1 (the whole frame on one queue)
    QueueLane LaneOfSegment(const GraphImpl& graph, int32_t segment)
    {
        return segment < 0 ? QueueLane::Graphics : graph.Plan.Segments[segment].Lane;
    }

    // True when the segment records this barrier: always for -1, else when PlanQueues gave it to the segment
    bool SegmentRecords(const GraphImpl& graph, int32_t barrier, int32_t segment)
    {
        if (segment < 0)
        {
            return true;
        }

        const size_t lane = static_cast<size_t>(LaneOfSegment(graph, segment));
        return graph.Plan.BarrierSegments[barrier][lane] == segment;
    }

    void RecordBatch(GraphImpl& graph, rhi::CommandBuffer& command_buffer, const BarrierBatch& batch, int32_t segment)
    {
        VkMemoryBarrier2 merged{ .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
        bool anyGlobal = false;
        graph.ImageBarrierScratch.clear();
        const QueueLane lane = LaneOfSegment(graph, segment);

        for (int32_t index = batch.FirstBarrier; index < batch.FirstBarrier + batch.Count; ++index)
        {
            if (!SegmentRecords(graph, index, segment))
            {
                continue;
            }

            const PlannedBarrier& planned = graph.Plan.Barriers[index];
            const SyncScope before = ScopeOnLane(planned.Before, lane);
            const SyncScope after = ScopeOnLane(planned.After, lane);

            // every mip and layer, of the aspects the image has. rhi's stage, access and layout values are Vulkan's
            // (RhiSystem converts them with a cast)
            if (planned.ChangesLayout())
            {
                graph.ImageBarrierScratch.push_back(VkImageMemoryBarrier2
                {
                    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                    .srcStageMask = static_cast<VkPipelineStageFlags2>(before.Stages),
                    .srcAccessMask = static_cast<VkAccessFlags2>(before.Accesses),
                    .dstStageMask = static_cast<VkPipelineStageFlags2>(after.Stages),
                    .dstAccessMask = static_cast<VkAccessFlags2>(after.Accesses),
                    .oldLayout = static_cast<VkImageLayout>(planned.OldLayout),
                    .newLayout = static_cast<VkImageLayout>(planned.NewLayout),
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = ImageOfCopy(graph, planned.Resource),
                    .subresourceRange = VkImageSubresourceRange
                    {
                        graph.CopyAspects[planned.Resource],
                        0u,
                        VK_REMAINING_MIP_LEVELS,
                        0u,
                        VK_REMAINING_ARRAY_LAYERS
                    },
                });

                continue;
            }

            merged.srcStageMask |= static_cast<VkPipelineStageFlags2>(before.Stages);
            merged.srcAccessMask |= static_cast<VkAccessFlags2>(before.Accesses);
            merged.dstStageMask |= static_cast<VkPipelineStageFlags2>(after.Stages);
            merged.dstAccessMask |= static_cast<VkAccessFlags2>(after.Accesses);
            anyGlobal = true;
        }

        // Poison (MemoryAliasing::OnPoisoned): the batch's barrier also orders the fills, the fills write the poison
        // into each buffer that takes its memory over here, and a second barrier orders the first uses after them
        rhi::GlobalBarrier afterPoison{ .SrcStages = rhi::PipelineStage::AllTransfer, .SrcAccess = rhi::Access::TransferWrite };
        bool anyPoison = false;

        if (graph.Aliases.Poison)
        {
            const CompiledData& data = graph.Compiled.Data();

            for (int32_t index = batch.FirstBarrier; index < batch.FirstBarrier + batch.Count; ++index)
            {
                const PlannedBarrier& planned = graph.Plan.Barriers[index];
                const bool buffer = data.Frozen.Resources[data.CopyRows[planned.Resource]].Kind == ResourceKind::Buffer;

                if (!planned.Takeover || !buffer || !SegmentRecords(graph, index, segment))
                {
                    continue;
                }

                const SyncScope after = ScopeOnLane(planned.After, lane);
                afterPoison.DstStages |= after.Stages;
                afterPoison.DstAccess |= after.Accesses;
                anyPoison = true;
            }
        }

        if (anyPoison)
        {
            merged.dstStageMask |= static_cast<VkPipelineStageFlags2>(rhi::PipelineStage::AllTransfer);
            merged.dstAccessMask |= static_cast<VkAccessFlags2>(rhi::Access::TransferWrite);
            anyGlobal = true;
        }

        // a segment can record none of a batch: its barriers are on the other lane
        if (!anyGlobal && graph.ImageBarrierScratch.empty())
        {
            return;
        }

        // straight to Vulkan: CommandBuffer::Barrier would copy each barrier into its own arrays first
        const VkDependencyInfo dependencies
        {
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .memoryBarrierCount = anyGlobal ? 1u : 0u,
            .pMemoryBarriers = &merged,
            .imageMemoryBarrierCount = static_cast<uint32_t>(graph.ImageBarrierScratch.size()),
            .pImageMemoryBarriers = graph.ImageBarrierScratch.data(),
        };

        vkCmdPipelineBarrier2(command_buffer.Handle().As<VkCommandBuffer>(), &dependencies);

        if (!anyPoison)
        {
            return;
        }

        const CompiledData& data = graph.Compiled.Data();

        for (int32_t index = batch.FirstBarrier; index < batch.FirstBarrier + batch.Count; ++index)
        {
            const PlannedBarrier& planned = graph.Plan.Barriers[index];
            const bool buffer = data.Frozen.Resources[data.CopyRows[planned.Resource]].Kind == ResourceKind::Buffer;

            if (!planned.Takeover || !buffer || !SegmentRecords(graph, index, segment))
            {
                continue;
            }

            const GraphicsResource& object = FutureOfCopy(graph, planned.Resource).Get();
            command_buffer.FillBuffer(rhi::BufferHandle{ object.VkHandle }, 0u, VK_WHOLE_SIZE, k_AliasPoisonWord);
        }

        command_buffer.Barrier(rhi::DependencyInfo{ std::span<const rhi::GlobalBarrier>{ &afterPoison, 1u }, {}, {} });
    }

    UInt3 GroupsOverImage(const GraphImpl& graph, int32_t row, int32_t shift, const lodestone::WorkgroupSize& workgroup)
    {
        constexpr static UInt3 k_One{ 1u, 1u, 1u };
        const ResourceDescription& description = graph.Rows[row].Future.Description();

        const bool volume = description.Dimensions == ImageType::Type3D;
        const uint32_t threadZ = volume ? std::max(static_cast<uint32_t>(description.Depth), 1u) :
                                          std::max(static_cast<uint32_t>(description.ArrayLayers), 1u);
        // a plane's side is rounded up, as Vulkan rounds it
        const uint32_t planeRound = (1u << shift) - 1u;
        UInt3 threadsInt
        {
            (static_cast<uint32_t>(description.Width) + planeRound) >> shift,
            (static_cast<uint32_t>(description.Height) + planeRound) >> shift,
            threadZ
        };
        
        // make sure x,y,z are at least 1
        threadsInt = threadsInt.Max(k_One);

        const UInt3 sizesInt{ workgroup.X, workgroup.Y, workgroup.Z };
        
        return (threadsInt + sizesInt - k_One) / sizesInt;
    }

    void RecordClears(const GraphImpl& graph, rhi::CommandBuffer& command_buffer)
    {
        const CompiledData& data = graph.Compiled.Data();
        const VkCommandBuffer vulkanCommandBuffer = command_buffer.Handle().As<VkCommandBuffer>();

        for (const int32_t copy : graph.Plan.Clears)
        {
            const VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0u, VK_REMAINING_MIP_LEVELS, 0u, VK_REMAINING_ARRAY_LAYERS };

            // a frame target whose writers skipped: its fallback color (step 7), through an empty rendering pass,
            // because a swapchain image has color-attachment usage only
            if (IsFrameTargetRow(data, copy))
            {
                const int32_t target = FrameTargetOfRow(data, copy);
                const Extent2D extent = graph.Targets[target].Acquired->Extent;

                const rhi::ColorAttachment color
                {
                    .ImageView = rhi::ImageViewHandle{ reinterpret_cast<uint64_t>(ViewOfCopy(graph, copy)) },
                    .Layout = rhi::ImageLayout::ColorAttachment,
                    .LoadOp = rhi::LoadOp::Clear,
                    .StoreOp = rhi::StoreOp::Store,
                    .ClearValue = data.FrameTargets[target].Fallback.ClearColor,
                };

                rhi::RenderingInfo rendering{};
                rendering.ColorAttachments = std::span<const rhi::ColorAttachment>{ &color, 1u };
                rendering.RenderArea = rhi::Rect2D{ 0, 0, static_cast<uint32_t>(std::max(extent.Width, 1)),
                                                    static_cast<uint32_t>(std::max(extent.Height, 1)) };
                command_buffer.BeginRendering(rendering);
                command_buffer.EndRendering();
                continue;
            }

            const GraphicsResource& object = FutureOfCopy(graph, copy).Get();

            if (data.Frozen.Resources[data.CopyRows[copy]].Kind != ResourceKind::Image)
            {
                command_buffer.FillBuffer(rhi::BufferHandle{ object.VkHandle }, 0u, VK_WHOLE_SIZE, 0u);
                continue;
            }

            const VkClearColorValue zero{};
            vkCmdClearColorImage(vulkanCommandBuffer, reinterpret_cast<VkImage>(object.VkHandle), VK_IMAGE_LAYOUT_GENERAL,
                                 &zero, 1u, &range);
        }
    }

    rhi::ImageAspect AspectOfRow(const CompiledData& data, int32_t row)
    {
        if (IsFrameTargetRow(data, row) || data.Frozen.Resources[row].Kind != ResourceKind::Image)
        {
            return rhi::ImageAspect::Color;
        }

        const lodestone::TextureFormat format = ImageFormatOf(data.Frozen, data.Frozen.Resources[row]);

        switch (format)
        {
        case lodestone::TextureFormat::Depth24PlusStencil8:
            return rhi::ImageAspect::Depth | rhi::ImageAspect::Stencil;
        case lodestone::TextureFormat::Depth16Unorm:
            [[fallthrough]];
        case lodestone::TextureFormat::Depth24Plus:
            [[fallthrough]];
        case lodestone::TextureFormat::Depth32Float:
            return rhi::ImageAspect::Depth;
        default:
            break;
        }

        return rhi::ImageAspect::Color;
    }

    // The layout this pass's use of `row` needs (Compile may have made it General for its level)
    rhi::ImageLayout LayoutOfUse(const CompiledData& data, int32_t pass_index, int32_t row)
    {
        const CompiledPass& pass = data.Passes[pass_index];

        for (int32_t useIndex = pass.FirstUse; useIndex < pass.FirstUse + pass.UseCount; ++useIndex)
        {
            if (data.Uses[useIndex].Resource == row && !data.Uses[useIndex].Previous)
            {
                return data.Uses[useIndex].Layout;
            }
        }

        return rhi::ImageLayout::Undefined;
    }

    // The extent one attachment can draw into: a frame target's acquired image; an OfTarget image's part that the
    // render extent covers (step 7 Q4); any other image's own extent
    Extent2D ExtentOfAttachment(const GraphImpl& graph, int32_t row)
    {
        const CompiledData& data = graph.Compiled.Data();

        if (IsFrameTargetRow(data, row))
        {
            const TargetRuntime& target = graph.Targets[FrameTargetOfRow(data, row)];
            return target.Acquired.has_value() ? target.Acquired->Extent : Extent2D{};
        }

        const int32_t target = TargetOfImage(data, row);

        if (target >= 0)
        {
            const float scale = data.Frozen.Images[data.Frozen.Resources[row].DeclarationIndex].Declaration.Extent.Scale;
            return ScaledExtent(graph.Targets[target].Extents.Render, scale);
        }

        const ImageExtent& extent = data.Sized.Resources[row].Extent;
        return Extent2D{ .Width = extent.Width, .Height = extent.Height };
    }

    // The render area of a pass: what every attachment covers
    Extent2D RenderAreaOf(const GraphImpl& graph, const CompiledPass& pass)
    {
        const CompiledData& data = graph.Compiled.Data();
        Extent2D area{ .Width = std::numeric_limits<int32_t>::max(), .Height = std::numeric_limits<int32_t>::max() };

        for (int32_t index = pass.FirstAttachment; index < pass.FirstAttachment + pass.AttachmentCount; ++index)
        {
            const Extent2D extent = ExtentOfAttachment(graph, data.Attachments[index].Row);
            area.Width = std::min(area.Width, extent.Width);
            area.Height = std::min(area.Height, extent.Height);
        }

        return pass.AttachmentCount > 0 ? area : Extent2D{};
    }

    rhi::LoadOp ToLoadOp(AttachmentLoad load)
    {
        switch (load)
        {
        case AttachmentLoad::Clear:
            return rhi::LoadOp::Clear;
        case AttachmentLoad::DontCare:
            return rhi::LoadOp::DontCare;
        case AttachmentLoad::Keep:
            [[fallthrough]];
        case AttachmentLoad::Invalid:
            break;
        }

        return rhi::LoadOp::Load;
    }

    // Begins rendering into the pass's attachments (the role switch of step 7 Q3), and sets the viewport (negative
    // height: Y-up NDC on Vulkan as on WebGPU, step 7 round 2 Q4) and the scissor
    void BeginPassRendering(const GraphImpl& graph, rhi::CommandBuffer& command_buffer, int32_t pass_index, Extent2D area)
    {
        const CompiledData& data = graph.Compiled.Data();
        const CompiledPass& pass = data.Passes[pass_index];
        std::array<rhi::ColorAttachment, 8u> colors{};
        uint32_t colorCount = 0u;
        std::optional<rhi::DepthStencilAttachment> depth;

        for (int32_t index = pass.FirstAttachment; index < pass.FirstAttachment + pass.AttachmentCount; ++index)
        {
            const CompiledAttachment& attachment = data.Attachments[index];
            const rhi::ImageViewHandle view{ reinterpret_cast<uint64_t>(ViewOfCopy(graph, CopyOf(data, attachment.Row, graph.FrameIndex, false))) };
            const rhi::ImageLayout layout = LayoutOfUse(data, pass_index, attachment.Row);
            const rhi::StoreOp store = attachment.Store == AttachmentStore::DontCare ? rhi::StoreOp::DontCare : rhi::StoreOp::Store;

            switch (attachment.Role)
            {
            case AttachmentRole::Color:
            {
                const uint32_t slot = static_cast<uint32_t>(attachment.Slot);

                // Layout checked the slots against maxColorAttachments (LM601)
                if (slot >= colors.size())
                {
                    break;
                }

                colors[slot] = rhi::ColorAttachment
                {
                    .ImageView = view,
                    .Layout = layout,
                    .LoadOp = ToLoadOp(attachment.Load),
                    .StoreOp = store,
                    .ClearValue = attachment.ClearValue,
                };

                colorCount = std::max(colorCount, slot + 1u);
                break;
            }
            case AttachmentRole::Depth:
            {
                const bool stencil = AspectOfRow(data, attachment.Row) != rhi::ImageAspect::Depth;
                rhi::DepthStencilAttachment target{};
                target.ImageView = view;
                target.Layout = layout;
                target.HasStencil = stencil;
                target.DepthLoadOp = ToLoadOp(attachment.Load);
                // a read-only depth use must not store: STORE and DONT_CARE are both writes, with no barrier for them
                const bool readOnly = layout == rhi::ImageLayout::DepthReadOnly;
                target.DepthStoreOp = readOnly ? rhi::StoreOp::None : store;
                target.StencilStoreOp = readOnly ? rhi::StoreOp::None : rhi::StoreOp::DontCare;
                target.ClearValue = rhi::ClearDepthStencilValue{ attachment.ClearValue.x, 0u };
                depth = target;
                break;
            }
            case AttachmentRole::Invalid:
                break;
            }
        }

        const uint32_t width = static_cast<uint32_t>(std::max(area.Width, 1));
        const uint32_t height = static_cast<uint32_t>(std::max(area.Height, 1));

        rhi::RenderingInfo rendering{};
        rendering.ColorAttachments = std::span<const rhi::ColorAttachment>{ colors.data(), colorCount };
        rendering.DepthStencilAttachment = depth;
        rendering.RenderArea = rhi::Rect2D{ 0, 0, width, height };
        command_buffer.BeginRendering(rendering);

        const rhi::Viewport viewport{ 0.0f, static_cast<float>(height), static_cast<float>(width), -static_cast<float>(height), 0.0f, 1.0f };
        command_buffer.SetViewports(std::span{ &viewport, 1u });
        command_buffer.SetScissors(std::span{ &rendering.RenderArea, 1u });
    }

    // The descriptor sets and the params of a pass that has a pipeline
    void BindPassResources(GraphImpl& graph, rhi::CommandBuffer& command_buffer, int32_t pass_index, int32_t frame_slot,
                           rhi::PipelineBindPoint bind_point)
    {
        const CompiledData& data = graph.Compiled.Data();
        const PipelineRuntime& pipeline = graph.Pipelines[data.LaidOut.Passes[pass_index].Pipeline];
        const PassRuntime& pass = graph.Passes[pass_index];

        if (pass.GroupCount > 0)
        {
            const int32_t instance = SetInstanceOf(pass, frame_slot, graph.FrameIndex);
            const VkDescriptorSet* setsStart = &graph.DescriptorSets[pass.FirstSet + static_cast<size_t>(instance) * pass.GroupCount];

            const std::span<const rhi::DescriptorSetHandle> descriptorSets
            {
                reinterpret_cast<const rhi::DescriptorSetHandle*>(setsStart),
                static_cast<size_t>(pass.GroupCount)
            };

            command_buffer.BindDescriptorSets(bind_point, pipeline.LayoutHandle, 0u, descriptorSets);
        }

        const int32_t params = data.Passes[pass_index].Params;

        if (pipeline.PushBytes > 0u && params >= 0)
        {
            command_buffer.PushConstants(pipeline.LayoutHandle, pipeline.PushStages, 0u, graph.Params.Bytes(params));
        }
    }

    VkBuffer BufferOfStatement(const GraphImpl& graph, ResourceIndex resource)
    {
        if (!resource.IsValid())
        {
            return VK_NULL_HANDLE;
        }

        return reinterpret_cast<VkBuffer>(FutureOfCopy(graph, resource.Value).Get().VkHandle);
    }

    bool RecordDraw(GraphImpl& graph, rhi::CommandBuffer& command_buffer, int32_t pass_index, int32_t frame_slot,
                    int32_t& bound_pipeline)
    {
        const CompiledData& data = graph.Compiled.Data();
        const int32_t pipelineIndex = data.LaidOut.Passes[pass_index].Pipeline;
        const PipelineRuntime& pipeline = graph.Pipelines[pipelineIndex];
        const PipelineDescription& description = data.LaidOut.Pipelines[pipelineIndex];
        const VkCommandBuffer vulkanCommandBuffer = command_buffer.Handle().As<VkCommandBuffer>();

        // the draw state belongs to the pipeline, so it is set again only when the pipeline changes
        if (pipelineIndex != bound_pipeline)
        {
            if (command_buffer.BindShaders(*pipeline.Program).IsFailure())
            {
                return false;
            }

            uint32_t colorSlots = 0u;

            for (const LaidOutColor& color : description.Colors)
            {
                colorSlots = std::max(colorSlots, static_cast<uint32_t>(color.Slot) + 1u);
            }

            RecordDrawState(graph.Raster, vulkanCommandBuffer, description, colorSlots);
            bound_pipeline = pipelineIndex;
        }

        BindPassResources(graph, command_buffer, pass_index, frame_slot, rhi::PipelineBindPoint::Graphics);

        const CompiledPass& pass = data.Passes[pass_index];
        const FrozenPass& frozen = data.Frozen.Passes[pass_index];
        BeginPassRendering(graph, command_buffer, pass_index, RenderAreaOf(graph, pass));
        const DrawBuffers buffers
        {
            .Arguments = BufferOfStatement(graph, frozen.Draw.Arguments),
            .Count = BufferOfStatement(graph, frozen.Draw.Count),
            .Indices = BufferOfStatement(graph, frozen.Index.Buffer),
        };

        RecordDrawCommand(graph.Mesh, vulkanCommandBuffer, frozen, buffers);
        command_buffer.EndRendering();
        return true;
    }

    // A Record pass: a rendering scope around the callback when it declared targets (step 7 Q7), then every piece of
    // command buffer state counts as unknown (round 2 Q5)
    void RecordCallback(GraphImpl& graph, rhi::CommandBuffer& command_buffer, int32_t pass_index, int32_t& bound_pipeline)
    {
        const CompiledData& data = graph.Compiled.Data();
        const CompiledPass& pass = data.Passes[pass_index];
        const Extent2D area = RenderAreaOf(graph, pass);
        const bool rendering = pass.AttachmentCount > 0;

        if (rendering)
        {
            BeginPassRendering(graph, command_buffer, pass_index, area);
        }

        RecordContext context{ graph, command_buffer, pass_index, area };
        data.Frozen.Passes[pass_index].Recorder(context);

        if (rendering)
        {
            command_buffer.EndRendering();
        }

        bound_pipeline = -1;
    }

    // LoomFrame: this Tick's values, written by the GPU in order with the frames around it
    void RecordFrameConstants(const GraphImpl& graph, rhi::CommandBuffer& command_buffer)
    {
        const VkBuffer buffer = reinterpret_cast<VkBuffer>(graph.LoomFrameBuffer.Get().VkHandle);

        // the last frame's reads finish before the write; the write is visible to this frame's reads
        const rhi::GlobalBarrier beforeWrite
        {
            .SrcStages = rhi::PipelineStage::AllCommands,
            .SrcAccess = rhi::Access::None,
            .DstStages = rhi::PipelineStage::AllTransfer,
            .DstAccess = rhi::Access::TransferWrite,
        };

        command_buffer.Barrier(rhi::DependencyInfo{ std::span{ &beforeWrite, 1u }, {}, {} });
        vkCmdUpdateBuffer(command_buffer.Handle().As<VkCommandBuffer>(), buffer, 0u, sizeof(LoomFrameConstants),
                          &graph.FrameConstants);

        const rhi::GlobalBarrier afterWrite
        {
            .SrcStages = rhi::PipelineStage::AllTransfer,
            .SrcAccess = rhi::Access::TransferWrite,
            .DstStages = rhi::PipelineStage::AllCommands,
            .DstAccess = rhi::Access::UniformRead,
        };

        command_buffer.Barrier(rhi::DependencyInfo{ std::span{ &afterWrite, 1u }, {}, {} });
    }

    bool RecordDispatch(GraphImpl& graph,
                        rhi::CommandBuffer& command_buffer,
                        int32_t pass_index,
                        int32_t frame_slot,
                        int32_t& bound_pipeline)
    {
        const CompiledData& data = graph.Compiled.Data();
        const LaidOutPass& laidOut = data.LaidOut.Passes[pass_index];
        const PipelineRuntime& pipeline = graph.Pipelines[laidOut.Pipeline];

        // Because our pipelines are flattened and deduplicated tables, if the indices
        // are the same we can skip binding the pipeline again!
        if (laidOut.Pipeline != bound_pipeline)
        {
            if (command_buffer.BindShaders(*pipeline.Program).IsFailure())
            {
                return false;
            }

            bound_pipeline = laidOut.Pipeline;
        }

        BindPassResources(graph, command_buffer, pass_index, frame_slot, rhi::PipelineBindPoint::Compute);
        const LaidOutDispatch& dispatch = laidOut.Dispatch;

        if (dispatch.Source == GroupCountSource::Indirect)
        {
            const FrozenDispatch& frozen = data.Frozen.Passes[pass_index].Dispatch;
            command_buffer.DispatchIndirect(BufferOfRow(graph, frozen.Resource.Value), static_cast<uint64_t>(frozen.ArgumentOffset));
            return true;
        }

        if (dispatch.Source == GroupCountSource::AtRealize)
        {
            const FrozenDispatch& frozen = data.Frozen.Passes[pass_index].Dispatch;
            const int32_t image = frozen.Resource.Value;
            const int32_t shift = frozen.View >= 0 ? PlaneShiftOfView(data, frozen.View) : 0;
            const UInt3 groups = GroupsOverImage(graph, image, shift, dispatch.Workgroup);
            command_buffer.Dispatch(groups.x, groups.y, groups.z);
            return true;
        }

        command_buffer.Dispatch(static_cast<uint32_t>(dispatch.Groups.X), static_cast<uint32_t>(dispatch.Groups.Y),
                                static_cast<uint32_t>(dispatch.Groups.Z));
        return true;
    }

    bool RecordFrame(GraphImpl& graph, rhi::CommandBuffer& command_buffer, int32_t frame_slot, uint64_t signal_value,
                     int32_t segment)
    {
        const CompiledData& data = graph.Compiled.Data();
        const FramePlan& plan = graph.Plan;
        const bool whole = segment < 0;
        const QueueLane lane = LaneOfSegment(graph, segment);
        std::optional<rhi::GpuTimers>& timers = lane == QueueLane::Compute ? graph.ComputeTimers : graph.Timers;
        std::optional<rhi::GpuTimerBlock> timerBlock;

        if (timers.has_value())
        {
            timerBlock.emplace(*timers, command_buffer, signal_value);
        }

        // LoomFrame and the poison fills: the graphics lane's first segment (PlanQueues counts them as its writes)
        const bool frameStart = whole || segment == plan.FirstSegments[static_cast<size_t>(QueueLane::Graphics)];

        if (frameStart && graph.HasLoomFrame)
        {
            RecordFrameConstants(graph, command_buffer);
        }

        if (frameStart && LOOM_DEBUG_MODES_ENABLED != 0 && graph.Debug.Poison)
        {
            RecordPoison(graph, command_buffer);
        }

        // LoomDebugModes::FullBarriers: every write before every later read and write
        const rhi::GlobalBarrier fullBarrier
        {
            .SrcStages = rhi::PipelineStage::AllCommands,
            .SrcAccess = rhi::Access::MemoryWrite,
            .DstStages = rhi::PipelineStage::AllCommands,
            .DstAccess = rhi::Access::MemoryRead | rhi::Access::MemoryWrite,
        };

        const bool fullBarriers = LOOM_DEBUG_MODES_ENABLED != 0 && graph.Debug.FullBarriers;

        size_t batch = 0u;
        const int32_t runCount = static_cast<int32_t>(graph.Plan.Runs.size());

        // OnNoHistory::Clear and a target's Clear fallback: the batch before the clears, then the clears, before
        // every run
        // the clears go with their batch, which PlanQueues puts in one graphics segment
        if (!plan.Batches.empty() && plan.Batches.front().BeforeRun == k_BeforeClears)
        {
            const BarrierBatch& clears = plan.Batches.front();

            if (SegmentRecords(graph, clears.FirstBarrier, segment))
            {
                RecordBatch(graph, command_buffer, clears, segment);
                RecordClears(graph, command_buffer);
            }

            ++batch;
        }

        int32_t boundPipeline = -1;

        for (int32_t runIndex = 0; runIndex < runCount; ++runIndex)
        {
            const bool batchHere = batch < plan.Batches.size() && plan.Batches[batch].BeforeRun == runIndex;

            if (batchHere)
            {
                RecordBatch(graph, command_buffer, plan.Batches[batch], segment);
                ++batch;
            }

            if (!whole && plan.RunSegments[runIndex] != segment)
            {
                continue;
            }

            const int32_t passIndex = plan.Runs[runIndex];
            std::optional<rhi::ScopedGpuTimer> scope;

            if (timerBlock.has_value())
            {
                scope.emplace(*timerBlock, graph.PassTimerHashes[passIndex], data.Frozen.Passes[passIndex].Key.Name);
            }

            bool recorded = true;

            // inside the timer scope, so the timestamps stay outside the block: a skipped pass shows about zero time
            const FrozenPass& frozenPass = data.Frozen.Passes[passIndex];
            const bool predicated = frozenPass.Predicate.Buffer.IsValid();
            const VkCommandBuffer vulkanCommandBuffer = command_buffer.Handle().As<VkCommandBuffer>();

            if (predicated)
            {
                RecordPredicateBegin(graph.Predicates, vulkanCommandBuffer, frozenPass,
                                     BufferOfStatement(graph, frozenPass.Predicate.Buffer));
            }

            switch (data.Passes[passIndex].Kind)
            {
            case PassKind::Dispatch:
                recorded = RecordDispatch(graph, command_buffer, passIndex, frame_slot, boundPipeline);
                break;
            case PassKind::Draw:
                recorded = RecordDraw(graph, command_buffer, passIndex, frame_slot, boundPipeline);
                break;
            case PassKind::Record:
                RecordCallback(graph, command_buffer, passIndex, boundPipeline);
                break;
            case PassKind::Invalid:
                break;
            }

            if (predicated)
            {
                RecordPredicateEnd(graph.Predicates, vulkanCommandBuffer);
            }

            if (!recorded)
            {
                return false;
            }

            if (fullBarriers && graph.DebugBarrierPass[passIndex] != 0u)
            {
                command_buffer.Barrier(rhi::DependencyInfo{ std::span<const rhi::GlobalBarrier>{ &fullBarrier, 1u }, {}, {} });
            }
        }

        // the frame-end batch: each acquired target goes to the layout it hands back in
        if (batch < plan.Batches.size() && plan.Batches[batch].BeforeRun == k_AfterRuns)
        {
            RecordBatch(graph, command_buffer, plan.Batches[batch], segment);
        }

        return true;
    }

    // One more semaphore wait for the submit. A second wait on the same timeline keeps the larger value: tickets only
    // grow, so the larger one covers the smaller.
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
        const bool graphics = !lane.has_value() || *lane == QueueLane::Graphics;

        // an acquired image is ready only when its acquire semaphore signals
        for (const TargetRuntime& target : graph.Targets)
        {
            if (graphics && target.Acquired.has_value() && target.Acquired->Acquired.IsValid())
            {
                waits.push_back(rhi::SemaphoreSubmitInfo{ target.Acquired->Acquired, rhi::PipelineStage::AllCommands });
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
                if (readiness == ResourceReadiness::Created || readiness == ResourceReadiness::Complete)
                {
                    AddWait(waits, graph.Rows[row].SupplierWait);
                }
            }
        }
    }

} // namespace

    RecordContext::RecordContext(GraphImpl& _graph, rhi::CommandBuffer& command_buffer, int32_t _pass,
                                 Extent2D render_extent) noexcept :
        graph{ _graph },
        commandBuffer{ command_buffer },
        pass{ _pass },
        renderExtent{ render_extent }
    {
    }

    rhi::CommandBuffer& RecordContext::CommandBuffer() noexcept
    {
        return commandBuffer;
    }

    GraphicsResource RecordContext::BufferOf(ResourceKey<Buffer> resource) const noexcept
    {
        const int32_t row = graph.Compiled.ResourceIndexOf(resource.ToRef());

        if (!declares(row) || graph.Compiled.Data().Frozen.Resources[row].Kind != ResourceKind::Buffer)
        {
            return GraphicsResource::Null();
        }

        return FutureOfCopy(graph, CopyOf(graph.Compiled.Data(), row, graph.FrameIndex, false)).Get();
    }

    GraphicsResource RecordContext::ImageOf(ResourceKey<Image> resource) const noexcept
    {
        const int32_t row = graph.Compiled.ResourceIndexOf(resource.ToRef());

        if (!declares(row) || graph.Compiled.Data().Frozen.Resources[row].Kind != ResourceKind::Image)
        {
            return GraphicsResource::Null();
        }

        return FutureOfCopy(graph, CopyOf(graph.Compiled.Data(), row, graph.FrameIndex, false)).Get();
    }

    ResourceDescription RecordContext::ImageInfoOf(ResourceKey<Image> resource) const noexcept
    {
        const int32_t row = graph.Compiled.ResourceIndexOf(resource.ToRef());

        if (!declares(row) || graph.Compiled.Data().Frozen.Resources[row].Kind != ResourceKind::Image)
        {
            return ResourceDescription{};
        }

        return FutureOfCopy(graph, CopyOf(graph.Compiled.Data(), row, graph.FrameIndex, false)).Description();
    }

    std::optional<AcquiredTarget> RecordContext::TargetOf(FrameTargetKey target) const noexcept
    {
        const CompiledData& data = graph.Compiled.Data();

        for (size_t index = 0u; index < data.Frozen.FrameTargets.size(); ++index)
        {
            if (data.Frozen.FrameTargets[index].Key.Hash == target.Hash && declares(data.FrameTargets[index].Row))
            {
                return graph.Targets[index].Acquired;
            }
        }

        return std::nullopt;
    }

    Extent2D RecordContext::RenderExtent() const noexcept
    {
        return renderExtent;
    }

    bool RecordContext::declares(int32_t row) const noexcept
    {
        if (row < 0)
        {
            return false;
        }

        const CompiledData& data = graph.Compiled.Data();
        const CompiledPass& compiled = data.Passes[pass];

        for (int32_t useIndex = compiled.FirstUse; useIndex < compiled.FirstUse + compiled.UseCount; ++useIndex)
        {
            if (data.Uses[useIndex].Resource == row)
            {
                return true;
            }
        }

        return false;
    }

} // namespace loom
