#include "OceanGraph.hpp"
#include "../foam/FoamMaterial.hpp"
#include "../simulation/OceanSimulation.hpp"
#include "../simulation/SeaState.hpp"
#include "CdlodLoom.hpp"
#include "CommandBuffer.hpp"
#include "CompiledGraph.hpp"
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
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "RecordContext.hpp"
#include "ResourceContext.hpp"
#include "ResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibraryTypes.hpp"
#include "TemporalLoom.hpp"
#include "utility/Delegate.hpp"
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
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
        using OceanViewParameters = host::OceanViewParameters<Profile, lodestone::LayoutRule::Std140>;
        using FrameConstantsType = host::FrameConstants<Profile, lodestone::LayoutRule::Std140>;
        using AtmosphereParametersType = host::AtmosphereParameters<Profile, lodestone::LayoutRule::Std140>;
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
        constexpr ResourceKey<Image> SeabedColorTexture{ "Ocean.SeabedColor" };
        constexpr ResourceKey<Image> SeabedDepthTexture{ "Ocean.SeabedDepth" };
        constexpr ResourceKey<Image> SkyDomeTexture{ "Ocean.SkyDome" };
        constexpr ResourceKey<Image> HistoryColorPlaceholder{ "Ocean.HistoryColor" };
        constexpr ResourceKey<Image> TransmittanceLut{ "Ocean.TransmittanceLut" };
        constexpr ResourceKey<Image> InscatterLut{ "Ocean.InscatterLut" };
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
        constexpr int64_t k_ResourceTimeoutNs = 5'000'000'000;

        [[nodiscard]] CascadeParameters MakeCascadeParameters() noexcept;
        [[nodiscard]] std::string_view TonemapperTypeName(color::TonemapperKind kind) noexcept;
        [[nodiscard]] std::string_view EncodingCaseName(color::DisplayEncoding encoding) noexcept;
        [[nodiscard]] GraphicsResource WaitForFuture(ResourceContext& rsrc_context,
                                                     const rhi::ResourceFuture<GraphicsResource>& future);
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
        [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateSolidImage3D(ResourceContext& rsrc_context,
                                                                               ImageFormat format,
                                                                               std::span<const std::byte> texel_bytes,
                                                                               ImageUsageBits usage_after_upload,
                                                                               const char* name);
        void DestroyIfValid(ResourceContext& rsrc_context, GraphicsResource& resource);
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
        const AtmosphereParametersType atmosphere{};
        const OceanViewParameters initialView{};
        const FrameConstantsType initialFrame{};
        const HostQuadtreeParams initialQuadtree =
            BuildQuadtreeParams(initialView, math::Float3{ 0.0f, 30.0f, 0.0f }, ocean::CdlodSettings{});

        rhi::ResourceFuture<GraphicsResource> cascadeFuture =
            CreateUniform(resource_context, std::as_bytes(std::span{ &cascade, 1 }), sizeof(cascade), "Ocean.CascadeParams");
        rhi::ResourceFuture<GraphicsResource> spectrumFuture =
            CreateUniform(resource_context, std::as_bytes(std::span{ &spectrum, 1 }), sizeof(spectrum), "Ocean.SpectrumParams");
        rhi::ResourceFuture<GraphicsResource> atmosphereFuture =
            CreateUniform(resource_context, std::as_bytes(std::span{ &atmosphere, 1 }), sizeof(atmosphere), "Ocean.AtmosphereParams");
        rhi::ResourceFuture<GraphicsResource> lutFuture = CreateNormalizationLut(resource_context);

        imports.CascadeParams = WaitForFuture(resource_context, cascadeFuture);
        imports.SpectrumParams = WaitForFuture(resource_context, spectrumFuture);
        imports.AtmosphereParams = WaitForFuture(resource_context, atmosphereFuture);
        imports.NormalizationLut = WaitForFuture(resource_context, lutFuture);

        graph.Supply(CascadeParams, std::move(cascadeFuture));
        graph.Supply(SpectrumParams, std::move(spectrumFuture));
        graph.Supply(AtmosphereParams, std::move(atmosphereFuture));
        graph.Supply(NormalizationLut, std::move(lutFuture), ImageUsageBits::ComputeShaderSRV);

        for (int32_t slot = 0; slot < k_FrameUploadSlots; ++slot)
        {
            rhi::ResourceFuture<GraphicsResource> viewFuture =
                CreateUniform(resource_context, std::as_bytes(std::span{ &initialView, 1 }), sizeof(initialView), "Ocean.ViewParams");
            rhi::ResourceFuture<GraphicsResource> frameFuture =
                CreateUniform(resource_context, std::as_bytes(std::span{ &initialFrame, 1 }), sizeof(initialFrame), "Ocean.FrameConstants");
            rhi::ResourceFuture<GraphicsResource> quadtreeFuture =
                CreateUniform(resource_context, std::as_bytes(std::span{ &initialQuadtree, 1 }), sizeof(initialQuadtree), "Ocean.QuadtreeParams");
            rhi::ResourceFuture<GraphicsResource> spectrumSlotFuture =
                CreateUniform(resource_context, std::as_bytes(std::span{ &spectrum, 1 }), sizeof(spectrum), "Ocean.SpectrumParamsRing");

            imports.ViewParamsRing[slot] = WaitForFuture(resource_context, viewFuture);
            imports.FrameConstantsRing[slot] = WaitForFuture(resource_context, frameFuture);
            imports.QuadtreeParamsRing[slot] = WaitForFuture(resource_context, quadtreeFuture);
            imports.SpectrumParamsRing[slot] = WaitForFuture(resource_context, spectrumSlotFuture);
        }

        graph.Supply(OceanViewParams, resource_context.ReferenceResource(imports.ViewParamsRing[0]));
        graph.Supply(OceanFrameConstants, resource_context.ReferenceResource(imports.FrameConstantsRing[0]));
        graph.Supply(QuadtreeParams, resource_context.ReferenceResource(imports.QuadtreeParamsRing[0]));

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

            imports.PatchVertices = WaitForFuture(resource_context, vbFuture);
            imports.PatchIndices = WaitForFuture(resource_context, ibFuture);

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
            imports.ExposureState = WaitForFuture(resource_context, stateFuture);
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
            imports.ManualExposureEv = WaitForFuture(resource_context, exposureFuture);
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

            imports.FallbackFoamSurface = WaitForFuture(resource_context, surfFuture);
            imports.FallbackFoamNormal = WaitForFuture(resource_context, normFuture);

            graph.Supply(FoamSurfaceTexture, std::move(surfFuture), ImageUsageBits::FragmentShaderSRV);
            graph.Supply(FoamNormalTexture, std::move(normFuture), ImageUsageBits::FragmentShaderSRV);
        }

        const std::array<uint16_t, 4> zeroRgba16{ 0u, 0u, 0u, 0u };
        const std::array<uint16_t, 4> oneRgba16{ 0x3C00u, 0x3C00u, 0x3C00u, 0x3C00u };
        const std::array<uint8_t, 4> transparentRgba8{ 0u, 0u, 0u, 0u };
        const float zeroDepth = 0.0f;

        rhi::ResourceFuture<GraphicsResource> seabedColorFuture =
            CreateSolidImage2D(resource_context,
                               CommonFormats::RGBA16_Float,
                               std::as_bytes(std::span{ zeroRgba16 }),
                               ImageUsageBits::ComputeShaderSRV,
                               "Ocean.SeabedColor");
        rhi::ResourceFuture<GraphicsResource> seabedDepthFuture =
            CreateSolidImage2D(resource_context,
                               CommonFormats::R32_Float,
                               std::as_bytes(std::span{ &zeroDepth, 1 }),
                               ImageUsageBits::ComputeShaderSRV,
                               "Ocean.SeabedDepth");
        rhi::ResourceFuture<GraphicsResource> skyDomeFuture =
            CreateSolidImage2D(resource_context,
                               CommonFormats::RGBA16_Float,
                               std::as_bytes(std::span{ zeroRgba16 }),
                               ImageUsageBits::ComputeShaderSRV,
                               "Ocean.SkyDome");
        rhi::ResourceFuture<GraphicsResource> transmittanceFuture =
            CreateSolidImage2D(resource_context,
                               CommonFormats::RGBA16_Float,
                               std::as_bytes(std::span{ oneRgba16 }),
                               ImageUsageBits::ComputeShaderSRV,
                               "Ocean.TransmittanceLut");
        rhi::ResourceFuture<GraphicsResource> inscatterFuture =
            CreateSolidImage3D(resource_context,
                               CommonFormats::RGBA16_Float,
                               std::as_bytes(std::span{ zeroRgba16 }),
                               ImageUsageBits::ComputeShaderSRV,
                               "Ocean.InscatterLut");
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

        imports.SeabedColor = WaitForFuture(resource_context, seabedColorFuture);
        imports.SeabedDepth = WaitForFuture(resource_context, seabedDepthFuture);
        imports.SkyDome = WaitForFuture(resource_context, skyDomeFuture);
        imports.TransmittanceLut = WaitForFuture(resource_context, transmittanceFuture);
        imports.InscatterLut = WaitForFuture(resource_context, inscatterFuture);
        imports.UiPlaceholder = WaitForFuture(resource_context, uiFuture);
        imports.BloomPlaceholder = WaitForFuture(resource_context, bloomFuture);

        graph.Supply(SeabedColorTexture, std::move(seabedColorFuture), ImageUsageBits::ComputeShaderSRV);
        graph.Supply(SeabedDepthTexture, std::move(seabedDepthFuture), ImageUsageBits::ComputeShaderSRV);
        graph.Supply(SkyDomeTexture, std::move(skyDomeFuture), ImageUsageBits::ComputeShaderSRV);
        graph.Supply(TransmittanceLut, std::move(transmittanceFuture), ImageUsageBits::ComputeShaderSRV);
        graph.Supply(InscatterLut, std::move(inscatterFuture), ImageUsageBits::ComputeShaderSRV);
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
            imports.HistoryColorPlaceholder = WaitForFuture(resource_context, historyFuture);
            graph.Supply(HistoryColorPlaceholder, std::move(historyFuture), ImageUsageBits::ComputeShaderSRV);
        }

        return imports;
    }

    void DestroyGraphImports(ResourceContext& resource_context, GraphImports& imports)
    {
        imports.FoamMaterial.reset();

        DestroyIfValid(resource_context, imports.CascadeParams);
        DestroyIfValid(resource_context, imports.SpectrumParams);
        DestroyIfValid(resource_context, imports.AtmosphereParams);
        DestroyIfValid(resource_context, imports.ExposureState);
        DestroyIfValid(resource_context, imports.ManualExposureEv);
        DestroyIfValid(resource_context, imports.PatchVertices);
        DestroyIfValid(resource_context, imports.PatchIndices);
        DestroyIfValid(resource_context, imports.NormalizationLut);
        DestroyIfValid(resource_context, imports.FallbackFoamSurface);
        DestroyIfValid(resource_context, imports.FallbackFoamNormal);
        DestroyIfValid(resource_context, imports.SeabedColor);
        DestroyIfValid(resource_context, imports.SeabedDepth);
        DestroyIfValid(resource_context, imports.SkyDome);
        DestroyIfValid(resource_context, imports.TransmittanceLut);
        DestroyIfValid(resource_context, imports.InscatterLut);
        DestroyIfValid(resource_context, imports.UiPlaceholder);
        DestroyIfValid(resource_context, imports.BloomPlaceholder);
        DestroyIfValid(resource_context, imports.HistoryColorPlaceholder);

        for (int32_t slot = 0; slot < k_FrameUploadSlots; ++slot)
        {
            DestroyIfValid(resource_context, imports.ViewParamsRing[slot]);
            DestroyIfValid(resource_context, imports.FrameConstantsRing[slot]);
            DestroyIfValid(resource_context, imports.QuadtreeParamsRing[slot]);
            DestroyIfValid(resource_context, imports.SpectrumParamsRing[slot]);
        }
    }

    void UpdateFrameUniforms(loom::Graph& graph,
                             ResourceContext& resource_context,
                             const GraphImports& imports,
                             int32_t slot_index,
                             const ocean::HostViewParameters& view_params,
                             const ocean::HostFrameConstants& frame_constants,
                             const HostQuadtreeParams& quadtree_params)
    {
        const int32_t slot = slot_index % k_FrameUploadSlots;

        const RhiBufferResourceData viewData
        {
            .Data = std::as_bytes(std::span{ &view_params, 1 }),
            .DestinationOffset = 0u,
        };
        const RhiBufferResourceData frameData
        {
            .Data = std::as_bytes(std::span{ &frame_constants, 1 }),
            .DestinationOffset = 0u,
        };
        const RhiBufferResourceData quadtreeData
        {
            .Data = std::as_bytes(std::span{ &quadtree_params, 1 }),
            .DestinationOffset = 0u,
        };

        const rhi::OperationFuture viewWrite =
            resource_context.SetBufferData(imports.ViewParamsRing[slot], std::span{ &viewData, 1 }, {});
        const rhi::OperationFuture frameWrite =
            resource_context.SetBufferData(imports.FrameConstantsRing[slot], std::span{ &frameData, 1 }, {});
        const rhi::OperationFuture quadtreeWrite =
            resource_context.SetBufferData(imports.QuadtreeParamsRing[slot], std::span{ &quadtreeData, 1 }, {});

        (void)resource_context.Wait(viewWrite, k_ResourceTimeoutNs);
        (void)resource_context.Wait(frameWrite, k_ResourceTimeoutNs);
        (void)resource_context.Wait(quadtreeWrite, k_ResourceTimeoutNs);

        graph.Supply(OceanViewParams, resource_context.ReferenceResource(imports.ViewParamsRing[slot]));
        graph.Supply(OceanFrameConstants, resource_context.ReferenceResource(imports.FrameConstantsRing[slot]));
        graph.Supply(QuadtreeParams, resource_context.ReferenceResource(imports.QuadtreeParamsRing[slot]));
    }

    void UpdateSpectrumParams(loom::Graph& graph,
                              ResourceContext& resource_context,
                              const GraphImports& imports,
                              int32_t slot_index,
                              const ocean::SeaState& sea_state)
    {
        const int32_t slot = slot_index % k_FrameUploadSlots;
        const ocean::SeaStateResult resolved = ocean::ApplySeaState(sea_state, ocean::SpectrumParameters{});
        const SpectrumParameters hostSpectrum = std::bit_cast<SpectrumParameters>(resolved.Spectrum);
        const RhiBufferResourceData spectrumData
        {
            .Data = std::as_bytes(std::span{ &hostSpectrum, 1 }),
            .DestinationOffset = 0u,
        };
        const rhi::OperationFuture spectrumWrite =
            resource_context.SetBufferData(imports.SpectrumParamsRing[slot], std::span{ &spectrumData, 1 }, {});
        (void)resource_context.Wait(spectrumWrite, k_ResourceTimeoutNs);
        graph.Supply(SpectrumParams, resource_context.ReferenceResource(imports.SpectrumParamsRing[slot]));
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

    loom::ResourceKey<loom::Image> SeabedColorKey() noexcept
    {
        return SeabedColorTexture;
    }

    loom::ResourceKey<loom::Image> SeabedDepthKey() noexcept
    {
        return SeabedDepthTexture;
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
        const ImageExpectation r32Expectation =
            ImageExpectation::AnyExtent(lodestone::TextureFormat::R32Float, 1);
        graph.Import(ImportDeclaration{ .Key = SeabedColorTexture, .Expectation = rgba16Expectation });
        graph.Import(ImportDeclaration{ .Key = SeabedDepthTexture, .Expectation = r32Expectation });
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

    // Placeholder until Hillaire 2020 atmosphere is added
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
            .ByteSize = static_cast<int64_t>(sizeof(HostQuadtreeParams)),
        });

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
                        : ocean::OceanDeferredGraph::HdrLightingKey();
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

        GraphicsResource WaitForFuture(ResourceContext& rsrc_context,
                                       const rhi::ResourceFuture<GraphicsResource>& future)
        {
            if (rsrc_context.Wait(future, k_ResourceTimeoutNs) != rhi::FutureState::Complete)
            {
                return GraphicsResource::Null();
            }

            return future.Get();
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

        rhi::ResourceFuture<GraphicsResource> CreateSolidImage3D(ResourceContext& rsrc_context,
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
                .Type = ImageType::Type3D,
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
