#include "RecordContext.hpp"
#include "CommandBuffer.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "FrameTarget.hpp"
#include "GraphImpl.hpp"
#include "Records.hpp"
#include "ResourceTypes.hpp"
#include "TargetExtents.hpp"
#include "compile/CompiledData.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>

namespace loom
{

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

}
