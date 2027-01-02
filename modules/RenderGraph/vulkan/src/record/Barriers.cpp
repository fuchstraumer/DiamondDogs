#include "record/Barriers.hpp"
#include "CommandBuffer.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "FramePlan.hpp"
#include "GpuTimers.hpp"
#include "GraphImpl.hpp"
#include "Records.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiHandle.hpp"
#include "RhiTypes.hpp"
#include "TargetExtents.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

namespace loom
{

namespace
{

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
    SyncScope ScopeOnLane(const SyncScope& scope, QueueLane lane);

    // True when the passes of this graph have timestamps around them
    bool TimesPasses(const GraphImpl& graph);

}

void PrepareBarrierAspects(GraphImpl& graph)
{
    const CompiledData& data = graph.Compiled.Data();
    graph.CopyAspects.resize(data.CopyRows.size());

    for (size_t copy = 0u; copy < data.CopyRows.size(); ++copy)
    {
        graph.CopyAspects[copy] = static_cast<VkImageAspectFlags>(AspectOfRow(data, data.CopyRows[copy]));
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

QueueLane LaneOfSegment(const GraphImpl& graph, int32_t segment)
{
    if (segment < 0)
    {
        return graph.ComputeOnly ? QueueLane::Compute : QueueLane::Graphics;
    }

    return graph.Plan.Segments[segment].Lane;
}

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

    // On NVIDIA (RTX 5080, driver 621.47), the end timestamp of a pass can stop a narrow barrier right after it from
    // holding back the next dispatch. Only all stages with full memory access held in our tests: all stages alone did not.
    if (TimesPasses(graph))
    {
        merged.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        merged.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        merged.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        merged.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        anyGlobal = true;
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

namespace
{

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

    bool TimesPasses(const GraphImpl& graph)
    {
        return (graph.Timers.has_value() && graph.Timers->Active()) ||
               (graph.ComputeTimers.has_value() && graph.ComputeTimers->Active());
    }

}

}
