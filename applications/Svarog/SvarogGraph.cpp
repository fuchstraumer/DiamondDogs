#include "SvarogGraph.hpp"
#include "Declarations.hpp"
#include "DisplayTarget.hpp"
#include "GraphBuilder.hpp"
#include "ImGuiLoomRenderer.hpp"
#include "ImageDataFormats.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "ResourceContext.hpp"
#include "ResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "SequenceBuilder.hpp"
#include "Svarog.host.hpp"
#include "SvarogMeshes.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace svarog
{
namespace
{
    namespace composite = svarog_shaders::ColorComposite::ColorCompositeFS;
    using CompositeParams = composite::Params<svarog_shaders::CookProfile::Spirv>;

    constexpr loom::ResourceKey<loom::Image> k_Ui{ "Svarog.UiImage" };
    constexpr loom::ResourceKey<loom::Image> k_Scene{ "Svarog.Scene" };
    constexpr loom::ResourceKey<loom::Image> k_Depth{ "Svarog.Depth" };
    constexpr loom::ResourceKey<loom::Image> k_Bloom{ "Svarog.Bloom" };
    constexpr loom::ResourceKey<loom::Buffer> k_Exposure{ "Svarog.Exposure" };
    constexpr loom::ResourceKey<loom::Buffer> k_Vertices{ "Svarog.Vertices" };
    constexpr loom::ResourceKey<loom::Buffer> k_Instances{ "Svarog.Instances" };
    constexpr loom::ResourceKey<loom::Buffer> k_Frame{ "Svarog.Frame" };
    constexpr loom::ResourceKey<loom::Buffer> k_DrawArguments{ "Svarog.DrawArguments" };
    constexpr loom::ResourceKey<loom::Sampler> k_LinearClamp{ "Svarog.LinearClamp" };
    constexpr loom::SequenceKey k_WorldSequence{ "Svarog.World" };
    constexpr loom::AnchorKey k_WorldDrawn{ "Svarog.WorldDrawn" };
    constexpr loom::PassKey k_BackdropPass{ "Svarog.Backdrop" };
    constexpr loom::PassKey k_GridPass{ "Svarog.Grid" };
    constexpr loom::PassKey k_CompositePass{ "Svarog.Composite" };
    constexpr loom::ParamsKey<CompositeParams> k_CompositeParams{ "Svarog.CompositeParams" };

    constexpr std::array<loom::PassKey, k_ShapeCount> k_ShapePasses
    {
        loom::PassKey{ "Svarog.Boxes" },
        loom::PassKey{ "Svarog.Prisms" },
        loom::PassKey{ "Svarog.Cylinders" },
        loom::PassKey{ "Svarog.Spheres" },
    };

    struct DrawConstants
    {
        uint32_t FirstVertex{ 0u };
        uint32_t FirstInstance{ 0u };
    };

    struct DrawArguments
    {
        uint32_t VertexCount{ 0u };
        uint32_t InstanceCount{ 0u };
        uint32_t FirstVertex{ 0u };
        uint32_t FirstInstance{ 0u };
    };

    [[nodiscard]] std::string_view EncodingName(color::DisplayEncoding encoding) noexcept;
    [[nodiscard]] loom::ImageDeclaration ScreenImage(loom::ResourceKey<loom::Image> key,
                                                     lodestone::TextureFormat format);
    [[nodiscard]] loom::BufferDeclaration UploadBuffer(loom::ResourceKey<loom::Buffer> key, int64_t byte_size);
    // in a sequence, because Loom does not order draws that share attachments by their declaration order
    void DeclareScenePasses(loom::SequenceBuilder& sequence, const SceneGeometry& geometry);
    [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateStaticBuffer(ResourceContext& resources,
                                                                           const char* name,
                                                                           std::span<const std::byte> bytes);
    [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateBlackImage(ResourceContext& resources);
} // namespace

void DeclareSvarogGraph(loom::GraphBuilder& graph,
                        const SceneGeometry& geometry,
                        color::DisplayEncoding encoding)
{
    graph.Import(k_Screen);
    graph.Output(loom::OutputDeclaration{ .Target = k_Screen, .OnSkip = loom::OutputFallback::KeepLast() });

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
        .AppImages = {},
    });

    graph.Declare(ScreenImage(k_Scene, lodestone::TextureFormat::RGBA16Float));
    graph.Declare(ScreenImage(k_Depth, lodestone::TextureFormat::Depth32Float));

    graph.Import(loom::BufferImportDeclaration
    {
        .Key = k_Vertices,
        .ByteSize = static_cast<int64_t>(geometry.Vertices.size() * sizeof(SceneVertex)),
    });
    constexpr int64_t k_InstanceBytes = static_cast<int64_t>(sizeof(SceneInstance)) * k_MaxInstancesPerShape;
    graph.Declare(UploadBuffer(k_Instances, k_InstanceBytes * k_ShapeCount));
    graph.Declare(UploadBuffer(k_Frame, static_cast<int64_t>(sizeof(SceneFrame))));
    graph.Declare(UploadBuffer(k_DrawArguments,
                               static_cast<int64_t>(sizeof(DrawArguments)) * k_ShapeCount));
    const auto worldSequence = [&geometry](loom::SequenceBuilder& sequence)
    {
        DeclareScenePasses(sequence, geometry);
        sequence.ExposeAnchor(k_WorldDrawn);
    };
    graph.AddSequence(k_WorldSequence, worldSequence);

    graph.Import(loom::ImportDeclaration
    {
        .Key = k_Bloom,
        .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA16Float, 1),
    });
    graph.Import(loom::BufferImportDeclaration{ .Key = k_Exposure, .ByteSize = static_cast<int64_t>(sizeof(float)) });

    SamplerCreateInfo linear{};
    linear.MagFilter = ImageFilteringMode::Linear;
    linear.MinFilter = ImageFilteringMode::Linear;
    linear.MipFilter = ImageFilteringMode::Linear;
    linear.AddressU = SamplerCreateInfo::AddressMode::ClampToEdge;
    linear.AddressV = SamplerCreateInfo::AddressMode::ClampToEdge;
    linear.AddressW = SamplerCreateInfo::AddressMode::ClampToEdge;
    linear.Name = "Svarog.LinearClamp";
    graph.Declare(loom::SamplerDeclaration{ .Key = k_LinearClamp, .CreateInfo = linear });

    const auto drawComposite = [encoding](loom::DrawBuilder& pass)
    {
        pass.After(k_WorldDrawn);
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

void SupplySvarogGraph(loom::Graph& graph,
                       ResourceContext& resources,
                       const SceneGeometry& geometry,
                       const color::DisplayTarget& display)
{
    graph.Supply(k_Vertices,
                 CreateStaticBuffer(resources, "Svarog.Vertices", std::as_bytes(std::span{ geometry.Vertices })));
    graph.Supply(k_Bloom, CreateBlackImage(resources), ImageUsageBits::FragmentShaderSRV);

    const std::array<float, 1> noExposure{};
    graph.Supply(k_Exposure,
                 CreateStaticBuffer(resources, "Svarog.Exposure", std::as_bytes(std::span{ noExposure })));

    CompositeParams params{};
    params.display.PaperWhiteNits = display.PaperWhiteNits;
    params.display.PeakNits = display.PeakNits;
    params.display.BlackNits = display.BlackNits;
    params.display.BloomIntensity = 0.0f;
    graph.Set(k_CompositeParams, params);

    // an upload buffer's readers skip until its first Write, and the app cannot tick before the graph is ready
    const std::array<DrawArguments, k_ShapeCount> noDraws{};
    const SceneFrame noFrame{};
    graph.Write(k_DrawArguments, std::as_bytes(std::span{ noDraws }));
    graph.Write(k_Frame, std::as_bytes(std::span{ &noFrame, 1u }));
    graph.Write(k_Instances, std::span<const std::byte>{});
}

void WriteScene(loom::Graph& graph, const SceneGeometry& geometry, const SceneFrameData& scene)
{
    std::array<DrawArguments, k_ShapeCount> draws{};
    int64_t usedInstances = 0;

    for (int32_t shape = 0; shape < k_ShapeCount; ++shape)
    {
        draws[shape].VertexCount = static_cast<uint32_t>(geometry.Shapes[shape].Count);
        draws[shape].InstanceCount = static_cast<uint32_t>(scene.Counts[shape]);

        if (scene.Counts[shape] > 0)
        {
            usedInstances = (static_cast<int64_t>(shape) * k_MaxInstancesPerShape) + scene.Counts[shape];
        }
    }

    // Write keeps the bytes past the ones it is given, and no draw reads past its instance count
    const std::span<const SceneInstance> instances{ scene.Instances };
    graph.Write(k_Instances, std::as_bytes(instances.first(static_cast<size_t>(usedInstances))));
    graph.Write(k_Frame, std::as_bytes(std::span{ &scene.Frame, 1u }));
    graph.Write(k_DrawArguments, std::as_bytes(std::span{ draws }));
}

SceneResources SceneResourcesOf(const loom::Graph& graph) noexcept
{
    return SceneResources
    {
        .Vertices = graph.BufferOf(k_Vertices),
        .Bloom = graph.ImageOf(k_Bloom),
        .Exposure = graph.BufferOf(k_Exposure),
    };
}

void DestroySceneResources(ResourceContext& resources, const SceneResources& scene)
{
    for (const GraphicsResource& resource : { scene.Vertices, scene.Bloom, scene.Exposure })
    {
        if (resource)
        {
            [[maybe_unused]] const rhi::OperationFuture destroyed = resources.DestroyResource(resource);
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

    loom::ImageDeclaration ScreenImage(loom::ResourceKey<loom::Image> key, lodestone::TextureFormat format)
    {
        return loom::ImageDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Format = format,
            .Extent = loom::ExtentSource::OfTarget(k_Screen, 1.0f),
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        };
    }

    loom::BufferDeclaration UploadBuffer(loom::ResourceKey<loom::Buffer> key, int64_t byte_size)
    {
        return loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(byte_size),
            .Cpu = loom::CpuAccess::Upload,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        };
    }

    void DeclareScenePasses(loom::SequenceBuilder& sequence, const SceneGeometry& geometry)
    {
        const DrawConstants gridConstants{ static_cast<uint32_t>(geometry.Grid.First), 0u };

        // the backdrop pass runs first, so it writes every color texel and clears the depth
        const auto drawBackdrop = [](loom::DrawBuilder& pass)
        {
            pass.Shaders("SvarogScene", "BackdropVS", "BackdropFS");
            pass.Bind("Frame", k_Frame);
            pass.Color(0, k_Scene, loom::ColorLoad::DontCare(), loom::AttachmentStore::Store, loom::BlendMode::Opaque);
            pass.Depth(k_Depth,
                       loom::DepthLoad::Clear(0.0f),
                       loom::AttachmentStore::Store,
                       loom::CompareOp::Always,
                       loom::DepthWrite::Disabled);
            pass.Raster(loom::RasterState
            {
                .Topology = loom::PrimitiveTopology::TriangleList,
                .Polygon = loom::PolygonMode::Fill,
                .Cull = loom::CullMode::None,
                .Front = loom::FrontFace::CounterClockwise,
            });
            pass.Draw(3, 1, 0, 0);
        };
        sequence.AddDraw(k_BackdropPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, drawBackdrop);

        const auto drawGrid = [&gridConstants, &geometry](loom::DrawBuilder& pass)
        {
            pass.Shaders("SvarogScene", "GridVS", "GridFS");
            pass.Bind("Vertices", k_Vertices);
            pass.Bind("Frame", k_Frame);
            pass.StaticParams(gridConstants);
            pass.Color(0, k_Scene, loom::ColorLoad::Keep(), loom::AttachmentStore::Store, loom::BlendMode::Opaque);
            pass.Depth(k_Depth,
                       loom::DepthLoad::Keep(),
                       loom::AttachmentStore::Store,
                       loom::CompareOp::Greater,
                       loom::DepthWrite::Enabled);
            pass.Raster(loom::RasterState
            {
                .Topology = loom::PrimitiveTopology::LineList,
                .Polygon = loom::PolygonMode::Fill,
                .Cull = loom::CullMode::None,
                .Front = loom::FrontFace::CounterClockwise,
            });
            pass.Draw(geometry.Grid.Count, 1, 0, 0);
        };
        sequence.AddDraw(k_GridPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, drawGrid);

        for (int32_t shape = 0; shape < k_ShapeCount; ++shape)
        {
            const DrawConstants constants
            {
                static_cast<uint32_t>(geometry.Shapes[shape].First),
                static_cast<uint32_t>(shape * k_MaxInstancesPerShape),
            };
            const auto drawShape = [&constants, shape](loom::DrawBuilder& pass)
            {
                pass.Shaders("SvarogScene", "PrimitiveVS", "PrimitiveFS");
                pass.Bind("Vertices", k_Vertices);
                pass.Bind("Instances", k_Instances);
                pass.Bind("Frame", k_Frame);
                pass.StaticParams(constants);
                pass.Color(0, k_Scene, loom::ColorLoad::Keep(), loom::AttachmentStore::Store, loom::BlendMode::Opaque);
                pass.Depth(k_Depth,
                           loom::DepthLoad::Keep(),
                           loom::AttachmentStore::Store,
                           loom::CompareOp::Greater,
                           loom::DepthWrite::Enabled);
                pass.Raster(loom::RasterState
                {
                    .Topology = loom::PrimitiveTopology::TriangleList,
                    .Polygon = loom::PolygonMode::Fill,
                    .Cull = loom::CullMode::Back,
                    .Front = loom::FrontFace::CounterClockwise,
                });
                pass.DrawIndirect(k_DrawArguments, static_cast<int64_t>(sizeof(DrawArguments)) * shape);
            };
            sequence.AddDraw(k_ShapePasses[shape],
                          loom::RunPolicy::EveryFrame,
                          loom::QueueAffinity::Graphics,
                          drawShape);
        }
    }

    rhi::ResourceFuture<GraphicsResource> CreateStaticBuffer(ResourceContext& resources,
                                                             const char* name,
                                                             std::span<const std::byte> bytes)
    {
        const RhiBufferResourceData data{ .Data = bytes, .DestinationOffset = 0u };
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = BufferUsageBits::VertexShaderSRV | BufferUsageBits::FragmentShaderSRV;
        info.Size = bytes.size();
        info.Name = name;
        return resources.CreateBuffer(info, std::span{ &data, 1u });
    }

    rhi::ResourceFuture<GraphicsResource> CreateBlackImage(ResourceContext& resources)
    {
        constexpr std::array<uint16_t, 4> k_BlackPixel{};
        const RhiImageResourceData data
        {
            .Data = std::as_bytes(std::span{ k_BlackPixel }),
            .Width = 1,
            .Height = 1,
            .Depth = 1,
        };
        ImageCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Type = ImageType::Type2D;
        info.Format = CommonFormats::RGBA16_Float;
        info.Usage = ImageUsageBits::FragmentShaderSRV | ImageUsageBits::TransferDestination;
        info.Width = 1u;
        info.Height = 1u;
        info.Depth = 1u;
        info.ViewInfo = ImageViewCreateInfo{};
        info.Name = "Svarog.Bloom";
        return resources.CreateImage(info, std::span{ &data, 1u }, ImageUsageBits::FragmentShaderSRV);
    }
} // namespace
} // namespace svarog
