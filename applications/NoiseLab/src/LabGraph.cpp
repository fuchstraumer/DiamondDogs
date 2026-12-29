#include "LabGraph.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "ImGuiLoomRenderer.hpp"
#include "ImageDataFormats.hpp"
#include "LoomGraph.hpp"
#include "PassBuilders.hpp"
#include "PreviewAtlas.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "RhiResourceFlags.hpp"
#include <cstddef>
#include <format>
#include <optional>
#include <span>
#include <string_view>

namespace noise_lab
{

namespace
{
    namespace composite = noise_lab_shaders::ColorComposite::ColorCompositeFS;
    using CompositeParams = composite::Params<noise_lab_shaders::CookProfile::Spirv>;

    constexpr loom::ResourceKey<loom::Image> k_Ui{ "NoiseLab.UiImage" };
    constexpr loom::ResourceKey<loom::Image> k_Scene{ "NoiseLab.Scene" };
    constexpr loom::ResourceKey<loom::Image> k_Bloom{ "NoiseLab.Bloom" };
    constexpr loom::ResourceKey<loom::Buffer> k_Exposure{ "NoiseLab.Exposure" };
    constexpr loom::ResourceKey<loom::Sampler> k_LinearClamp{ "NoiseLab.LinearClamp" };
    constexpr loom::PassKey k_CompositePass{ "NoiseLab.Composite" };
    constexpr loom::ParamsKey<CompositeParams> k_CompositeParams{ "NoiseLab.CompositeParams" };

    [[nodiscard]] std::string_view EncodingName(color::DisplayEncoding encoding) noexcept;
    [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateBlackImage(ResourceContext& resources, const char* name);
}

void DeclareLabGraph(loom::GraphBuilder& graph, color::DisplayEncoding encoding)
{
    graph.Import(k_Screen);
    graph.Output(loom::OutputDeclaration{ .Target = k_Screen, .OnSkip = loom::OutputFallback::KeepLast() });

    for (const loom::ResourceKey<loom::Image>& source : k_PreviewSources)
    {
        graph.Import(loom::ImportDeclaration
        {
            .Key = source,
            .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::R32Float, 1),
        });
    }

    graph.Import(loom::ImportDeclaration
    {
        .Key = k_PreviewAtlas,
        .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA8Unorm, 1),
    });

    const auto preview = [](loom::DispatchBuilder& pass)
    {
        pass.Shader("FieldPreview", "FieldPreviewCS");

        for (size_t lane = 0; lane < k_PreviewSources.size(); ++lane)
        {
            pass.Bind(std::format("Field{}", lane), k_PreviewSources[lane], loom::AccessModifier::ReadOnly);
        }

        // read and write: the other tiles keep their pictures
        pass.Bind("Atlas", k_PreviewAtlas);
        pass.Params(k_PreviewParams);
        pass.DispatchThreads(k_PreviewTileSize, k_PreviewTileSize, k_PreviewLanes);
    };
    graph.AddDispatch(k_PreviewPass, loom::RunPolicy::OnTrigger, loom::QueueAffinity::Graphics, preview);

    // persistent: it keeps the last UI in the frames that draw none
    graph.Declare(loom::ImageDeclaration
    {
        .Key = k_Ui,
        .Lifetime = loom::ResourceLifetime::Persistent,
        .Format = lodestone::TextureFormat::RGBA8Unorm,
        .Extent = loom::ExtentSource::OfTarget(k_Screen, 1.0f),
        .Mips = loom::MipSource::One(),
        .Layers = loom::LayerSource::Fixed(1),
        .Cpu = loom::CpuAccess::None,
        .HistoryDepth = 0,
        .NoHistoryAction = loom::OnNoHistory::Invalid,
    });
    imgui_loom::AddDrawPass(graph, imgui_loom::DrawPassInfo
    {
        .Pass = k_UiPass,
        .Target = k_Ui,
        .Policy = loom::RunPolicy::OnTrigger,
        .AppImages = std::span{ &k_PreviewAtlas, static_cast<size_t>(k_LabAppImageCount) },
    });

    for (const loom::ResourceKey<loom::Image>& input : { k_Scene, k_Bloom })
    {
        graph.Import(loom::ImportDeclaration
        {
            .Key = input,
            .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA16Float, 1),
        });
    }

    graph.Import(loom::BufferImportDeclaration{ .Key = k_Exposure, .ByteSize = static_cast<int64_t>(sizeof(float)) });
    SamplerCreateInfo linear{};
    linear.MagFilter = ImageFilteringMode::Linear;
    linear.MinFilter = ImageFilteringMode::Linear;
    linear.MipFilter = ImageFilteringMode::Linear;
    linear.AddressU = SamplerCreateInfo::AddressMode::ClampToEdge;
    linear.AddressV = SamplerCreateInfo::AddressMode::ClampToEdge;
    linear.AddressW = SamplerCreateInfo::AddressMode::ClampToEdge;
    linear.Name = "NoiseLab.LinearClamp";
    graph.Declare(loom::SamplerDeclaration{ .Key = k_LinearClamp, .CreateInfo = linear });

    const auto drawComposite = [encoding](loom::DrawBuilder& pass)
    {
        pass.Shaders("ColorComposite", "ColorCompositeVS", "ColorCompositeFS");
        pass.Pin("TONEMAPPER", loom::AxisValue::Interface("Passthrough"));
        pass.Pin("ENCODE", loom::AxisValue::EnumCase(EncodingName(encoding)));
        pass.Bind(composite::SceneTarget, k_Scene);
        pass.Bind(composite::UiTarget, k_Ui);
        pass.Bind(composite::BloomTarget, k_Bloom);
        pass.Bind(composite::BloomSampler, k_LinearClamp);
        pass.Bind(composite::ExposureEv, k_Exposure);
        pass.Params(k_CompositeParams);
        pass.Color(0, k_Screen, loom::ColorLoad::DontCare(), loom::AttachmentStore::Store, loom::BlendMode::Opaque);
        pass.Raster(loom::RasterState
        {
            .Topology = loom::PrimitiveTopology::TriangleList,
            .Polygon = loom::PolygonMode::Fill,
            .Cull = loom::CullMode::None,
            .Front = loom::FrontFace::CounterClockwise,
        });
        pass.Draw(3, 1, 0, 0);
    };
    graph.AddDraw(k_CompositePass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, drawComposite);
}

void SupplyComposite(loom::Graph& graph, ResourceContext& resources, const color::DisplayTarget& display)
{
    graph.Supply(k_Scene, CreateBlackImage(resources, "NoiseLab.Scene"), ImageUsageBits::FragmentShaderSRV);
    graph.Supply(k_Bloom, CreateBlackImage(resources, "NoiseLab.Bloom"), ImageUsageBits::FragmentShaderSRV);

    const std::array<float, 1> noExposure{};
    const RhiBufferResourceData data{ .Data = std::as_bytes(std::span{ noExposure }), .DestinationOffset = 0u };
    BufferCreateInfo info{};
    info.Domain = ResourceDomain::GPUOnly;
    info.Usage = BufferUsageBits::FragmentShaderSRV;
    info.Size = sizeof(noExposure);
    info.Name = "NoiseLab.Exposure";
    graph.Supply(k_Exposure, resources.CreateBuffer(info, std::span{ &data, 1u }));

    CompositeParams params{};
    params.display.PaperWhiteNits = display.PaperWhiteNits;
    params.display.PeakNits = display.PeakNits;
    params.display.BlackNits = display.BlackNits;
    params.display.BloomIntensity = 0.0f;
    graph.Set(k_CompositeParams, params);
}

CompositeInputs CompositeInputsOf(const loom::Graph& graph) noexcept
{
    return CompositeInputs
    {
        .Scene = graph.ImageOf(k_Scene),
        .Bloom = graph.ImageOf(k_Bloom),
        .Exposure = graph.BufferOf(k_Exposure),
    };
}

void DestroyCompositeInputs(ResourceContext& resources, const CompositeInputs& inputs)
{
    for (const GraphicsResource& input : { inputs.Scene, inputs.Bloom, inputs.Exposure })
    {
        if (input)
        {
            [[maybe_unused]] const rhi::OperationFuture destroyed = resources.DestroyResource(input);
        }
    }
}

namespace
{
    std::string_view EncodingName(color::DisplayEncoding encoding) noexcept
    {
        switch (encoding)
        {
        case color::DisplayEncoding::ScRgbLinear:
            return "ScRgbLinear";
        case color::DisplayEncoding::Hdr10Pq:
            return "Hdr10Pq";
        default:
            return "SrgbNonlinear";
        }
    }

    rhi::ResourceFuture<GraphicsResource> CreateBlackImage(ResourceContext& resources, const char* name)
    {
        const std::array<uint16_t, 4> black{};
        const RhiImageResourceData data{ .Data = std::as_bytes(std::span{ black }), .Width = 1, .Height = 1, .Depth = 1 };
        ImageCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Type = ImageType::Type2D;
        info.Format = CommonFormats::RGBA16_Float;
        info.Usage = ImageUsageBits::FragmentShaderSRV | ImageUsageBits::TransferDestination;
        info.Width = 1u;
        info.Height = 1u;
        info.Depth = 1u;
        info.ViewInfo = ImageViewCreateInfo{};
        info.Name = name;

        return resources.CreateImage(info, std::span{ &data, 1u }, ImageUsageBits::FragmentShaderSRV);
    }
}

}
