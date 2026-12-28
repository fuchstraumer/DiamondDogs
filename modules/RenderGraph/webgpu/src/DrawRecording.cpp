#include "DrawRecording.hpp"
#include "Declarations.hpp"
#include "FramePlan.hpp"
#include "FrameTarget.hpp"
#include "GraphImpl.hpp"
#include "PassStatements.hpp"
#include "PassTimers.hpp"
#include "RecordContext.hpp"
#include "Records.hpp"
#include "ResourceContextWebGpu.hpp"
#include "ResourceTypes.hpp"
#include "TargetExtents.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include "layout/LaidOutGraph.hpp"
#include "size/SizedGraph.hpp"
#include "math/MathStorage.hpp"
#include <webgpu/webgpu_cpp.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace loom
{

namespace
{

    wgpu::TextureView ViewOfAttachment(const GraphImpl& graph, int32_t row);
    lodestone::TextureFormat FormatOfAttachment(const CompiledData& data, int32_t row);
    // The part of an attachment that this frame draws into
    Extent2D RenderExtentOf(const GraphImpl& graph, int32_t row);
    Extent2D RenderAreaOf(const GraphImpl& graph, const CompiledPass& pass);
    // WebGPU has no "don't care" load: a clear is the cheapest one that it has
    wgpu::LoadOp ToWgpuLoadOp(AttachmentLoad load) noexcept;
    wgpu::StoreOp ToWgpuStoreOp(AttachmentStore store) noexcept;
    wgpu::Color ToWgpuColor(const math::Float4& color) noexcept;
    wgpu::RenderPassDepthStencilAttachment DepthAttachmentOf(const GraphImpl& graph, const CompiledAttachment& attachment,
                                                             int32_t pass_index);
    // Begins a render pass on the pass's attachments, and sets the viewport and the scissor to `area`
    wgpu::RenderPassEncoder BeginRenderPass(const GraphImpl& graph, const wgpu::CommandEncoder& encoder, int32_t pass_index,
                                            Extent2D area);
    void RecordDrawCommand(const GraphImpl& graph, const wgpu::RenderPassEncoder& render_pass, const FrozenPass& pass);
    void RecordIndirectDraw(const GraphImpl& graph, const wgpu::RenderPassEncoder& render_pass, const FrozenDraw& draw,
                            bool indexed);
    void RecordIndirectCountDraw(const GraphImpl& graph, const wgpu::RenderPassEncoder& render_pass, const FrozenDraw& draw,
                                 bool indexed);

}

    void RecordTargetClears(const GraphImpl& graph, const wgpu::CommandEncoder& encoder)
    {
        const CompiledData& data = graph.Compiled.Data();

        for (const int32_t copy : graph.Plan.Clears)
        {
            if (!IsFrameTargetRow(data, copy))
            {
                continue;
            }

            wgpu::RenderPassColorAttachment color{};
            color.view = ViewOfAttachment(graph, copy);
            color.loadOp = wgpu::LoadOp::Clear;
            color.storeOp = wgpu::StoreOp::Store;
            color.clearValue = ToWgpuColor(data.FrameTargets[FrameTargetOfRow(data, copy)].Fallback.ClearColor);

            wgpu::RenderPassDescriptor info{};
            info.colorAttachmentCount = 1u;
            info.colorAttachments = &color;
            encoder.BeginRenderPass(&info).End();
        }
    }

    void RecordDraw(const GraphImpl& graph, const wgpu::CommandEncoder& encoder, int32_t pass_index)
    {
        const CompiledData& data = graph.Compiled.Data();
        const PassRuntime& pass = graph.Passes[pass_index];
        const Extent2D area = RenderAreaOf(graph, data.Passes[pass_index]);
        const wgpu::RenderPassEncoder renderPass = BeginRenderPass(graph, encoder, pass_index, area);
        renderPass.SetPipeline(graph.Pipelines[data.LaidOut.Passes[pass_index].Pipeline].Render);

        for (int32_t group = 0; group < pass.GroupCount; ++group)
        {
            renderPass.SetBindGroup(static_cast<uint32_t>(group), BindGroupOf(pass, group, graph.FrameIndex));
        }

        RecordDrawCommand(graph, renderPass, data.Frozen.Passes[pass_index]);
        renderPass.End();
    }

    void RecordCallback(const GraphImpl& graph, const wgpu::CommandEncoder& encoder, int32_t pass_index)
    {
        const CompiledData& data = graph.Compiled.Data();
        const CompiledPass& pass = data.Passes[pass_index];
        const FrozenPass& frozen = data.Frozen.Passes[pass_index];

        if (pass.AttachmentCount == 0)
        {
            const wgpu::RenderPassEncoder noRenderPass;
            RecordContext context{ graph, encoder, noRenderPass, pass_index, Extent2D{} };

            if (graph.Timers)
            {
                graph.Timers->MarkBegin(encoder, pass_index);
            }

            frozen.Recorder(context);

            if (graph.Timers)
            {
                graph.Timers->MarkEnd(encoder, pass_index);
            }

            return;
        }

        const Extent2D area = RenderAreaOf(graph, pass);
        const wgpu::CommandEncoder noEncoder;
        const wgpu::RenderPassEncoder renderPass = BeginRenderPass(graph, encoder, pass_index, area);
        RecordContext context{ graph, noEncoder, renderPass, pass_index, area };
        frozen.Recorder(context);
        renderPass.End();
    }

namespace
{

    wgpu::TextureView ViewOfAttachment(const GraphImpl& graph, int32_t row)
    {
        const CompiledData& data = graph.Compiled.Data();

        if (IsFrameTargetRow(data, row))
        {
            return graph.Targets[FrameTargetOfRow(data, row)].Acquired->View;
        }

        return rhi::UnwrapWebGpuTextureView(FutureOfCopy(graph, CopyOf(data, row, graph.FrameIndex, false)).Get());
    }

    lodestone::TextureFormat FormatOfAttachment(const CompiledData& data, int32_t row)
    {
        const FrozenResource& frozen = data.Frozen.Resources[row];

        if (frozen.Origin == ResourceOrigin::Declared)
        {
            return data.Frozen.Images[frozen.DeclarationIndex].Declaration.Format;
        }

        return data.Frozen.Imports[frozen.DeclarationIndex].Expectation.Format;
    }

    Extent2D RenderExtentOf(const GraphImpl& graph, int32_t row)
    {
        const CompiledData& data = graph.Compiled.Data();

        if (IsFrameTargetRow(data, row))
        {
            return graph.Targets[FrameTargetOfRow(data, row)].Acquired->Extent;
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
            const Extent2D extent = RenderExtentOf(graph, data.Attachments[index].Row);
            area.Width = std::min(area.Width, extent.Width);
            area.Height = std::min(area.Height, extent.Height);
        }

        return area;
    }

    wgpu::LoadOp ToWgpuLoadOp(AttachmentLoad load) noexcept
    {
        return load == AttachmentLoad::Keep ? wgpu::LoadOp::Load : wgpu::LoadOp::Clear;
    }

    wgpu::StoreOp ToWgpuStoreOp(AttachmentStore store) noexcept
    {
        return store == AttachmentStore::DontCare ? wgpu::StoreOp::Discard : wgpu::StoreOp::Store;
    }

    wgpu::Color ToWgpuColor(const math::Float4& color) noexcept
    {
        return wgpu::Color{ .r = color.x, .g = color.y, .b = color.z, .a = color.w };
    }

    wgpu::RenderPassDepthStencilAttachment DepthAttachmentOf(const GraphImpl& graph, const CompiledAttachment& attachment,
                                                             int32_t pass_index)
    {
        const CompiledData& data = graph.Compiled.Data();
        wgpu::RenderPassDepthStencilAttachment depth{};
        depth.view = ViewOfAttachment(graph, attachment.Row);
        // the default is NaN, which the browser refuses even for a read-only depth
        depth.depthClearValue = attachment.ClearValue.x;

        // a depth that the pass only tests is read-only, so the pass can also sample it
        const bool readOnly = FindUse(data, pass_index, attachment.Row)->Access == ResourceAccess::Read;
        const bool stencil = FormatOfAttachment(data, attachment.Row) == lodestone::TextureFormat::Depth24PlusStencil8;
        depth.depthReadOnly = readOnly;
        depth.stencilReadOnly = readOnly && stencil;

        if (readOnly)
        {
            return depth;
        }

        depth.depthLoadOp = ToWgpuLoadOp(attachment.Load);
        depth.depthStoreOp = ToWgpuStoreOp(attachment.Store);

        // Loom has no stencil statement yet, but WebGPU wants the operations of a format that has stencil
        if (stencil)
        {
            depth.stencilLoadOp = wgpu::LoadOp::Clear;
            depth.stencilStoreOp = wgpu::StoreOp::Discard;
        }

        return depth;
    }

    wgpu::RenderPassEncoder BeginRenderPass(const GraphImpl& graph, const wgpu::CommandEncoder& encoder, int32_t pass_index,
                                            Extent2D area)
    {
        const CompiledData& data = graph.Compiled.Data();
        const CompiledPass& pass = data.Passes[pass_index];
        std::array<wgpu::RenderPassColorAttachment, k_MaxColorSlots> colors{};
        wgpu::RenderPassDepthStencilAttachment depth{};
        wgpu::RenderPassDescriptor info{};

        for (int32_t index = pass.FirstAttachment; index < pass.FirstAttachment + pass.AttachmentCount; ++index)
        {
            const CompiledAttachment& attachment = data.Attachments[index];

            if (attachment.Role == AttachmentRole::Depth)
            {
                depth = DepthAttachmentOf(graph, attachment, pass_index);
                info.depthStencilAttachment = &depth;
                continue;
            }

            const size_t slot = static_cast<size_t>(attachment.Slot);
            colors[slot].view = ViewOfAttachment(graph, attachment.Row);
            colors[slot].loadOp = ToWgpuLoadOp(attachment.Load);
            colors[slot].storeOp = ToWgpuStoreOp(attachment.Store);
            colors[slot].clearValue = ToWgpuColor(attachment.ClearValue);
            info.colorAttachmentCount = std::max(info.colorAttachmentCount, slot + 1u);
        }

        const std::optional<wgpu::PassTimestampWrites> timestamps = graph.Timers ? graph.Timers->WritesOf(pass_index) : std::nullopt;
        info.timestampWrites = timestamps.has_value() ? &*timestamps : nullptr;
        info.colorAttachments = colors.data();
        const wgpu::RenderPassEncoder renderPass = encoder.BeginRenderPass(&info);

        const uint32_t width = static_cast<uint32_t>(std::max(area.Width, 1));
        const uint32_t height = static_cast<uint32_t>(std::max(area.Height, 1));
        // WebGPU's clip space is Y-up, as Loom's is
        renderPass.SetViewport(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f);
        renderPass.SetScissorRect(0u, 0u, width, height);
        return renderPass;
    }

    void RecordDrawCommand(const GraphImpl& graph, const wgpu::RenderPassEncoder& render_pass, const FrozenPass& pass)
    {
        const FrozenDraw& draw = pass.Draw;
        const bool indexed = pass.Index.Buffer.IsValid();

        if (indexed)
        {
            const wgpu::IndexFormat format = pass.Index.Type == IndexType::UInt16 ? wgpu::IndexFormat::Uint16 :
                                                                                    wgpu::IndexFormat::Uint32;
            render_pass.SetIndexBuffer(BufferOfRow(graph, pass.Index.Buffer.Value), format, 0u, wgpu::kWholeSize);
        }

        switch (draw.Form)
        {
        case DrawForm::Draw:
            render_pass.Draw(static_cast<uint32_t>(draw.VertexOrIndexCount), static_cast<uint32_t>(draw.InstanceCount),
                             static_cast<uint32_t>(draw.FirstVertexOrIndex), static_cast<uint32_t>(draw.FirstInstance));
            break;
        case DrawForm::DrawIndexed:
            render_pass.DrawIndexed(static_cast<uint32_t>(draw.VertexOrIndexCount), static_cast<uint32_t>(draw.InstanceCount),
                                    static_cast<uint32_t>(draw.FirstVertexOrIndex), draw.VertexOffset,
                                    static_cast<uint32_t>(draw.FirstInstance));
            break;
        case DrawForm::DrawIndirect:
            RecordIndirectDraw(graph, render_pass, draw, indexed);
            break;
        case DrawForm::DrawIndirectCount:
            RecordIndirectCountDraw(graph, render_pass, draw, indexed);
            break;
        // CheckSupported refused the mesh forms
        default:
            break;
        }
    }

    void RecordIndirectDraw(const GraphImpl& graph, const wgpu::RenderPassEncoder& render_pass, const FrozenDraw& draw,
                            bool indexed)
    {
        const wgpu::Buffer arguments = BufferOfRow(graph, draw.Arguments.Value);
        const uint64_t offset = static_cast<uint64_t>(draw.ArgumentOffset);

        if (indexed)
        {
            render_pass.DrawIndexedIndirect(arguments, offset);
            return;
        }

        render_pass.DrawIndirect(arguments, offset);
    }

    void RecordIndirectCountDraw(const GraphImpl& graph, const wgpu::RenderPassEncoder& render_pass, const FrozenDraw& draw,
                                 bool indexed)
    {
        const wgpu::Buffer arguments = BufferOfRow(graph, draw.Arguments.Value);
        const wgpu::Buffer count = BufferOfRow(graph, draw.Count.Value);
        const uint64_t offset = static_cast<uint64_t>(draw.ArgumentOffset);
        const uint64_t countOffset = static_cast<uint64_t>(draw.CountOffset);
        const uint32_t maxDraws = static_cast<uint32_t>(draw.MaxDraws);

        if (indexed)
        {
            render_pass.MultiDrawIndexedIndirect(arguments, offset, maxDraws, count, countOffset);
            return;
        }

        render_pass.MultiDrawIndirect(arguments, offset, maxDraws, count, countOffset);
    }

}

}
