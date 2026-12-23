#include "OceanGraph.hpp"
#include "FoamMaterial.hpp"
#include "OceanSimulation.hpp"
#include "SeaState.hpp"
#include "CdlodLoom.hpp"
#include "CommandBuffer.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "SceneDeferredLoom.hpp"
#include "WaterLoom.hpp"
#include "DisplayTarget.hpp"
#include "DonelanBannerNormLUT.hpp"
#include "AtmosphereLoom.hpp"
#include "FoamStepper.hpp"
#include "GraphBuilder.hpp"
#include "ImageDataFormats.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "OceanFft.host.hpp"
#include "OceanFrameData.hpp"
#include "OceanSettings.hpp"
#include "OceanSimulationLoom.hpp"
#include "OceanTypes.hpp"
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "RecordContext.hpp"
#include "ResourceContext.hpp"
#include "ResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "SeaStateMaskLoom.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibraryTypes.hpp"
#include "SurfaceLoom.hpp"
#include "TemporalLoom.hpp"
#include "math/MathStorage.hpp"
#include "utility/Delegate.hpp"
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ocean_loom
{
    using namespace loom;

    namespace
    {
        namespace host = ocean_fft_shaders;
        constexpr host::CookProfile Profile = host::CookProfile::Spirv;
        using CascadeParameters = host::CascadeParameters<Profile, lodestone::LayoutRule::Std140>;
        using SpectrumParameters = host::SpectrumParameters<Profile, lodestone::LayoutRule::Std140>;
        using OceanViewParameters = ocean::HostViewParameters;
        using FrameConstantsType = host::FrameConstants<Profile, lodestone::LayoutRule::Std140>;
        using AtmosphereParametersType = ocean::HostHillaireAtmosphereParams;
        using OceanCdlodPatchType = host::OceanCdlodPatch<Profile, lodestone::LayoutRule::Std430>;

        constexpr ResourceKey<Buffer> CascadeParams{ "Ocean.CascadeParams" };
        constexpr ResourceKey<Buffer> SpectrumParams{ "Ocean.SpectrumParams" };
        constexpr ResourceKey<Buffer> OceanViewParams{ "Ocean.OceanViewParams" };
        constexpr ResourceKey<Buffer> OceanFrameConstants{ "Ocean.FrameConstants" };
        constexpr ResourceKey<Buffer> AtmosphereParams{ "Ocean.AtmosphereParams" };
        constexpr ResourceKey<Buffer> ManualExposureEv{ "Ocean.ManualExposureEv" };
        constexpr ResourceKey<Image> NormalizationLut{ "Ocean.NormalizationLut" };
        constexpr ResourceKey<Image> FoamSurfaceTexture{ "Ocean.FoamSurface" };
        constexpr ResourceKey<Image> FoamNormalTexture{ "Ocean.FoamNormal" };
        constexpr ResourceKey<Image> SkyDomeTexture{ "Ocean.SkyDome" };
        constexpr ResourceKey<Image> HistoryColorPlaceholder{ "Ocean.HistoryColor" };
        constexpr ResourceKey<Image> UiPlaceholder{ "Ocean.UiPlaceholder" };
        constexpr ResourceKey<Image> BloomPlaceholder{ "Ocean.BloomPlaceholder" };
        constexpr ResourceKey<Sampler> OceanSampler{ "Ocean.OceanSampler" };
        constexpr ResourceKey<Sampler> LinearClampSampler{ "Ocean.LinearClampSampler" };
        constexpr ResourceKey<Sampler> PointClampSampler{ "Ocean.PointClampSampler" };
        constexpr ResourceKey<Sampler> SkyDomeSampler{ "Ocean.SkyDomeSampler" };

        constexpr ResourceKey<Buffer> QuadtreeParams{ "Ocean.QuadtreeParams" };
        constexpr ResourceKey<Buffer> SelectedPatches{ "Ocean.SelectedPatches" };

        constexpr SequenceKey CompositeSequence{ "Ocean.Composite.Sequence" };
        constexpr PassKey ManualExposurePass{ "Ocean.ManualExposure" };
        constexpr PassKey CompositePass{ "Ocean.Composite" };
        constexpr AnchorKey CompositeDone{ "Ocean.Composite.Done" };
        constexpr ParamsKey<HostCompositeParams> CompositeParams{ "Ocean.Composite.Params" };

        constexpr int32_t k_IfftSize = 512;
        constexpr int32_t k_PatchGridQuads = 64;

        [[nodiscard]] CascadeParameters MakeCascadeParameters() noexcept;
        [[nodiscard]] std::string_view TonemapperTypeName(color::TonemapperKind kind) noexcept;
        [[nodiscard]] std::string_view EncodingCaseName(color::DisplayEncoding encoding) noexcept;
        [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateUniform(ResourceContext& rsrc_context,
                                                                          std::span<const std::byte> data_bytes,
                                                                          size_t size,
                                                                          const char* name);
        [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateGpuBuffer(ResourceContext& rsrc_context,
                                                                            std::span<const std::byte> data_bytes,
                                                                            BufferUsageBits usage,
                                                                            const char* name);
        [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateNormalizationLut(ResourceContext& rsrc_context);
        [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateSolidImage2D(ResourceContext& rsrc_context,
                                                                               ImageFormat format,
                                                                               std::span<const std::byte> texel_bytes,
                                                                               ImageUsageBits usage_after_upload,
                                                                               const char* name);
        void DestroyIfValid(ResourceContext& rsrc_context, GraphicsResource& resource);
        // A buffer that the CPU writes with Graph::Write
        [[nodiscard]] BufferDeclaration HostWrittenBuffer(ResourceKey<Buffer> key, size_t byte_size) noexcept;
    }

    GraphImports::GraphImports() noexcept = default;
    GraphImports::~GraphImports() = default;
    GraphImports::GraphImports(GraphImports&&) noexcept = default;
    GraphImports& GraphImports::operator=(GraphImports&&) noexcept = default;

    GraphImports SupplyGraphImports(loom::Graph& graph,
                                    ResourceContext& resource_context,
                                    const std::filesystem::path& asset_folder)
    {
        GraphImports imports{};

        const CascadeParameters cascade = MakeCascadeParameters();
        const SpectrumParameters spectrum = std::bit_cast<SpectrumParameters>(ocean::SpectrumParameters{});
        const AtmosphereParametersType atmosphere = ocean::BuildHillaireAtmosphereParams(ocean::AtmosphereSettings{});
        const OceanViewParameters initialView{};
        const FrameConstantsType initialFrame{};
        const HostQuadtreeParams initialQuadtree =
            BuildQuadtreeParams(initialView, math::Float3{ 0.0f, 30.0f, 0.0f }, ocean::CdlodSettings{});

        rhi::ResourceFuture<GraphicsResource> cascadeFuture =
            CreateUniform(resource_context, std::as_bytes(std::span{ &cascade, 1 }), sizeof(cascade), "Ocean.CascadeParams");
        rhi::ResourceFuture<GraphicsResource> lutFuture = CreateNormalizationLut(resource_context);

        graph.Supply(CascadeParams, std::move(cascadeFuture));
        graph.Supply(NormalizationLut, std::move(lutFuture), ImageUsageBits::ComputeShaderSRV);

        graph.Write(SpectrumParams, std::as_bytes(std::span{ &spectrum, 1 }));
        graph.Write(AtmosphereParams, std::as_bytes(std::span{ &atmosphere, 1 }));
        graph.Write(OceanViewParams, std::as_bytes(std::span{ &initialView, 1 }));
        graph.Write(OceanFrameConstants, std::as_bytes(std::span{ &initialFrame, 1 }));
        graph.Write(QuadtreeParams, std::as_bytes(std::span{ &initialQuadtree, 1 }));

        if (graph.Compiled().IsChosen(ocean::OceanSurfaceGraph::PathListKey(), ocean::OceanSurfaceGraph::VertexPathKey()))
        {
            constexpr int32_t vertexSide = k_PatchGridQuads + 1;
            std::vector<ocean::OceanPatchVertex> vertices;
            vertices.reserve(static_cast<size_t>(vertexSide * vertexSide));

            for (int32_t row = 0; row < vertexSide; ++row)
            {
                for (int32_t col = 0; col < vertexSide; ++col)
                {
                    vertices.push_back(ocean::OceanPatchVertex
                    {
                        static_cast<float>(col) / static_cast<float>(k_PatchGridQuads),
                        static_cast<float>(row) / static_cast<float>(k_PatchGridQuads),
                    });
                }
            }

            std::vector<uint32_t> indices;
            indices.reserve(static_cast<size_t>(k_PatchGridQuads * k_PatchGridQuads * 6));

            for (int32_t row = 0; row < k_PatchGridQuads; ++row)
            {
                for (int32_t col = 0; col < k_PatchGridQuads; ++col)
                {
                    const uint32_t i0 = static_cast<uint32_t>(row * vertexSide + col);
                    const uint32_t i1 = i0 + 1u;
                    const uint32_t i2 = i0 + static_cast<uint32_t>(vertexSide);
                    const uint32_t i3 = i2 + 1u;
                    indices.push_back(i0);
                    indices.push_back(i2);
                    indices.push_back(i1);
                    indices.push_back(i1);
                    indices.push_back(i2);
                    indices.push_back(i3);
                }
            }

            rhi::ResourceFuture<GraphicsResource> vbFuture =
                CreateGpuBuffer(resource_context,
                                std::as_bytes(std::span{ vertices }),
                                BufferUsageBits::VertexShaderSRV,
                                "Ocean.PatchVertices");
            rhi::ResourceFuture<GraphicsResource> ibFuture =
                CreateGpuBuffer(resource_context,
                                std::as_bytes(std::span{ indices }),
                                BufferUsageBits::IndexInput,
                                "Ocean.PatchIndices");

            graph.Supply(ocean::OceanSurfaceGraph::PatchVerticesKey(), std::move(vbFuture));
            graph.Supply(ocean::OceanSurfaceGraph::PatchIndicesKey(), std::move(ibFuture));
        }

        if (graph.Compiled().ResourceIndexOf(ocean::OceanTemporalGraph::ExposureStateKey().ToRef()) >= 0)
        {
            const std::array<float, 4> zeroState{ 0.0f, 0.0f, 0.0f, 0.0f };
            rhi::ResourceFuture<GraphicsResource> stateFuture =
                CreateGpuBuffer(resource_context,
                                std::as_bytes(std::span{ zeroState }),
                                BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource,
                                "Ocean.Temporal.ExposureState");
            graph.Supply(ocean::OceanTemporalGraph::ExposureStateKey(), std::move(stateFuture));
        }

        if (graph.Compiled().ResourceIndexOf(ManualExposureEv.ToRef()) >= 0)
        {
            const float manualEv = 0.0f;
            rhi::ResourceFuture<GraphicsResource> exposureFuture =
                CreateGpuBuffer(resource_context,
                                std::as_bytes(std::span{ &manualEv, 1 }),
                                BufferUsageBits::FragmentShaderSRV,
                                "Ocean.ManualExposureEv");
            graph.Supply(ManualExposureEv, std::move(exposureFuture));
        }

        std::expected<std::unique_ptr<ocean::FoamMaterial>, std::string> foamMaterial =
            ocean::FoamMaterial::Load(resource_context, asset_folder, "Foam002");

        if (foamMaterial.has_value())
        {
            imports.FoamMaterial = std::move(*foamMaterial);
            imports.FoamTint = imports.FoamMaterial->Tint();
            graph.Supply(FoamSurfaceTexture,
                         resource_context.ReferenceResource(imports.FoamMaterial->Surface()),
                         ImageUsageBits::FragmentShaderSRV);
            graph.Supply(FoamNormalTexture,
                         resource_context.ReferenceResource(imports.FoamMaterial->Normal()),
                         ImageUsageBits::FragmentShaderSRV);
        }
        else
        {
            const std::array<uint8_t, 4> whiteSurface{ 255u, 128u, 180u, 255u };
            const std::array<uint8_t, 2> flatNormal{ 128u, 128u };
            rhi::ResourceFuture<GraphicsResource> surfFuture =
                CreateSolidImage2D(resource_context,
                                   CommonFormats::RGBA8_UNorm,
                                   std::as_bytes(std::span{ whiteSurface }),
                                   ImageUsageBits::FragmentShaderSRV,
                                   "Ocean.FallbackFoamSurface");
            rhi::ResourceFuture<GraphicsResource> normFuture =
                CreateSolidImage2D(resource_context,
                                   CommonFormats::RG8_UNorm,
                                   std::as_bytes(std::span{ flatNormal }),
                                   ImageUsageBits::FragmentShaderSRV,
                                   "Ocean.FallbackFoamNormal");

            graph.Supply(FoamSurfaceTexture, std::move(surfFuture), ImageUsageBits::FragmentShaderSRV);
            graph.Supply(FoamNormalTexture, std::move(normFuture), ImageUsageBits::FragmentShaderSRV);
        }

        const std::array<uint16_t, 4> zeroRgba16{ 0u, 0u, 0u, 0u };
        const std::array<uint8_t, 4> transparentRgba8{ 0u, 0u, 0u, 0u };

        rhi::ResourceFuture<GraphicsResource> skyDomeFuture =
            CreateSolidImage2D(resource_context,
                               CommonFormats::RGBA16_Float,
                               std::as_bytes(std::span{ zeroRgba16 }),
                               ImageUsageBits::ComputeShaderSRV,
                               "Ocean.SkyDome");
        rhi::ResourceFuture<GraphicsResource> uiFuture =
            CreateSolidImage2D(resource_context,
                               CommonFormats::RGBA8_UNorm,
                               std::as_bytes(std::span{ transparentRgba8 }),
                               ImageUsageBits::FragmentShaderSRV,
                               "Ocean.UiPlaceholder");
        rhi::ResourceFuture<GraphicsResource> bloomFuture =
            CreateSolidImage2D(resource_context,
                               CommonFormats::RGBA16_Float,
                               std::as_bytes(std::span{ zeroRgba16 }),
                               ImageUsageBits::FragmentShaderSRV,
                               "Ocean.BloomPlaceholder");

        graph.Supply(SkyDomeTexture, std::move(skyDomeFuture), ImageUsageBits::ComputeShaderSRV);
        graph.Supply(UiPlaceholder, std::move(uiFuture), ImageUsageBits::FragmentShaderSRV);
        graph.Supply(BloomPlaceholder, std::move(bloomFuture), ImageUsageBits::FragmentShaderSRV);

        if (graph.Compiled().ResourceIndexOf(HistoryColorPlaceholder.ToRef()) >= 0)
        {
            rhi::ResourceFuture<GraphicsResource> historyFuture =
                CreateSolidImage2D(resource_context,
                                   CommonFormats::RGBA16_Float,
                                   std::as_bytes(std::span{ zeroRgba16 }),
                                   ImageUsageBits::ComputeShaderSRV,
                                   "Ocean.HistoryColorPlaceholder");
            graph.Supply(HistoryColorPlaceholder, std::move(historyFuture), ImageUsageBits::ComputeShaderSRV);
        }

        return imports;
    }

    void ReclaimGraphImports(const loom::Graph& graph, GraphImports& imports) noexcept
    {
        imports.CascadeParams = graph.BufferOf(CascadeParams);
        imports.ExposureState = graph.BufferOf(ocean::OceanTemporalGraph::ExposureStateKey());
        imports.ManualExposureEv = graph.BufferOf(ManualExposureEv);
        imports.PatchVertices = graph.BufferOf(ocean::OceanSurfaceGraph::PatchVerticesKey());
        imports.PatchIndices = graph.BufferOf(ocean::OceanSurfaceGraph::PatchIndicesKey());
        imports.NormalizationLut = graph.ImageOf(NormalizationLut);
        imports.SkyDome = graph.ImageOf(SkyDomeTexture);
        imports.UiPlaceholder = graph.ImageOf(UiPlaceholder);
        imports.BloomPlaceholder = graph.ImageOf(BloomPlaceholder);
        imports.HistoryColorPlaceholder = graph.ImageOf(HistoryColorPlaceholder);

        // with a foam material, these two keys name the material's images, and the material frees them
        if (!imports.FoamMaterial)
        {
            imports.FallbackFoamSurface = graph.ImageOf(FoamSurfaceTexture);
            imports.FallbackFoamNormal = graph.ImageOf(FoamNormalTexture);
        }
    }

    void DestroyGraphImports(ResourceContext& resource_context, GraphImports& imports)
    {
        imports.FoamMaterial.reset();

        DestroyIfValid(resource_context, imports.CascadeParams);
        DestroyIfValid(resource_context, imports.ExposureState);
        DestroyIfValid(resource_context, imports.ManualExposureEv);
        DestroyIfValid(resource_context, imports.PatchVertices);
        DestroyIfValid(resource_context, imports.PatchIndices);
        DestroyIfValid(resource_context, imports.NormalizationLut);
        DestroyIfValid(resource_context, imports.FallbackFoamSurface);
        DestroyIfValid(resource_context, imports.FallbackFoamNormal);
        DestroyIfValid(resource_context, imports.SkyDome);
        DestroyIfValid(resource_context, imports.UiPlaceholder);
        DestroyIfValid(resource_context, imports.BloomPlaceholder);
        DestroyIfValid(resource_context, imports.HistoryColorPlaceholder);
    }

    void UpdateFrameUniforms(loom::Graph& graph,
                             const ocean::HostViewParameters& view_params,
                             const ocean::HostFrameConstants& frame_constants,
                             const HostQuadtreeParams& quadtree_params)
    {
        graph.Write(OceanViewParams, std::as_bytes(std::span{ &view_params, 1 }));
        graph.Write(OceanFrameConstants, std::as_bytes(std::span{ &frame_constants, 1 }));
        graph.Write(QuadtreeParams, std::as_bytes(std::span{ &quadtree_params, 1 }));
    }

    void UpdateSpectrumParams(loom::Graph& graph, const ocean::SeaSettings& sea_settings)
    {
        const ocean::SeaStateResult resolved = ocean::ApplySeaState(sea_settings.State, sea_settings.SpectrumBase);
        const SpectrumParameters hostSpectrum = std::bit_cast<SpectrumParameters>(resolved.Spectrum);
        graph.Write(SpectrumParams, std::as_bytes(std::span{ &hostSpectrum, 1 }));
    }

    void UpdateAtmosphereParams(loom::Graph& graph, const ocean::AtmosphereSettings& atmosphere_settings)
    {
        const AtmosphereParametersType hostAtmo = ocean::BuildHillaireAtmosphereParams(atmosphere_settings);
        graph.Write(AtmosphereParams, std::as_bytes(std::span{ &hostAtmo, 1 }));
    }

    HostQuadtreeParams BuildQuadtreeParams(const ocean::HostViewParameters& view_params,
                                           const math::Float3& camera_position,
                                           const ocean::CdlodSettings& settings) noexcept
    {
        const float snapStep = settings.WorldExtent / static_cast<float>(settings.BaseGridCount);
        const float rootCenterX = std::round(camera_position.x / snapStep) * snapStep;
        const float rootCenterZ = std::round(camera_position.z / snapStep) * snapStep;

        HostQuadtreeParams params{};

        for (int32_t plane = 0; plane < 6; ++plane)
        {
            params.FrustumPlanes[plane] = view_params.FrustumPlanes[plane];
        }

        params.CameraPosition = camera_position;
        params.WorldExtent = settings.WorldExtent;
        params.RootCenter = math::Float2{ rootCenterX, rootCenterZ };
        params.MaxWaveHeight = settings.MaxWaveHeight;
        params.MorphStartRatio = settings.MorphStartRatio;
        params.MaxLevel = settings.MaxLevel;
        params.BaseGridCount = settings.BaseGridCount;
        params.LodDistanceScale = settings.LodDistanceScale;
        params.MaxNodes = settings.MaxNodes;
        params.MaxSelectedPatches = settings.MaxSelectedPatches;
        params.PlanetRadius = settings.PlanetRadius;
        params.InvPlanetRadius = (settings.PlanetRadius > 0.0f) ? (1.0f / settings.PlanetRadius) : 0.0f;
        params.Pad = 0u;
        return params;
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
        graph.Enable(ocean::OceanSimulationGraph::FoamStepPassKey(), true);

        if (step_result.RunStep)
        {
            graph.Set(ocean::OceanSimulationGraph::FoamStepParamsKey(), step_result.Step);
            return;
        }

        ocean::HostFoamStepParams holdParams = step_result.Step;
        holdParams.StepParams.PreviousOrigins = step_result.Step.StepParams.WindowOrigins;
        holdParams.StepParams.DecayFactor = 1.0f;
        holdParams.StepParams.ProductionStep = 0.0f;
        holdParams.StepParams.SubsurfaceParameters = math::Float4{ 1.0f, 0.0f, 0.0f, 0.0f };
        graph.Set(ocean::OceanSimulationGraph::FoamStepParamsKey(), holdParams);
    }

    loom::ParamsKey<HostCompositeParams> CompositeParamsKey() noexcept
    {
        return CompositeParams;
    }

    loom::AnchorKey CompositeDoneAnchor() noexcept
    {
        return CompositeDone;
    }

    loom::PassKey ManualExposurePassKey() noexcept
    {
        return ManualExposurePass;
    }

    void InitializeGraph(loom::GraphBuilder& graph)
    {
        graph.Import(BufferImportDeclaration{ .Key = CascadeParams, .ByteSize = sizeof(CascadeParameters) });
        graph.Declare(HostWrittenBuffer(SpectrumParams, sizeof(SpectrumParameters)));
        graph.Declare(HostWrittenBuffer(OceanViewParams, sizeof(OceanViewParameters)));
        graph.Declare(HostWrittenBuffer(OceanFrameConstants, sizeof(FrameConstantsType)));
        graph.Declare(HostWrittenBuffer(AtmosphereParams, sizeof(AtmosphereParametersType)));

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
        graph.Import(ImportDeclaration{ .Key = SkyDomeTexture, .Expectation = rgba16Expectation });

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
            .FrameParams = OceanFrameConstants,
            .SeaStateMask = ocean::OceanSeaStateMaskGraph::MaskKey(),
            .AfterSeaStateMask = ocean::OceanSeaStateMaskGraph::GetAnchor(),
            .OceanSampler = OceanSampler,
            .MipChains = mip_chains,
            .IfftSize = k_IfftSize,
            .Foam = foam_mode,
            .FoamResolution = foam_resolution,
        };

        ocean::OceanSimulationGraph::Declare(graph, declaration);
    }

    void RegisterEnvironment(loom::GraphBuilder& graph, ocean::AtmosphereMode mode)
    {
        const ocean::OceanAtmosphereDeclaration declaration
        {
            .AtmosphereParams = AtmosphereParams,
            .LinearClampSampler = LinearClampSampler,
            .SkyViewSampler = SkyDomeSampler,
            .Mode = mode,
        };

        ocean::OceanAtmosphereGraph::Declare(graph, declaration);
    }

    void RegisterSurface(loom::GraphBuilder& graph,
                         pyramid::LoomMipChain* sea_state_mask_mips,
                         ocean::SurfaceMeshShaderMode mesh_shaders,
                         ocean::SurfaceWireframeMode wireframe)
    {
        graph.Declare(HostWrittenBuffer(QuadtreeParams, sizeof(HostQuadtreeParams)));

        const ocean::CdlodSettings cdlodSettings{};
        const int64_t selectedPatchesBytes =
            static_cast<int64_t>(cdlodSettings.MaxSelectedPatches) * static_cast<int64_t>(sizeof(OceanCdlodPatchType));

        graph.Declare(loom::BufferDeclaration
        {
            .Key = SelectedPatches,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(selectedPatchesBytes),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        const ocean::CdlodDeclaration cdlodDecl
        {
            .QuadtreeParams = QuadtreeParams,
            .SelectedPatches = SelectedPatches,
            .WaveOps = ocean::CdlodWaveOps::Auto,
            .Settings = cdlodSettings,
        };

        ocean::QuadtreeCDLOD::DeclareSelection(graph, cdlodDecl);
        ocean::OceanSeaStateMaskGraph::Declare(graph, sea_state_mask_mips);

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
            .SeaStateMask = ocean::OceanSeaStateMaskGraph::MaskKey(),
            .OceanSampler = OceanSampler,
            .SceneDepth = scene::SceneDeferredGraph::DepthKey(),
            .SceneMotion = scene::SceneDeferredGraph::MotionKey(),
            .AfterOpaque = scene::SceneDeferredGraph::OpaqueLitAnchor(),
            .AfterSimulation = ocean::OceanSimulationGraph::GetAnchor(),
            .AfterCdlod = ocean::QuadtreeCDLOD::GetAnchor(),
            .AfterSeaStateMask = ocean::OceanSeaStateMaskGraph::GetAnchor(),
            .MeshShaders = mesh_shaders,
            .WaveOps = ocean::SurfaceWaveOpsMode::Auto,
            .Wireframe = wireframe,
        };

        ocean::OceanSurfaceGraph::Declare(graph, surfaceDecl);
    }

    void RegisterLighting(loom::GraphBuilder& graph,
                          ocean::DeferredSpecularAaMode specular_aa,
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

        // The shared opaque scene. OceanFft has no opaque producer yet, so the GBuffer stays clear: every pixel is sky.
        scene::SceneDeferredGraph::DeclareGBuffer(graph, scene::SceneGBufferDeclaration{ .ExtentTarget = k_Screen });

        const scene::SceneLightingDeclaration sceneLightingDecl
        {
            .ExtentTarget = k_Screen,
            .AtmosphereParams = AtmosphereParams,
            .TransmittanceLut = ocean::OceanAtmosphereGraph::TransmittanceLutKey(),
            .SkyViewLut = ocean::OceanAtmosphereGraph::SkyViewLutKey(),
            .AerialPerspectiveLut = ocean::OceanAtmosphereGraph::AerialPerspectiveLutKey(),
            .AtmosphereLighting = ocean::OceanAtmosphereGraph::AtmosphereLightingKey(),
            .SkyViewSampler = SkyDomeSampler,
            .LinearSampler = LinearClampSampler,
            .AfterEnvironment = ocean::OceanAtmosphereGraph::GetAnchor(),
            .AfterProducers = {},
        };

        scene::SceneDeferredGraph::DeclareLighting(graph, sceneLightingDecl);

        const ocean::OceanWaterDeclaration waterDecl
        {
            .ExtentTarget = k_Screen,
            .ViewParams = OceanViewParams,
            .FrameConstants = OceanFrameConstants,
            .AtmosphereParams = AtmosphereParams,
            .GBufferNormalSigma = ocean::OceanSurfaceGraph::GBufferNormalSigmaKey(),
            .GBufferFoamSss = ocean::OceanSurfaceGraph::GBufferFoamSssKey(),
            .GBufferMotionFoam = ocean::OceanSurfaceGraph::GBufferMotionFoamKey(),
            .SceneDepth = scene::SceneDeferredGraph::DepthKey(),
            .OpaqueDepth = scene::SceneDeferredGraph::OpaqueDepthKey(),
            .OpaqueColor = scene::SceneDeferredGraph::SceneColorKey(),
            .SkyDome = SkyDomeTexture,
            .HistoryColor = taaEnabled ? ocean::OceanTemporalGraph::HdrHistoryKey() : HistoryColorPlaceholder,
            .SkyViewLut = ocean::OceanAtmosphereGraph::SkyViewLutKey(),
            .AerialPerspectiveLut = ocean::OceanAtmosphereGraph::AerialPerspectiveLutKey(),
            .AtmosphereLighting = ocean::OceanAtmosphereGraph::AtmosphereLightingKey(),
            .SkyDomeSampler = SkyDomeSampler,
            .LinearClampSampler = LinearClampSampler,
            .PointClampSampler = PointClampSampler,
            .AtmosphereLinearSampler = LinearClampSampler,
            .AfterSurface = ocean::OceanSurfaceGraph::GetAnchor(),
            .AfterEnvironment = ocean::OceanAtmosphereGraph::GetAnchor(),
            .SpecularAa = specular_aa,
            .HistoryBinding = taaEnabled ? ocean::DeferredHistoryBinding::PreviousFrame
                                         : ocean::DeferredHistoryBinding::Current,
        };

        ocean::OceanWaterGraph::Declare(graph, waterDecl);

        const ocean::OceanTemporalDeclaration temporalDecl
        {
            .ExtentTarget = k_Screen,
            .HdrLighting = ocean::OceanWaterGraph::HdrLightingKey(),
            .SceneMotion = scene::SceneDeferredGraph::MotionKey(),
            .LinearClampSampler = LinearClampSampler,
            .AfterDeferred = ocean::OceanWaterGraph::GetAnchor(),
            .Taa = taa,
            .AutoExposure = auto_exposure,
        };

        if (auto_exposure == ocean::TemporalAutoExposureMode::Enabled)
        {
            graph.Import(BufferImportDeclaration
            {
                .Key = ocean::OceanTemporalGraph::ExposureStateKey(),
                .ByteSize = static_cast<int64_t>(sizeof(float) * 4u),
            });
        }

        ocean::OceanTemporalGraph::Declare(graph, temporalDecl);
    }

    void RegisterComposite(loom::GraphBuilder& graph,
                           ocean::TemporalTaaMode taa,
                           ocean::TemporalAutoExposureMode auto_exposure,
                           Delegate<void(loom::RecordContext&)> manual_exposure_record,
                           color::TonemapperKind tonemapper,
                           color::DisplayEncoding encoding)
    {
        const ImageExpectation uiExpectation =
            ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA8Unorm, 1);
        const ImageExpectation bloomExpectation =
            ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA16Float, 1);
        graph.Import(ImportDeclaration{ .Key = UiPlaceholder, .Expectation = uiExpectation });
        graph.Import(ImportDeclaration{ .Key = BloomPlaceholder, .Expectation = bloomExpectation });

        if (auto_exposure != ocean::TemporalAutoExposureMode::Enabled)
        {
            graph.Import(BufferImportDeclaration{ .Key = ManualExposureEv, .ByteSize = sizeof(float) });
        }

        const auto compositeSequence = [taa, auto_exposure, manual_exposure_record, tonemapper, encoding](loom::SequenceBuilder& sequence)
        {
            sequence.After(ocean::OceanTemporalGraph::GetAnchor());

            if (auto_exposure == ocean::TemporalAutoExposureMode::Enabled && !manual_exposure_record.Empty())
            {
                const auto manualExposureRecord = [manual_exposure_record](loom::RecordBuilder& pass)
                {
                    pass.Uses(ocean::OceanTemporalGraph::CompositeExposureEvKey(),
                              loom::ResourceAccess::Write,
                              loom::BufferUse::TransferDestination);
                    pass.Record(manual_exposure_record);
                };

                sequence.AddRecord(ManualExposurePass,
                                   loom::RunPolicy::EveryFrame,
                                   loom::QueueAffinity::Graphics,
                                   manualExposureRecord);
            }

            const auto compositeDraw = [taa, auto_exposure, tonemapper, encoding](loom::DrawBuilder& pass)
            {
                namespace entryPoint = host::ColorComposite::ColorCompositeFS;
                const ResourceKey<Image> sceneKey =
                    (taa == ocean::TemporalTaaMode::Enabled)
                        ? ocean::OceanTemporalGraph::HdrResolvedKey()
                        : ocean::OceanWaterGraph::HdrLightingKey();
                const ResourceKey<Buffer> exposureKey =
                    (auto_exposure == ocean::TemporalAutoExposureMode::Enabled)
                        ? ocean::OceanTemporalGraph::CompositeExposureEvKey()
                        : ManualExposureEv;

                pass.Shaders("ColorComposite", "ColorCompositeVS", "ColorCompositeFS");
                pass.Pin("TONEMAPPER", loom::AxisValue::Interface(TonemapperTypeName(tonemapper)));
                pass.Pin("ENCODE", loom::AxisValue::EnumCase(EncodingCaseName(encoding)));
                pass.Bind(entryPoint::SceneTarget, sceneKey);
                pass.Bind(entryPoint::UiTarget, UiPlaceholder);
                pass.Bind(entryPoint::BloomTarget, BloomPlaceholder);
                pass.Bind(entryPoint::BloomSampler, LinearClampSampler);
                pass.Bind(entryPoint::ExposureEv, exposureKey);
                pass.Params(CompositeParams);
                pass.Color(0,
                           k_Screen,
                           loom::ColorLoad::DontCare(),
                           loom::AttachmentStore::Store,
                           loom::BlendMode::Opaque);
                pass.Raster(loom::RasterState
                {
                    .Topology = loom::PrimitiveTopology::TriangleList,
                    .Polygon = loom::PolygonMode::Fill,
                    .Cull = loom::CullMode::None,
                    .Front = loom::FrontFace::CounterClockwise,
                });
                pass.Draw(3, 1, 0, 0);
            };

            sequence.AddDraw(CompositePass,
                             loom::RunPolicy::EveryFrame,
                             loom::QueueAffinity::Graphics,
                             compositeDraw);
            sequence.ExposeAnchor(CompositeDone);
        };

        graph.AddSequence(CompositeSequence, compositeSequence);
    }

    namespace
    {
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

        std::string_view TonemapperTypeName(color::TonemapperKind kind) noexcept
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

        std::string_view EncodingCaseName(color::DisplayEncoding encoding) noexcept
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

        BufferDeclaration HostWrittenBuffer(ResourceKey<Buffer> key, size_t byte_size) noexcept
        {
            return BufferDeclaration
            {
                .Key = key,
                .Lifetime = ResourceLifetime::Persistent,
                .Size = SizeSource::Bytes(static_cast<int64_t>(byte_size)),
                .Cpu = CpuAccess::Upload,
                .HistoryDepth = 0,
                .NoHistoryAction = OnNoHistory::Invalid,
            };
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
                .Usage = BufferUsageBits::ComputeShaderUBO
                       | BufferUsageBits::VertexShaderUBO
                       | BufferUsageBits::TaskShaderUBO
                       | BufferUsageBits::MeshShaderUBO
                       | BufferUsageBits::FragmentShaderUBO,
                .Size = size,
                .Name = name,
            };

            return rsrc_context.CreateBuffer(bufferInfo, std::span{ &data, 1 });
        }

        rhi::ResourceFuture<GraphicsResource> CreateGpuBuffer(ResourceContext& rsrc_context,
                                                              std::span<const std::byte> data_bytes,
                                                              BufferUsageBits usage,
                                                              const char* name)
        {
            const RhiBufferResourceData data
            {
                .Data = data_bytes,
                .DestinationOffset = 0u,
            };

            BufferCreateInfo bufferInfo
            {
                .Domain = ResourceDomain::GPUOnly,
                .Flags = {},
                .ViewFormat = std::nullopt,
                .Usage = usage,
                .Size = data_bytes.size(),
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

        rhi::ResourceFuture<GraphicsResource> CreateSolidImage2D(ResourceContext& rsrc_context,
                                                                 ImageFormat format,
                                                                 std::span<const std::byte> texel_bytes,
                                                                 ImageUsageBits usage_after_upload,
                                                                 const char* name)
        {
            RhiImageResourceData imageData
            {
                .Data = texel_bytes,
                .Width = 1u,
                .Height = 1u,
                .Depth = 1u,
            };

            ImageCreateInfo imageInfo
            {
                .Domain = ResourceDomain::GPUOnly,
                .Flags = {},
                .Type = ImageType::Type2D,
                .Format = format,
                .Usage = ImageUsageBits::SampledImage | ImageUsageBits::TransferSource | usage_after_upload,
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

            return rsrc_context.CreateImage(imageInfo, std::span{ &imageData, 1 }, usage_after_upload);
        }

        void DestroyIfValid(ResourceContext& rsrc_context, GraphicsResource& resource)
        {
            if (static_cast<bool>(resource))
            {
                (void)rsrc_context.DestroyResource(resource);
                resource = GraphicsResource::Null();
            }
        }
    }
}
