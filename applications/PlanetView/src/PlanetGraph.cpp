#include "PlanetGraph.hpp"
#include "AtmosphereLoom.hpp"
#include "Declarations.hpp"
#include "DisplayTarget.hpp"
#include "GraphBuilder.hpp"
#include "ImageDataFormats.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "PlanetCamera.hpp"
#include "PlanetSky.hpp"
#include "ResourceContext.hpp"
#include "ResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "SceneDeferredLoom.hpp"
#include "SceneGBufferLayout.hpp"
#include "SequenceBuilder.hpp"
#include "TemporalLoom.hpp"
#include "TerrainLoom.hpp"
#include "math/MathStorage.hpp"
#include "math/ShaderHostTypes.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace planet_view
{
    namespace
    {
        namespace host = planet_view_shaders;

        constexpr loom::ResourceKey<loom::Buffer> k_AtmosphereParams{ "Planet.AtmosphereParams" };
        constexpr loom::ResourceKey<loom::Image> k_UiPlaceholder{ "Planet.UiPlaceholder" };
        constexpr loom::ResourceKey<loom::Image> k_BloomPlaceholder{ "Planet.BloomPlaceholder" };
        constexpr loom::ResourceKey<loom::Sampler> k_LinearClampSampler{ "Planet.LinearClampSampler" };
        constexpr loom::ResourceKey<loom::Sampler> k_SkyViewSampler{ "Planet.SkyViewSampler" };
        constexpr loom::SequenceKey k_CompositeSequence{ "Planet.Composite.Sequence" };
        constexpr loom::PassKey k_CompositePass{ "Planet.Composite" };
        constexpr loom::AnchorKey k_CompositeDone{ "Planet.Composite.Done" };
        constexpr loom::ParamsKey<HostCompositeParams> k_CompositeParams{ "Planet.Composite.Params" };

        constexpr int64_t k_ResourceTimeoutNs = 5'000'000'000;
        // space (black, or the dim star cube) is clamped to this, so the planet sets the exposure. At -8 the average
        // follows the star field, which covers most pixels: the stars stay as bright and the planet overexposes
        constexpr float k_MinLogLum = -3.0f;
        constexpr float k_MaxLogLum = 4.0f;
        constexpr float k_AutoExposureSpeed = 1.5f;

        [[nodiscard]] std::string_view TonemapperTypeName(color::TonemapperKind kind) noexcept
        {
            switch (kind)
            {
            case color::TonemapperKind::Passthrough:
                return "Passthrough";
            case color::TonemapperKind::FalseColorEv:
                return "FalseColorEv";
            case color::TonemapperKind::KhronosNeutral:
                return "KhronosNeutral";
            case color::TonemapperKind::AgX:
                return "AgX";
            case color::TonemapperKind::AgXPunchy:
                return "AgXPunchy";
            default:
                return "";
            }
        }

        [[nodiscard]] std::string_view EncodingCaseName(color::DisplayEncoding encoding) noexcept
        {
            switch (encoding)
            {
            case color::DisplayEncoding::SrgbNonlinear:
                return "SrgbNonlinear";
            case color::DisplayEncoding::ScRgbLinear:
                return "ScRgbLinear";
            case color::DisplayEncoding::Hdr10Pq:
                return "Hdr10Pq";
            default:
                return "";
            }
        }

        [[nodiscard]] GraphicsResource WaitFor(ResourceContext& resource_context,
                                               const rhi::ResourceFuture<GraphicsResource>& future)
        {
            if (resource_context.Wait(future, k_ResourceTimeoutNs) != rhi::FutureState::Complete)
            {
                return GraphicsResource::Null();
            }

            return future.Get();
        }

        [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateBuffer(ResourceContext& resource_context,
                                                                         std::span<const std::byte> bytes,
                                                                         ResourceDomain domain,
                                                                         BufferUsageBits usage,
                                                                         const char* name)
        {
            const RhiBufferResourceData data{ .Data = bytes, .DestinationOffset = 0u };
            const BufferCreateInfo info
            {
                .Domain = domain,
                .Flags = {},
                .ViewFormat = std::nullopt,
                .Usage = usage,
                .Size = bytes.size(),
                .Name = name,
            };

            return resource_context.CreateBuffer(info, std::span{ &data, 1 });
        }

        [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateSolidImage(ResourceContext& resource_context,
                                                                             ImageFormat format,
                                                                             std::span<const std::byte> texel,
                                                                             const char* name)
        {
            const RhiImageResourceData data{ .Data = texel, .Width = 1, .Height = 1, .Depth = 1 };
            const ImageCreateInfo info
            {
                .Domain = ResourceDomain::GPUOnly,
                .Flags = {},
                .Type = ImageType::Type2D,
                .Format = format,
                .Usage = ImageUsageBits::SampledImage | ImageUsageBits::FragmentShaderSRV,
                .Width = 1u,
                .Height = 1u,
                .Depth = 1u,
                .MipLevels = 1u,
                .ArrayLayers = 1u,
                .SampleCount = 1u,
                .ViewInfo = ImageViewCreateInfo{},
                .SamplerInfo = std::nullopt,
                .Name = name,
            };

            return resource_context.CreateImage(info, std::span{ &data, 1 }, ImageUsageBits::FragmentShaderSRV);
        }

        [[nodiscard]] SamplerCreateInfo LinearSampler(SamplerCreateInfo::AddressMode address_u, const char* name)
        {
            SamplerCreateInfo sampler{};
            sampler.MagFilter = ImageFilteringMode::Linear;
            sampler.MinFilter = ImageFilteringMode::Linear;
            sampler.MipFilter = ImageFilteringMode::Linear;
            sampler.AddressU = address_u;
            sampler.AddressV = SamplerCreateInfo::AddressMode::ClampToEdge;
            sampler.AddressW = SamplerCreateInfo::AddressMode::ClampToEdge;
            sampler.Name = name;
            return sampler;
        }

        void DeclareComposite(loom::GraphBuilder& graph, color::TonemapperKind tonemapper, color::DisplayEncoding encoding)
        {
            const auto compositeDraw = [tonemapper, encoding](loom::DrawBuilder& pass)
            {
                namespace entryPoint = host::ColorComposite::ColorCompositeFS;
                pass.Shaders("ColorComposite", "ColorCompositeVS", "ColorCompositeFS");
                pass.Pin("TONEMAPPER", loom::AxisValue::Interface(TonemapperTypeName(tonemapper)));
                pass.Pin("ENCODE", loom::AxisValue::EnumCase(EncodingCaseName(encoding)));
                pass.Bind(entryPoint::SceneTarget, ocean::OceanTemporalGraph::HdrResolvedKey());
                pass.Bind(entryPoint::UiTarget, k_UiPlaceholder);
                pass.Bind(entryPoint::BloomTarget, k_BloomPlaceholder);
                pass.Bind(entryPoint::BloomSampler, k_LinearClampSampler);
                pass.Bind(entryPoint::ExposureEv, ocean::OceanTemporalGraph::CompositeExposureEvKey());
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

            const auto compositeSequence = [&compositeDraw](loom::SequenceBuilder& sequence)
            {
                sequence.After(ocean::OceanTemporalGraph::GetAnchor());
                sequence.AddDraw(k_CompositePass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, compositeDraw);
                sequence.ExposeAnchor(k_CompositeDone);
            };

            graph.AddSequence(k_CompositeSequence, compositeSequence);
        }

        template<typename Rows>
        void WriteRows(Rows& rows, const Double4x4& matrix) noexcept
        {
            for (size_t row = 0u; row < 4u; ++row)
            {
                rows[row] = math::Float4{ static_cast<float>(matrix[row][0]),
                                          static_cast<float>(matrix[row][1]),
                                          static_cast<float>(matrix[row][2]),
                                          static_cast<float>(matrix[row][3]) };
            }
        }
    }

    void DeclarePlanetGraph(loom::GraphBuilder& graph, color::TonemapperKind tonemapper, color::DisplayEncoding encoding)
    {
        graph.Import(k_Screen);
        graph.Output(loom::OutputDeclaration{ .Target = k_Screen, .OnSkip = loom::OutputFallback::Clear(0.0f, 0.0f, 0.0f, 1.0f) });

        graph.Import(loom::BufferImportDeclaration
        {
            .Key = k_AtmosphereParams,
            .ByteSize = static_cast<int64_t>(sizeof(ocean::HostHillaireAtmosphereParams)),
        });
        graph.Import(loom::BufferImportDeclaration
        {
            .Key = ocean::OceanTemporalGraph::ExposureStateKey(),
            .ByteSize = static_cast<int64_t>(sizeof(float) * 4u),
        });
        graph.Import(loom::ImportDeclaration
        {
            .Key = k_UiPlaceholder,
            .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA8Unorm, 1),
        });
        graph.Import(loom::ImportDeclaration
        {
            .Key = k_BloomPlaceholder,
            .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA16Float, 1),
        });

        graph.Declare(loom::SamplerDeclaration
        {
            .Key = k_LinearClampSampler,
            .CreateInfo = LinearSampler(SamplerCreateInfo::AddressMode::ClampToEdge, "Planet.LinearClampSampler"),
        });
        graph.Declare(loom::SamplerDeclaration
        {
            .Key = k_SkyViewSampler,
            .CreateInfo = LinearSampler(SamplerCreateInfo::AddressMode::Repeat, "Planet.SkyViewSampler"),
        });

        ocean::OceanAtmosphereGraph::Declare(graph, ocean::OceanAtmosphereDeclaration
        {
            .AtmosphereParams = k_AtmosphereParams,
            .LinearClampSampler = k_LinearClampSampler,
            .SkyViewSampler = k_SkyViewSampler,
            .Mode = ocean::AtmosphereMode::Hillaire,
        });

        scene::SceneDeferredGraph::DeclareGBuffer(graph, scene::SceneGBufferDeclaration{ .ExtentTarget = k_Screen });
        DeclareTerrain(graph);

        const std::array<loom::AnchorKey, 1> producers{ TerrainDoneAnchor() };
        scene::SceneDeferredGraph::DeclareLighting(graph, scene::SceneLightingDeclaration
        {
            .ExtentTarget = k_Screen,
            .AtmosphereParams = k_AtmosphereParams,
            .TransmittanceLut = ocean::OceanAtmosphereGraph::TransmittanceLutKey(),
            .SkyViewLut = ocean::OceanAtmosphereGraph::SkyViewLutKey(),
            .AerialPerspectiveLut = ocean::OceanAtmosphereGraph::AerialPerspectiveLutKey(),
            .AtmosphereLighting = ocean::OceanAtmosphereGraph::AtmosphereLightingKey(),
            .SkyViewSampler = k_SkyViewSampler,
            .LinearSampler = k_LinearClampSampler,
            .AfterEnvironment = ocean::OceanAtmosphereGraph::GetAnchor(),
            .AfterProducers = producers,
        });

        DeclareStars(graph,
                     scene::SceneDeferredGraph::OpaqueLitAnchor(),
                     k_AtmosphereParams,
                     ocean::OceanAtmosphereGraph::TransmittanceLutKey(),
                     k_LinearClampSampler);

        ocean::OceanTemporalGraph::Declare(graph, ocean::OceanTemporalDeclaration
        {
            .ExtentTarget = k_Screen,
            .HdrLighting = scene::SceneDeferredGraph::SceneColorKey(),
            .SceneMotion = scene::SceneDeferredGraph::MotionKey(),
            .LinearClampSampler = k_LinearClampSampler,
            // the stars add to the scene color after the lighting, so TAA waits for them
            .AfterDeferred = StarsDoneAnchor(),
            .Taa = ocean::TemporalTaaMode::Enabled,
            .AutoExposure = ocean::TemporalAutoExposureMode::Enabled,
            .WaveOps = ocean::TemporalAutoExposureWaveOps::Enabled,
        });

        DeclareComposite(graph, tonemapper, encoding);
    }

    GraphImports SupplyGraphImports(loom::Graph& graph, ResourceContext& resource_context)
    {
        GraphImports imports{};

        const ocean::HostHillaireAtmosphereParams atmosphere = ocean::BuildHillaireAtmosphereParams(ocean::AtmosphereSettings{});
        rhi::ResourceFuture<GraphicsResource> atmosphereFuture =
            CreateBuffer(resource_context,
                         std::as_bytes(std::span{ &atmosphere, 1 }),
                         ResourceDomain::CPUToGPU,
                         BufferUsageBits::ComputeShaderUBO,
                         "Planet.AtmosphereParams");

        const std::array<float, 4> zeroState{ 0.0f, 0.0f, 0.0f, 0.0f };
        rhi::ResourceFuture<GraphicsResource> stateFuture =
            CreateBuffer(resource_context,
                         std::as_bytes(std::span{ zeroState }),
                         ResourceDomain::GPUOnly,
                         BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource,
                         "Planet.ExposureState");

        const std::array<uint8_t, 4> clearUi{ 0u, 0u, 0u, 0u };
        const std::array<uint16_t, 4> blackBloom{ 0u, 0u, 0u, 0u };
        rhi::ResourceFuture<GraphicsResource> uiFuture =
            CreateSolidImage(resource_context, CommonFormats::RGBA8_UNorm, std::as_bytes(std::span{ clearUi }), "Planet.UiPlaceholder");
        rhi::ResourceFuture<GraphicsResource> bloomFuture =
            CreateSolidImage(resource_context, CommonFormats::RGBA16_Float, std::as_bytes(std::span{ blackBloom }), "Planet.BloomPlaceholder");

        imports.AtmosphereParams = WaitFor(resource_context, atmosphereFuture);
        imports.ExposureState = WaitFor(resource_context, stateFuture);
        imports.UiPlaceholder = WaitFor(resource_context, uiFuture);
        imports.BloomPlaceholder = WaitFor(resource_context, bloomFuture);

        graph.Supply(k_AtmosphereParams, std::move(atmosphereFuture));
        graph.Supply(ocean::OceanTemporalGraph::ExposureStateKey(), std::move(stateFuture));
        graph.Supply(k_UiPlaceholder, std::move(uiFuture), ImageUsageBits::FragmentShaderSRV);
        graph.Supply(k_BloomPlaceholder, std::move(bloomFuture), ImageUsageBits::FragmentShaderSRV);
        return imports;
    }

    void DestroyGraphImports(ResourceContext& resource_context, GraphImports& imports)
    {
        const auto destroy = [&resource_context](GraphicsResource& resource)
        {
            if (static_cast<bool>(resource))
            {
                (void)resource_context.DestroyResource(resource);
                resource = GraphicsResource::Null();
            }
        };

        destroy(imports.AtmosphereParams);
        destroy(imports.ExposureState);
        destroy(imports.UiPlaceholder);
        destroy(imports.BloomPlaceholder);
    }

    void SetFramePassParams(loom::Graph& graph, const FramePassInputs& inputs)
    {
        const uint32_t width = inputs.Width;
        const uint32_t height = inputs.Height;
        const math::Float2 invDimensions{ 1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height) };
        const math::shader_host::UInt2 tileCounts{ (width + scene::k_TileSize - 1u) / scene::k_TileSize,
                                                   (height + scene::k_TileSize - 1u) / scene::k_TileSize };
        const Double4x4 inverse = Inverse(inputs.JitteredViewProjection);
        const math::Float3 eye = inputs.EyeView.ToFloat3();
        const math::Float3 sun = inputs.SunDirectionView.ToFloat3();
        const math::Float4 cameraPositionSkyScale{ eye.x, eye.y, eye.z, inputs.SkyScale };
        const math::Float4 sunDirectionUseAtmosphere{ sun.x, sun.y, sun.z, inputs.UseAtmosphere ? 1.0f : 0.0f };

        scene::HostSceneClassifyParams classifyParams{};
        classifyParams.Push.Dimensions = { width, height };
        classifyParams.Push.TileCounts = tileCounts;
        graph.Set(scene::SceneDeferredGraph::ClassifyParamsKey(), classifyParams);

        scene::HostSceneDepthCopyParams depthCopyParams{};
        depthCopyParams.Push.Dimensions = { width, height };
        depthCopyParams.Push.TileCounts = tileCounts;
        graph.Set(scene::SceneDeferredGraph::DepthCopyParamsKey(), depthCopyParams);

        scene::HostSceneSkyParams skyParams{};
        WriteRows(skyParams.Push.InvViewProjection, inverse);
        skyParams.Push.CameraPositionSkyScale = cameraPositionSkyScale;
        skyParams.Push.SunDirectionUseAtmosphere = sunDirectionUseAtmosphere;
        skyParams.Push.Dimensions = { width, height };
        skyParams.Push.InvDimensions = invDimensions;
        graph.Set(scene::SceneDeferredGraph::SkyParamsKey(), skyParams);

        scene::HostSceneStandardParams standardParams{};
        WriteRows(standardParams.Push.InvViewProjection, inverse);
        standardParams.Push.CameraPositionSkyScale = cameraPositionSkyScale;
        standardParams.Push.SunDirectionUseAtmosphere = sunDirectionUseAtmosphere;
        standardParams.Push.Dimensions = { width, height };
        standardParams.Push.InvDimensions = invDimensions;
        graph.Set(scene::SceneDeferredGraph::StandardParamsKey(), standardParams);

        const math::Float4x4 inverseFloat{
            math::Float4{ static_cast<float>(inverse[0][0]), static_cast<float>(inverse[0][1]), static_cast<float>(inverse[0][2]), static_cast<float>(inverse[0][3]) },
            math::Float4{ static_cast<float>(inverse[1][0]), static_cast<float>(inverse[1][1]), static_cast<float>(inverse[1][2]), static_cast<float>(inverse[1][3]) },
            math::Float4{ static_cast<float>(inverse[2][0]), static_cast<float>(inverse[2][1]), static_cast<float>(inverse[2][2]), static_cast<float>(inverse[2][3]) },
            math::Float4{ static_cast<float>(inverse[3][0]), static_cast<float>(inverse[3][1]), static_cast<float>(inverse[3][2]), static_cast<float>(inverse[3][3]) },
        };
        ocean::OceanAtmosphereGraph::SetFrameParams(graph, inverseFloat, eye, sun);

        ocean::HostTaaParams taaParams{};
        taaParams.Push.Dimensions = { width, height };
        taaParams.Push.InvDimensions = invDimensions;
        taaParams.Push.UseTaa = inputs.UseTaa ? 1u : 0u;
        taaParams.Push.BlendAlpha = inputs.TaaBlendAlpha;
        taaParams.Push.Padding = math::Float2{ 0.0f, 0.0f };
        graph.Set(ocean::OceanTemporalGraph::TaaParamsKey(), taaParams);

        ocean::HostAutoExposureParams exposureParams{};
        exposureParams.Push.Dimensions = { width, height };
        exposureParams.Push.DeltaTime = inputs.DeltaSeconds;
        exposureParams.Push.AdaptationSpeed = k_AutoExposureSpeed;
        exposureParams.Push.MinLogLum = k_MinLogLum;
        exposureParams.Push.MaxLogLum = k_MaxLogLum;
        exposureParams.Push.CompensationEv = inputs.ExposureCompensationEv;
        exposureParams.Push.Padding = 0.0f;
        graph.Set(ocean::OceanTemporalGraph::AutoExposureParamsKey(), exposureParams);

        // the reduce stage reads the same push block
        ocean::HostExposureReduceParams reduceParams{};
        reduceParams.Push = exposureParams.Push;
        graph.Set(ocean::OceanTemporalGraph::ExposureReduceParamsKey(), reduceParams);

        HostCompositeParams compositeParams{};
        compositeParams.display.PaperWhiteNits = inputs.Display.PaperWhiteNits;
        compositeParams.display.PeakNits = inputs.Display.PeakNits;
        compositeParams.display.BlackNits = inputs.Display.BlackNits;
        compositeParams.display.BloomIntensity = 0.0f;
        graph.Set(k_CompositeParams, compositeParams);
    }

    loom::AnchorKey CompositeDoneAnchor() noexcept
    {
        return k_CompositeDone;
    }
}
