#include "OceanGraph.hpp"
#include "../simulation/OceanSimulation.hpp"
#include "CdlodLoom.hpp"
#include "Declarations.hpp"
#include "DeferredLoom.hpp"
#include "DonelanBannerNormLUT.hpp"
#include "FoamStepper.hpp"
#include "GraphBuilder.hpp"
#include "ImageDataFormats.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "OceanFft.host.hpp"
#include "OceanSimulationLoom.hpp"
#include "OceanTypes.hpp"
#include "ResourceContext.hpp"
#include "ResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "ShaderLibraryTypes.hpp"
#include "SurfaceLoom.hpp"
#include "TemporalLoom.hpp"
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <utility>

namespace ocean_loom
{
    using namespace loom;

    namespace
    {
        namespace host = ocean_fft_shaders;
        constexpr host::CookProfile Profile = host::CookProfile::Spirv;
        using CascadeParameters = host::CascadeParameters<Profile, lodestone::LayoutRule::Std140>;
        using SpectrumParameters = host::SpectrumParameters<Profile, lodestone::LayoutRule::Std140>;
        using OceanViewParameters = host::OceanViewParameters<Profile, lodestone::LayoutRule::Std140>;
        using FrameConstantsType = host::FrameConstants<Profile, lodestone::LayoutRule::Std140>;
        using AtmosphereParametersType = host::AtmosphereParameters<Profile, lodestone::LayoutRule::Std140>;
        using QuadtreeParamsType = host::OceanQuadtreeParams<Profile, lodestone::LayoutRule::Std140>;

        constexpr ResourceKey<Buffer> CascadeParams{ "Ocean.CascadeParams" };
        constexpr ResourceKey<Buffer> SpectrumParams{ "Ocean.SpectrumParams" };
        constexpr ResourceKey<Buffer> OceanViewParams{ "Ocean.OceanViewParams" };
        constexpr ResourceKey<Buffer> OceanFrameConstants{ "Ocean.FrameConstants" };
        constexpr ResourceKey<Buffer> AtmosphereParams{ "Ocean.AtmosphereParams" };
        constexpr ResourceKey<Image> NormalizationLut{ "Ocean.NormalizationLut" };
        constexpr ResourceKey<Image> FoamSurfaceTexture{ "Ocean.FoamSurface" };
        constexpr ResourceKey<Image> FoamNormalTexture{ "Ocean.FoamNormal" };
        constexpr ResourceKey<Image> SeabedColorTexture{ "Ocean.SeabedColor" };
        constexpr ResourceKey<Image> SeabedDepthTexture{ "Ocean.SeabedDepth" };
        constexpr ResourceKey<Image> SkyDomeTexture{ "Ocean.SkyDome" };
        constexpr ResourceKey<Image> HistoryColorPlaceholder{ "Ocean.HistoryColor" };
        constexpr ResourceKey<Image> TransmittanceLut{ "Ocean.TransmittanceLut" };
        constexpr ResourceKey<Image> InscatterLut{ "Ocean.InscatterLut" };
        constexpr ResourceKey<Sampler> OceanSampler{ "Ocean.OceanSampler" };
        constexpr ResourceKey<Sampler> LinearClampSampler{ "Ocean.LinearClampSampler" };
        constexpr ResourceKey<Sampler> PointClampSampler{ "Ocean.PointClampSampler" };
        constexpr ResourceKey<Sampler> SkyDomeSampler{ "Ocean.SkyDomeSampler" };

        constexpr ResourceKey<Buffer> QuadtreeParams{ "Ocean.QuadtreeParams" };
        constexpr ResourceKey<Buffer> SelectedPatches{ "Ocean.SelectedPatches" };

        constexpr int32_t k_IfftSize = 512;

        [[nodiscard]] constexpr BufferDeclaration ShaderSizedBuffer(ResourceKey<Buffer> key,
                                                                    ResourceLifetime lifetime) noexcept;
        [[nodiscard]] CascadeParameters MakeCascadeParameters() noexcept;
        [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateUniform(ResourceContext& rsrc_context,
                                                                          std::span<const std::byte> data_bytes,
                                                                          size_t size,
                                                                          const char* name);
        [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateNormalizationLut(ResourceContext& rsrc_context);
    }

    SimulationImports SupplySimulation(loom::Graph& graph, ResourceContext& resource_context)
    {
        const CascadeParameters cascade = MakeCascadeParameters();
        const SpectrumParameters spectrum = std::bit_cast<SpectrumParameters>(ocean::SpectrumParameters{});
        const QuadtreeParamsType quadtree = std::bit_cast<QuadtreeParamsType>(ocean::CdlodSettings{});

        rhi::ResourceFuture<GraphicsResource> cascadeReply =
            CreateUniform(resource_context, std::as_bytes(std::span{ &cascade, 1 }), sizeof(cascade), "Ocean.CascadeParams");
        rhi::ResourceFuture<GraphicsResource> spectrumReply =
            CreateUniform(resource_context, std::as_bytes(std::span{ &spectrum, 1 }), sizeof(spectrum), "Ocean.SpectrumParams");
        rhi::ResourceFuture<GraphicsResource> quadtreeReply =
            CreateUniform(resource_context, std::as_bytes(std::span{ &quadtree, 1 }), sizeof(quadtree), "Ocean.QuadtreeParams");
        rhi::ResourceFuture<GraphicsResource> lutReply = CreateNormalizationLut(resource_context);

        SimulationImports imports
        {
            .CascadeParams = graph.BufferOf(CascadeParams),
            .SpectrumParams = graph.BufferOf(SpectrumParams),
            .NormalizationLut = graph.ImageOf(NormalizationLut),
            .QuadtreeParams = graph.BufferOf(QuadtreeParams),
        };

        graph.Supply(CascadeParams, std::move(cascadeReply));
        graph.Supply(SpectrumParams, std::move(spectrumReply));
        graph.Supply(NormalizationLut, std::move(lutReply), ImageUsageBits::ComputeShaderSRV);
        graph.Supply(QuadtreeParams, std::move(quadtreeReply));
        return imports;
    }

    void SetSimulationParams(loom::Graph& graph, float time_seconds, float choppiness)
    {
        ocean::HostTickRowsParams tickParams{};
        tickParams.TickParams.Time = time_seconds;
        graph.Set(ocean::OceanSimulationGraph::TickRowsParamsKey(), tickParams);

        ocean::HostColumnsResolveParams resolveParams{};
        resolveParams.ResolveParams.Choppiness = choppiness;
        graph.Set(ocean::OceanSimulationGraph::ColumnsResolveParamsKey(), resolveParams);
    }

    void ApplyFoamStep(loom::Graph& graph, const ocean::FoamStepResult& step_result)
    {
        graph.Enable(ocean::OceanSimulationGraph::FoamStepPassKey(), step_result.RunStep);

        if (step_result.RunStep)
        {
            graph.Set(ocean::OceanSimulationGraph::FoamStepParamsKey(), step_result.Step);
        }
    }

    void InitializeGraph(loom::GraphBuilder& graph)
    {
        graph.Import(BufferImportDeclaration{ .Key = CascadeParams, .ByteSize = sizeof(CascadeParameters) });
        graph.Import(BufferImportDeclaration{ .Key = SpectrumParams, .ByteSize = sizeof(SpectrumParameters) });
        graph.Import(BufferImportDeclaration{ .Key = OceanViewParams, .ByteSize = sizeof(OceanViewParameters) });
        graph.Import(BufferImportDeclaration{ .Key = OceanFrameConstants, .ByteSize = sizeof(FrameConstantsType) });
        graph.Import(BufferImportDeclaration{ .Key = AtmosphereParams, .ByteSize = sizeof(AtmosphereParametersType) });

        // The LUT size comes with the content (DonelanBannerNormLUTWidth x Height in the old code)
        const ImageExpectation lutExpectation = ImageExpectation::AnyExtent(lodestone::TextureFormat::R32Float, 1);
        graph.Import(ImportDeclaration{ .Key = NormalizationLut, .Expectation = lutExpectation });

        const ImageExpectation foamSurfaceExpectation =
            ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA8Unorm, 1);
        graph.Import(ImportDeclaration{ .Key = FoamSurfaceTexture, .Expectation = foamSurfaceExpectation });

        const ImageExpectation foamNormalExpectation =
            ImageExpectation::AnyExtent(lodestone::TextureFormat::RG8Unorm, 1);
        graph.Import(ImportDeclaration{ .Key = FoamNormalTexture, .Expectation = foamNormalExpectation });

        const ImageExpectation rgba16Expectation =
            ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA16Float, 1);
        const ImageExpectation depth32Expectation =
            ImageExpectation::AnyExtent(lodestone::TextureFormat::Depth32Float, 1);
        graph.Import(ImportDeclaration{ .Key = SeabedColorTexture, .Expectation = rgba16Expectation });
        graph.Import(ImportDeclaration{ .Key = SeabedDepthTexture, .Expectation = depth32Expectation });
        graph.Import(ImportDeclaration{ .Key = SkyDomeTexture, .Expectation = rgba16Expectation });
        graph.Import(ImportDeclaration{ .Key = TransmittanceLut, .Expectation = rgba16Expectation });
        graph.Import(ImportDeclaration{ .Key = InscatterLut, .Expectation = rgba16Expectation });

        SamplerCreateInfo oceanSampler{};
        oceanSampler.AddressU = SamplerCreateInfo::AddressMode::Repeat;
        oceanSampler.AddressV = SamplerCreateInfo::AddressMode::Repeat;
        oceanSampler.AddressW = SamplerCreateInfo::AddressMode::Repeat;
        oceanSampler.Name = "Ocean.OceanSampler";
        graph.Declare(SamplerDeclaration{ .Key = OceanSampler, .CreateInfo = oceanSampler });

        SamplerCreateInfo linearClampSampler{};
        linearClampSampler.MagFilter = ImageFilteringMode::Linear;
        linearClampSampler.MinFilter = ImageFilteringMode::Linear;
        linearClampSampler.MipFilter = ImageFilteringMode::Linear;
        linearClampSampler.AddressU = SamplerCreateInfo::AddressMode::ClampToEdge;
        linearClampSampler.AddressV = SamplerCreateInfo::AddressMode::ClampToEdge;
        linearClampSampler.AddressW = SamplerCreateInfo::AddressMode::ClampToEdge;
        linearClampSampler.Name = "Ocean.LinearClampSampler";
        graph.Declare(SamplerDeclaration{ .Key = LinearClampSampler, .CreateInfo = linearClampSampler });

        SamplerCreateInfo pointClampSampler{};
        pointClampSampler.MagFilter = ImageFilteringMode::Nearest;
        pointClampSampler.MinFilter = ImageFilteringMode::Nearest;
        pointClampSampler.MipFilter = ImageFilteringMode::Nearest;
        pointClampSampler.AddressU = SamplerCreateInfo::AddressMode::ClampToEdge;
        pointClampSampler.AddressV = SamplerCreateInfo::AddressMode::ClampToEdge;
        pointClampSampler.AddressW = SamplerCreateInfo::AddressMode::ClampToEdge;
        pointClampSampler.Name = "Ocean.PointClampSampler";
        graph.Declare(SamplerDeclaration{ .Key = PointClampSampler, .CreateInfo = pointClampSampler });

        SamplerCreateInfo skyDomeSampler{};
        skyDomeSampler.MagFilter = ImageFilteringMode::Linear;
        skyDomeSampler.MinFilter = ImageFilteringMode::Linear;
        skyDomeSampler.MipFilter = ImageFilteringMode::Linear;
        skyDomeSampler.AddressU = SamplerCreateInfo::AddressMode::Repeat;
        skyDomeSampler.AddressV = SamplerCreateInfo::AddressMode::ClampToEdge;
        skyDomeSampler.AddressW = SamplerCreateInfo::AddressMode::ClampToEdge;
        skyDomeSampler.Name = "Ocean.SkyDomeSampler";
        graph.Declare(SamplerDeclaration{ .Key = SkyDomeSampler, .CreateInfo = skyDomeSampler });
    }

    void RegisterScreen(loom::GraphBuilder& graph)
    {
        graph.Import(k_Screen);
        const loom::OutputFallback fallback = loom::OutputFallback::Clear(0.02f, 0.03f, 0.05f, 1.0f);
        graph.Output(loom::OutputDeclaration{ .Target = k_Screen, .OnSkip = fallback });
    }

    void RegisterSimulation(loom::GraphBuilder& graph,
                            ocean::OceanSimulationMipChains* mip_chains,
                            ocean::FoamMode foam_mode,
                            int32_t foam_resolution)
    {
        const ocean::OceanSimulationDeclaration declaration
        {
            .CascadeParams = CascadeParams,
            .SpectrumParams = SpectrumParams,
            .NormalizationLut = NormalizationLut,
            .ViewParams = OceanViewParams,
            .OceanSampler = OceanSampler,
            .MipChains = mip_chains,
            .IfftSize = k_IfftSize,
            .Foam = foam_mode,
            .FoamResolution = foam_resolution,
        };

        ocean::OceanSimulationGraph::Declare(graph, declaration);
    }

    // Old code: environment/OceanAtmosphere.cpp and environment/OceanEnvironment.cpp
    void RegisterEnvironment([[maybe_unused]] loom::GraphBuilder& graph)
    {
    }

    void RegisterSurface(loom::GraphBuilder& graph,
                         ocean::SurfaceMeshShaderMode mesh_shaders,
                         ocean::SurfaceWireframeMode wireframe)
    {
        graph.Import(loom::BufferImportDeclaration
        {
            .Key = QuadtreeParams,
            .ByteSize = static_cast<int64_t>(sizeof(QuadtreeParamsType)),
        });

        graph.Declare(ShaderSizedBuffer(SelectedPatches, loom::ResourceLifetime::Frame));

        const ocean::CdlodDeclaration cdlodDecl
        {
            .QuadtreeParams = QuadtreeParams,
            .SelectedPatches = SelectedPatches,
            .WaveOps = ocean::CdlodWaveOps::Auto,
            .Settings = ocean::CdlodSettings{},
        };

        ocean::QuadtreeCDLOD::DeclareSelection(graph, cdlodDecl);

        const ocean::OceanSurfaceDeclaration surfaceDecl
        {
            .ExtentTarget = k_Screen,
            .ViewParams = OceanViewParams,
            .FrameConstants = OceanFrameConstants,
            .QuadtreeParams = QuadtreeParams,
            .SelectedPatches = SelectedPatches,
            .Displacement = ocean::OceanSimulationGraph::DisplacementKey(),
            .Derivatives = ocean::OceanSimulationGraph::DerivativesKey(),
            .Whitecaps = ocean::OceanSimulationGraph::WhitecapsKey(),
            .FoamClipmap = ocean::OceanSimulationGraph::FoamClipmapKey(),
            .FoamSurface = FoamSurfaceTexture,
            .FoamNormal = FoamNormalTexture,
            .OceanSampler = OceanSampler,
            .AfterSimulation = ocean::OceanSimulationGraph::GetAnchor(),
            .AfterCdlod = ocean::QuadtreeCDLOD::GetAnchor(),
            .MeshShaders = mesh_shaders,
            .WaveOps = ocean::SurfaceWaveOpsMode::Auto,
            .Wireframe = wireframe,
        };

        ocean::OceanSurfaceGraph::Declare(graph, surfaceDecl);
    }

    void RegisterLighting(loom::GraphBuilder& graph,
                          ocean::DeferredSpecularAaMode specular_aa,
                          ocean::DeferredHiZMode hi_z,
                          ocean::TemporalTaaMode taa,
                          ocean::TemporalAutoExposureMode auto_exposure)
    {
        const bool taaEnabled = taa == ocean::TemporalTaaMode::Enabled;

        if (!taaEnabled)
        {
            const ImageExpectation rgba16Expectation =
                ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA16Float, 1);
            graph.Import(ImportDeclaration{ .Key = HistoryColorPlaceholder, .Expectation = rgba16Expectation });
        }

        const ocean::OceanDeferredDeclaration deferredDecl
        {
            .ExtentTarget = k_Screen,
            .ViewParams = OceanViewParams,
            .FrameConstants = OceanFrameConstants,
            .AtmosphereParams = AtmosphereParams,
            .GBufferNormalSigma = ocean::OceanSurfaceGraph::GBufferNormalSigmaKey(),
            .GBufferFoamSss = ocean::OceanSurfaceGraph::GBufferFoamSssKey(),
            .GBufferMotionFoam = ocean::OceanSurfaceGraph::GBufferMotionFoamKey(),
            .OceanDepth = ocean::OceanSurfaceGraph::DepthKey(),
            .SeabedColor = SeabedColorTexture,
            .SeabedDepth = SeabedDepthTexture,
            .SkyDome = SkyDomeTexture,
            .HistoryColor = taaEnabled ? ocean::OceanTemporalGraph::HdrHistoryKey() : HistoryColorPlaceholder,
            .TransmittanceLut = TransmittanceLut,
            .InscatterLut = InscatterLut,
            .SkyDomeSampler = SkyDomeSampler,
            .LinearClampSampler = LinearClampSampler,
            .PointClampSampler = PointClampSampler,
            .AtmosphereLinearSampler = LinearClampSampler,
            .AfterSurface = ocean::OceanSurfaceGraph::GetAnchor(),
            .AfterEnvironment = std::nullopt,
            .SpecularAa = specular_aa,
            .HiZ = hi_z,
            .HistoryBinding = taaEnabled ? ocean::DeferredHistoryBinding::PreviousFrame
                                         : ocean::DeferredHistoryBinding::Current,
        };

        ocean::OceanDeferredGraph::Declare(graph, deferredDecl);

        const ocean::OceanTemporalDeclaration temporalDecl
        {
            .ExtentTarget = k_Screen,
            .FrameConstants = OceanFrameConstants,
            .HdrLighting = ocean::OceanDeferredGraph::HdrLightingKey(),
            .GBufferMotionFoam = ocean::OceanSurfaceGraph::GBufferMotionFoamKey(),
            .LinearClampSampler = LinearClampSampler,
            .AfterDeferred = ocean::OceanDeferredGraph::GetAnchor(),
            .Taa = taa,
            .AutoExposure = auto_exposure,
        };

        ocean::OceanTemporalGraph::Declare(graph, temporalDecl);
    }

    // Old code: the ColorPipe composite call in OceanScene.cpp
    void RegisterComposite([[maybe_unused]] loom::GraphBuilder& graph)
    {
    }

    namespace
    {
        constexpr BufferDeclaration ShaderSizedBuffer(ResourceKey<Buffer> key, ResourceLifetime lifetime) noexcept
        {
            return BufferDeclaration
            {
                .Key = key,
                .Lifetime = lifetime,
                .Size = SizeSource::Derived(),
                .Cpu = CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = OnNoHistory::Invalid,
            };
        }

        CascadeParameters MakeCascadeParameters() noexcept
        {
            static_assert(sizeof(ocean::CascadeParameters) == sizeof(CascadeParameters));
            static_assert(offsetof(ocean::CascadeParameters, LengthScales) == offsetof(CascadeParameters, LengthScales));
            static_assert(sizeof(ocean::CascadeParameters::LengthScales) == sizeof(CascadeParameters::LengthScales));
            static_assert(offsetof(ocean::CascadeParameters, CutoffsHigh) == offsetof(CascadeParameters, CutoffsHigh));
            static_assert(sizeof(ocean::CascadeParameters::CutoffsHigh) == sizeof(CascadeParameters::CutoffsHigh));
            static_assert(offsetof(ocean::CascadeParameters, CutoffsLow) == offsetof(CascadeParameters, CutoffsLow));
            static_assert(sizeof(ocean::CascadeParameters::CutoffsLow) == sizeof(CascadeParameters::CutoffsLow));
            static_assert(offsetof(ocean::CascadeParameters, Dimensions) == offsetof(CascadeParameters, Dimensions));
            static_assert(sizeof(ocean::CascadeParameters::Dimensions) == sizeof(CascadeParameters::Dimensions));
            static_assert(offsetof(ocean::CascadeParameters, Pad0) == offsetof(CascadeParameters, Pad0));
            static_assert(sizeof(ocean::CascadeParameters::Pad0) == sizeof(CascadeParameters::Pad0));

            CascadeParameters cascadeParams{};
            const ocean::CascadeParameters legacyParams = ocean::MakeCascadeParameters(static_cast<uint32_t>(k_IfftSize));
            std::memcpy(&cascadeParams, &legacyParams, sizeof(CascadeParameters));
            return cascadeParams;
        }

        rhi::ResourceFuture<GraphicsResource> CreateUniform(ResourceContext& rsrc_context,
                                                            std::span<const std::byte> data_bytes,
                                                            size_t size,
                                                            const char* name)
        {
            const RhiBufferResourceData data
            {
                .Data = data_bytes,
                .DestinationOffset = 0u,
            };

            BufferCreateInfo bufferInfo
            {
                .Domain = ResourceDomain::CPUToGPU,
                .Flags = {},
                .ViewFormat = std::nullopt,
                .Size = size,
                .Name = name,
            };

            return rsrc_context.CreateBuffer(bufferInfo, std::span{ &data, 1 });
        }

        rhi::ResourceFuture<GraphicsResource> CreateNormalizationLut(ResourceContext& rsrc_context)
        {
            RhiImageResourceData imageData
            {
                .Data = std::as_bytes(std::span{ DonelanBannerNormLUT }),
                .Width = DonelanBannerNormLUTWidth,
                .Height = DonelanBannerNormLUTHeight,
            };

            ImageCreateInfo imageInfo
            {
                .Domain = ResourceDomain::GPUOnly,
                .Flags = {},
                .Type = ImageType::Type2D,
                .Format = CommonFormats::R32_Float,
                .Usage = ImageUsageBits::SampledImage | ImageUsageBits::ComputeShaderSRV,
                .Width = DonelanBannerNormLUTWidth,
                .Height = DonelanBannerNormLUTHeight,
                .Depth = 1u,
                .MipLevels = 1u,
                .ArrayLayers = 1u,
                .SampleCount = 1u,
                .ViewInfo = ImageViewCreateInfo{},
                .SamplerInfo = std::nullopt,
                .Name = "Ocean.NormalizationLut",
            };

            return rsrc_context.CreateImage(imageInfo, std::span{ &imageData, 1 }, ImageUsageBits::ComputeShaderSRV);
        }
    }
}
