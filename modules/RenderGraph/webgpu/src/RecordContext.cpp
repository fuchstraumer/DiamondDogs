#include "RecordContext.hpp"
#include "CompiledGraph.hpp"
#include "FrameTarget.hpp"
#include "GraphImpl.hpp"
#include "LoomKeys.hpp"
#include "Records.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "TargetExtents.hpp"
#include "compile/CompiledData.hpp"
#include <webgpu/webgpu_cpp.h>
#include <cstdint>
#include <optional>

namespace loom
{

namespace
{

    // The future of this frame's copy, or nullptr when the pass did not declare the key or it is of another kind
    const rhi::ResourceFuture<GraphicsResource>* FindDeclared(const GraphImpl& graph, int32_t pass, KeyRef resource,
                                                              ResourceKind kind) noexcept;

}

    RecordContext::RecordContext(const GraphImpl& graph, const wgpu::CommandEncoder& command_encoder,
                                 const wgpu::RenderPassEncoder& render_pass, int32_t pass, Extent2D render_extent) noexcept :
        graph{ graph },
        commandEncoder{ command_encoder },
        renderPass{ render_pass },
        pass{ pass },
        renderExtent{ render_extent }
    {
    }

    const wgpu::CommandEncoder& RecordContext::CommandEncoder() const noexcept
    {
        return commandEncoder;
    }

    const wgpu::RenderPassEncoder& RecordContext::RenderPass() const noexcept
    {
        return renderPass;
    }

    GraphicsResource RecordContext::BufferOf(ResourceKey<Buffer> resource) const noexcept
    {
        const rhi::ResourceFuture<GraphicsResource>* const future =
            FindDeclared(graph, pass, resource.ToRef(), ResourceKind::Buffer);
        return future == nullptr ? GraphicsResource::Null() : future->Get();
    }

    GraphicsResource RecordContext::ImageOf(ResourceKey<Image> resource) const noexcept
    {
        const rhi::ResourceFuture<GraphicsResource>* const future =
            FindDeclared(graph, pass, resource.ToRef(), ResourceKind::Image);
        return future == nullptr ? GraphicsResource::Null() : future->Get();
    }

    ResourceDescription RecordContext::ImageInfoOf(ResourceKey<Image> resource) const noexcept
    {
        const rhi::ResourceFuture<GraphicsResource>* const future =
            FindDeclared(graph, pass, resource.ToRef(), ResourceKind::Image);
        return future == nullptr ? ResourceDescription{} : future->Description();
    }

    std::optional<AcquiredTarget> RecordContext::TargetOf(FrameTargetKey target) const noexcept
    {
        const CompiledData& data = graph.Compiled.Data();
        const int32_t index = FrameTargetIndexOf(data, target.ToRef());

        if (index < 0 || FindUse(data, pass, data.FrameTargets[index].Row) == nullptr)
        {
            return std::nullopt;
        }

        return graph.Targets[index].Acquired;
    }

    Extent2D RecordContext::RenderExtent() const noexcept
    {
        return renderExtent;
    }

namespace
{

    const rhi::ResourceFuture<GraphicsResource>* FindDeclared(const GraphImpl& graph, int32_t pass, KeyRef resource,
                                                              ResourceKind kind) noexcept
    {
        const CompiledData& data = graph.Compiled.Data();
        const int32_t row = graph.Compiled.ResourceIndexOf(resource);

        if (row < 0 || data.Frozen.Resources[row].Kind != kind || FindUse(data, pass, row) == nullptr)
        {
            return nullptr;
        }

        return &FutureOfCopy(graph, CopyOf(data, row, graph.FrameIndex, false));
    }

}

}
