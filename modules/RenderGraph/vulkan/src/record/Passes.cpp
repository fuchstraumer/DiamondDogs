#include "record/Passes.hpp"
#include "CommandBuffer.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "FramePlan.hpp"
#include "GpuTimers.hpp"
#include "GraphImpl.hpp"
#include "LoomFormats.hpp"
#include "LoomFrame.hpp"
#include "Realize.hpp"
#include "RecordContext.hpp"
#include "Records.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiHandle.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiTypes.hpp"
#include "ShaderLibraryTypes.hpp"
#include "TargetExtents.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include "layout/LaidOutGraph.hpp"
#include "math/MathStorage.hpp"
#include "record/Barriers.hpp"
#include "record/RasterRecording.hpp"
#include "size/SizedGraph.hpp"
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

using namespace math;

namespace loom
{

namespace
{

    // The plane shift (PlaneExtentShiftOf) of a view
    int32_t PlaneShiftOfView(const CompiledData& data, int32_t view);

    // This frame's copy of the row, when it is a history ring
    rhi::BufferHandle BufferOfRow(const GraphImpl& graph, int32_t row);

    // DispatchThreadsOver an image whose extent was unknown at Compile (an AnyExtent import): the threads cover its
    // width, height, and depth or layers, as Layout counts a known extent.
    // `shift` is a plane's (PlaneExtentShiftOf) for DispatchThreadsOver a view, and 0 otherwise
    UInt3 GroupsOverImage(const GraphImpl& graph, int32_t row, int32_t shift, const lodestone::WorkgroupSize& workgroup);

    // The layout this pass's use of `row` needs (Compile may have made it General for its level)
    rhi::ImageLayout LayoutOfUse(const CompiledData& data, int32_t pass_index, int32_t row);

    // The extent one attachment can draw into: a frame target's acquired image; an OfTarget image's part that the
    // render extent covers (step 7 Q4); any other image's own extent
    Extent2D ExtentOfAttachment(const GraphImpl& graph, int32_t row);

    // The render area of a pass: what every attachment covers
    Extent2D RenderAreaOf(const GraphImpl& graph, const CompiledPass& pass);

    rhi::LoadOp ToLoadOp(AttachmentLoad load);

    // Begins rendering into the pass's attachments (the role switch of step 7 Q3), and sets the viewport (negative
    // height: Y-up NDC on Vulkan as on WebGPU, step 7 round 2 Q4) and the scissor
    void BeginPassRendering(const GraphImpl& graph, rhi::CommandBuffer& command_buffer, int32_t pass_index, Extent2D area);

    // The descriptor sets and the params of a pass that has a pipeline
    void BindPassResources(GraphImpl& graph, rhi::CommandBuffer& command_buffer, int32_t pass_index, int32_t frame_slot,
                           rhi::PipelineBindPoint bind_point, bool pipeline_changed);

    VkBuffer BufferOfStatement(const GraphImpl& graph, ResourceIndex resource);

    bool RecordDraw(GraphImpl& graph, rhi::CommandBuffer& command_buffer, int32_t pass_index, int32_t frame_slot,
                    int32_t& bound_pipeline);

    // A Record pass: a rendering scope around the callback when it declared targets (step 7 Q7), then every piece of
    // command buffer state counts as unknown (round 2 Q5)
    void RecordCallback(GraphImpl& graph, rhi::CommandBuffer& command_buffer, int32_t pass_index, int32_t& bound_pipeline);

    // LoomFrame: this Tick's values, written by the GPU in order with the frames around it
    void RecordFrameConstants(const GraphImpl& graph, rhi::CommandBuffer& command_buffer);

    bool RecordDispatch(GraphImpl& graph,
                        rhi::CommandBuffer& command_buffer,
                        int32_t pass_index,
                        int32_t frame_slot,
                        int32_t& bound_pipeline);

}

bool RecordFrame(GraphImpl& graph, rhi::CommandBuffer& command_buffer, int32_t frame_slot, uint64_t signal_value,
                 int32_t segment)
{
    const CompiledData& data = graph.Compiled.Data();
    const FramePlan& plan = graph.Plan;
    const bool whole = segment < 0;
    const QueueLane lane = LaneOfSegment(graph, segment);
    std::optional<rhi::GpuTimers>& timers = !whole && lane == QueueLane::Compute ? graph.ComputeTimers : graph.Timers;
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

namespace
{

    int32_t PlaneShiftOfView(const CompiledData& data, int32_t view)
    {
        const FrozenView& frozen = data.Frozen.Views[view];
        const FrozenResource& parent = data.Frozen.Resources[frozen.Parent.Value];
        return PlaneExtentShiftOf(ImageFormatOf(data.Frozen, parent), frozen.Plane);
    }

    rhi::BufferHandle BufferOfRow(const GraphImpl& graph, int32_t row)
    {
        const int32_t copy = CopyOf(graph.Compiled.Data(), row, graph.FrameIndex, false);
        return rhi::BufferHandle{ FutureOfCopy(graph, copy).Get().VkHandle };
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

    rhi::ImageLayout LayoutOfUse(const CompiledData& data, int32_t pass_index, int32_t row)
    {
        const PassUse* const use = FindUse(data, pass_index, row);
        return use == nullptr ? rhi::ImageLayout::Undefined : use->Layout;
    }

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

        // an AnyExtent import: only the supplied object has the extent
        if (extent.Width == k_UnknownExtent)
        {
            const ResourceDescription& description = graph.Rows[row].Future.Description();
            return Extent2D{ .Width = description.Width, .Height = description.Height };
        }

        return Extent2D{ .Width = extent.Width, .Height = extent.Height };
    }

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
                const bool readOnly = layout == rhi::ImageLayout::ReadOnly;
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

    void BindPassResources(GraphImpl& graph, rhi::CommandBuffer& command_buffer, int32_t pass_index, int32_t frame_slot,
                           rhi::PipelineBindPoint bind_point, bool pipeline_changed)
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

        // after the other sets: a set bound with the layout of another pipeline disturbs every set above it
        if (pipeline.TableSet >= 0 && pipeline_changed)
        {
            command_buffer.BindDescriptorSets(bind_point, pipeline.LayoutHandle, static_cast<uint32_t>(pipeline.TableSet),
                                              std::span<const rhi::DescriptorSetHandle>{ &graph.DescriptorTable, 1u });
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

        return BufferOfRow(graph, resource.Value).As<VkBuffer>();
    }

    bool RecordDraw(GraphImpl& graph, rhi::CommandBuffer& command_buffer, int32_t pass_index, int32_t frame_slot,
                    int32_t& bound_pipeline)
    {
        const CompiledData& data = graph.Compiled.Data();
        const int32_t pipelineIndex = data.LaidOut.Passes[pass_index].Pipeline;
        const PipelineRuntime& pipeline = graph.Pipelines[pipelineIndex];
        const PipelineDescription& description = data.LaidOut.Pipelines[pipelineIndex];
        const VkCommandBuffer vulkanCommandBuffer = command_buffer.Handle().As<VkCommandBuffer>();

        const bool pipelineChanged = pipelineIndex != bound_pipeline;

        // the draw state belongs to the pipeline, so it is set again only when the pipeline changes
        if (pipelineChanged)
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

        BindPassResources(graph, command_buffer, pass_index, frame_slot, rhi::PipelineBindPoint::Graphics, pipelineChanged);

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
        const bool pipelineChanged = laidOut.Pipeline != bound_pipeline;

        // Because our pipelines are flattened and deduplicated tables, if the indices
        // are the same we can skip binding the pipeline again!
        if (pipelineChanged)
        {
            if (command_buffer.BindShaders(*pipeline.Program).IsFailure())
            {
                return false;
            }

            bound_pipeline = laidOut.Pipeline;
        }

        BindPassResources(graph, command_buffer, pass_index, frame_slot, rhi::PipelineBindPoint::Compute, pipelineChanged);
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

}

}
