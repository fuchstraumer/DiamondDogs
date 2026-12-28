#include "RenderPipelines.hpp"
#include "Declarations.hpp"
#include "FrameTarget.hpp"
#include "GraphImpl.hpp"
#include "ImageDataFormats.hpp"
#include "LoomFormats.hpp"
#include "LoomGraph.hpp"
#include "PassStatements.hpp"
#include "Records.hpp"
#include "ShaderLibraryTypes.hpp"
#include "WebGpuMapping.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include "layout/LaidOutGraph.hpp"
#include "size/SizedGraph.hpp"
#include <webgpu/webgpu_cpp.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace loom
{

namespace
{

    // What decides the size of an attachment: a frame target and a scale of it, or a fixed extent (Target is -1)
    struct AttachmentSize
    {
        int32_t Target{ -1 };
        float Scale{ 1.0f };
        int32_t Width{ 0 };
        int32_t Height{ 0 };

        bool operator==(const AttachmentSize&) const noexcept = default;
    };

    AttachmentSize SizeOfAttachment(const CompiledData& data, int32_t row);
    bool RasterStateExists(const RasterState& raster, bool indexed) noexcept;
    bool DrawStateExists(const CompiledData& data, int32_t pass_index) noexcept;
    // False when the pass's attachments can have different sizes in some frame
    bool AttachmentSizesMatch(const CompiledData& data, const CompiledPass& pass, double settle_seconds);
    wgpu::PrimitiveTopology ToWgpuTopology(PrimitiveTopology topology) noexcept;
    wgpu::CullMode ToWgpuCullMode(CullMode cull) noexcept;
    wgpu::CompareFunction ToWgpuCompareFunction(CompareOp compare) noexcept;
    // The four blend presets (PassStatements.hpp). Opaque has no blend state.
    std::optional<wgpu::BlendState> ToWgpuBlendState(BlendMode blend) noexcept;
    wgpu::TextureFormat FormatOfColor(const GraphImpl& graph, const LaidOutColor& color);
    wgpu::ShaderModule MakeModule(const GraphImpl& graph, const CompiledStage& stage);
    const CompiledStage* FindStage(const CompiledPipeline& compiled, lodestone::ShaderStageKind kind) noexcept;

}

    RealizeError CheckRenderPasses(const CompiledData& data, double settle_seconds)
    {
        for (int32_t passIndex = 0; passIndex < static_cast<int32_t>(data.Passes.size()); ++passIndex)
        {
            // a Record pass brings its own pipelines
            if (data.Passes[passIndex].Kind == PassKind::Draw && !DrawStateExists(data, passIndex))
            {
                return RealizeError::RasterStateUnavailable;
            }

            if (!AttachmentSizesMatch(data, data.Passes[passIndex], settle_seconds))
            {
                return RealizeError::AttachmentSizesDiffer;
            }
        }

        return RealizeError::Invalid;
    }

    RealizeError CreateRenderPipeline(GraphImpl& graph, int32_t pipeline_index, const CompiledPipeline& compiled,
                                      const PipelineRuntime& pipeline)
    {
        const PipelineDescription& description = graph.Compiled.Data().LaidOut.Pipelines[pipeline_index];
        const CompiledStage* const vertex = FindStage(compiled, lodestone::ShaderStageKind::Vertex);
        const CompiledStage* const fragment = FindStage(compiled, lodestone::ShaderStageKind::Fragment);

        if (vertex == nullptr || vertex->ShaderCode.empty())
        {
            return RealizeError::ShaderCreateFailed;
        }

        wgpu::RenderPipelineDescriptor info{};
        info.layout = pipeline.Layout;
        info.vertex.module = MakeModule(graph, *vertex);
        info.vertex.entryPoint = std::string_view{ vertex->EntryPoint };
        info.primitive.topology = ToWgpuTopology(description.Raster.Topology);
        info.primitive.cullMode = ToWgpuCullMode(description.Raster.Cull);
        info.primitive.frontFace = description.Raster.Front == FrontFace::Clockwise ? wgpu::FrontFace::CW : wgpu::FrontFace::CCW;

        // a slot that no color fills keeps the Undefined format, which WebGPU takes as a hole
        std::array<wgpu::ColorTargetState, k_MaxColorSlots> colors{};
        std::array<std::optional<wgpu::BlendState>, k_MaxColorSlots> blends{};
        size_t colorCount = 0u;

        for (const LaidOutColor& color : description.Colors)
        {
            const size_t slot = static_cast<size_t>(color.Slot);
            blends[slot] = ToWgpuBlendState(color.Blend);
            colors[slot].format = FormatOfColor(graph, color);
            colors[slot].blend = blends[slot].has_value() ? &*blends[slot] : nullptr;
            colors[slot].writeMask = wgpu::ColorWriteMask::All;
            colorCount = std::max(colorCount, slot + 1u);
        }

        wgpu::FragmentState fragmentState{};

        if (fragment != nullptr && !fragment->ShaderCode.empty())
        {
            fragmentState.module = MakeModule(graph, *fragment);
            fragmentState.entryPoint = std::string_view{ fragment->EntryPoint };
            fragmentState.targetCount = colorCount;
            fragmentState.targets = colors.data();
            info.fragment = &fragmentState;
        }

        wgpu::DepthStencilState depth{};

        if (description.DepthFormat != k_NoTextureFormat)
        {
            // CheckSupported refused a depth image whose format WebGPU does not have
            depth.format = *ToWgpuTextureFormat(*ToImageFormat(description.DepthFormat));
            depth.depthWriteEnabled = description.DepthWrites == DepthWrite::Enabled;
            depth.depthCompare = ToWgpuCompareFunction(description.DepthCompare);
            info.depthStencil = &depth;
        }

        const std::shared_ptr<PipelineResults> results = graph.Results;

        const auto onCreated = [results, pipeline_index](wgpu::CreatePipelineAsyncStatus status,
                                                         wgpu::RenderPipeline created, wgpu::StringView message)
        {
            const size_t index = static_cast<size_t>(pipeline_index);

            if (status == wgpu::CreatePipelineAsyncStatus::Success)
            {
                results->MadeRender[index] = std::move(created);
                results->States[index] = PipelineReadiness::Ready;
                return;
            }

            results->Messages[index] = std::string{ std::string_view{ message } };
            results->States[index] = PipelineReadiness::Failed;
        };

        [[maybe_unused]] const wgpu::Future future =
            graph.Device.CreateRenderPipelineAsync(&info, wgpu::CallbackMode::AllowSpontaneous, onCreated);
        return RealizeError::Invalid;
    }

namespace
{

    AttachmentSize SizeOfAttachment(const CompiledData& data, int32_t row)
    {
        if (IsFrameTargetRow(data, row))
        {
            return AttachmentSize{ .Target = FrameTargetOfRow(data, row) };
        }

        const int32_t target = TargetOfImage(data, row);

        if (target >= 0)
        {
            const ImageDeclaration& image = data.Frozen.Images[data.Frozen.Resources[row].DeclarationIndex].Declaration;
            return AttachmentSize{ .Target = target, .Scale = image.Extent.Scale };
        }

        const ImageExtent& extent = data.Sized.Resources[row].Extent;
        return AttachmentSize{ .Width = extent.Width, .Height = extent.Height };
    }

    bool RasterStateExists(const RasterState& raster, bool indexed) noexcept
    {
        // an indexed strip needs its index type in the pipeline, and WebGPU always restarts it at the highest index
        const bool indexedStrip = indexed && raster.Topology == PrimitiveTopology::TriangleStrip;
        return raster.Polygon != PolygonMode::Line && raster.Cull != CullMode::FrontAndBack && !indexedStrip;
    }

    bool DrawStateExists(const CompiledData& data, int32_t pass_index) noexcept
    {
        const PipelineDescription& description = data.LaidOut.Pipelines[data.LaidOut.Passes[pass_index].Pipeline];
        return RasterStateExists(description.Raster, data.Frozen.Passes[pass_index].Index.Buffer.IsValid());
    }

    bool AttachmentSizesMatch(const CompiledData& data, const CompiledPass& pass, double settle_seconds)
    {
        bool hasFrameTarget = false;
        bool hasTargetImage = false;
        std::optional<AttachmentSize> first;

        for (int32_t index = pass.FirstAttachment; index < pass.FirstAttachment + pass.AttachmentCount; ++index)
        {
            const int32_t row = data.Attachments[index].Row;
            const AttachmentSize size = SizeOfAttachment(data, row);
            const bool unknown = size.Target < 0 && size.Width == k_UnknownExtent;

            // an AnyExtent import can have any size, so it can only be alone
            if (unknown && pass.AttachmentCount > 1)
            {
                return false;
            }

            hasFrameTarget = hasFrameTarget || IsFrameTargetRow(data, row);
            hasTargetImage = hasTargetImage || (!IsFrameTargetRow(data, row) && size.Target >= 0);

            if (first.has_value() && *first != size)
            {
                return false;
            }

            first = size;
        }

        // an OfTarget image keeps its old size until a resize settles, and the frame target does not
        return !(hasFrameTarget && hasTargetImage && settle_seconds > 0.0);
    }

    wgpu::PrimitiveTopology ToWgpuTopology(PrimitiveTopology topology) noexcept
    {
        switch (topology)
        {
        case PrimitiveTopology::TriangleStrip:
            return wgpu::PrimitiveTopology::TriangleStrip;
        case PrimitiveTopology::LineList:
            return wgpu::PrimitiveTopology::LineList;
        case PrimitiveTopology::PointList:
            return wgpu::PrimitiveTopology::PointList;
        case PrimitiveTopology::TriangleList:
            [[fallthrough]];
        case PrimitiveTopology::Invalid:
            break;
        }

        return wgpu::PrimitiveTopology::TriangleList;
    }

    wgpu::CullMode ToWgpuCullMode(CullMode cull) noexcept
    {
        switch (cull)
        {
        case CullMode::Front:
            return wgpu::CullMode::Front;
        case CullMode::Back:
            return wgpu::CullMode::Back;
        // RasterStateExists refused FrontAndBack
        case CullMode::FrontAndBack:
            [[fallthrough]];
        case CullMode::None:
            [[fallthrough]];
        case CullMode::Invalid:
            break;
        }

        return wgpu::CullMode::None;
    }

    wgpu::CompareFunction ToWgpuCompareFunction(CompareOp compare) noexcept
    {
        switch (compare)
        {
        case CompareOp::Never:
            return wgpu::CompareFunction::Never;
        case CompareOp::Less:
            return wgpu::CompareFunction::Less;
        case CompareOp::Equal:
            return wgpu::CompareFunction::Equal;
        case CompareOp::LessOrEqual:
            return wgpu::CompareFunction::LessEqual;
        case CompareOp::Greater:
            return wgpu::CompareFunction::Greater;
        case CompareOp::NotEqual:
            return wgpu::CompareFunction::NotEqual;
        case CompareOp::GreaterOrEqual:
            return wgpu::CompareFunction::GreaterEqual;
        case CompareOp::Always:
            [[fallthrough]];
        case CompareOp::Invalid:
            break;
        }

        return wgpu::CompareFunction::Always;
    }

    std::optional<wgpu::BlendState> ToWgpuBlendState(BlendMode blend) noexcept
    {
        constexpr wgpu::BlendOperation k_Add = wgpu::BlendOperation::Add;
        const wgpu::BlendComponent over{ k_Add, wgpu::BlendFactor::One, wgpu::BlendFactor::OneMinusSrcAlpha };
        const wgpu::BlendComponent sum{ k_Add, wgpu::BlendFactor::One, wgpu::BlendFactor::One };
        const wgpu::BlendComponent alphaOver{ k_Add, wgpu::BlendFactor::SrcAlpha, wgpu::BlendFactor::OneMinusSrcAlpha };

        switch (blend)
        {
        case BlendMode::AlphaBlend:
            return wgpu::BlendState{ .color = alphaOver, .alpha = over };
        case BlendMode::Additive:
            return wgpu::BlendState{ .color = sum, .alpha = sum };
        case BlendMode::Premultiplied:
            return wgpu::BlendState{ .color = over, .alpha = over };
        case BlendMode::Opaque:
            [[fallthrough]];
        case BlendMode::Invalid:
            break;
        }

        return std::nullopt;
    }

    wgpu::TextureFormat FormatOfColor(const GraphImpl& graph, const LaidOutColor& color)
    {
        const lodestone::TextureFormat format = color.FrameTarget.IsValid() ?
                                                graph.Targets[color.FrameTarget.Value].Target->Format() :
                                                color.Format;
        // CheckSupported refused a format that WebGPU does not have
        return *ToWgpuTextureFormat(*ToImageFormat(format));
    }

    wgpu::ShaderModule MakeModule(const GraphImpl& graph, const CompiledStage& stage)
    {
        wgpu::ShaderSourceWGSL source{};
        source.code = WgslSource(stage);
        wgpu::ShaderModuleDescriptor info{};
        info.nextInChain = &source;
        return graph.Device.CreateShaderModule(&info);
    }

    const CompiledStage* FindStage(const CompiledPipeline& compiled, lodestone::ShaderStageKind kind) noexcept
    {
        const auto ofKind = [kind](const CompiledStage& stage)
        {
            return stage.Stage == kind;
        };

        const auto stage = std::ranges::find_if(compiled.Stages, ofKind);
        return stage == compiled.Stages.end() ? nullptr : &*stage;
    }

}

}
