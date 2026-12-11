#pragma once
#ifndef DIAMOND_DOGS_OCEAN_LOOM_GRAPH_HPP
#define DIAMOND_DOGS_OCEAN_LOOM_GRAPH_HPP
#include "DeferredLoom.hpp"
#include "DisplayTarget.hpp"
#include "EnvironmentLoom.hpp"
#include "LoomKeys.hpp"
#include "OceanFft.host.hpp"
#include "OceanFrameData.hpp"
#include "OceanSimulationLoom.hpp"
#include "ResourceTypes.hpp"
#include "SurfaceLoom.hpp"
#include "TemporalLoom.hpp"
#include "utility/Delegate.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>

namespace loom
{
    class GraphBuilder;
    class Graph;
    class RecordContext;
}

namespace pyramid
{
    class LoomMipChain;
}

class ResourceContext;

namespace ocean
{
    struct FoamStepResult;
    class FoamMaterial;
    struct CdlodSettings;
    struct SeaSettings;
    struct AtmosphereSettings;
}

// The OceanFft frame as one Loom graph. Each Register function adds one stage of the frame.
namespace ocean_loom
{
    using HostCompositeParams =
        ocean_fft_shaders::ColorComposite::ColorCompositeFS::Params<ocean_fft_shaders::CookProfile::Spirv>;
    using HostQuadtreeParams =
        ocean_fft_shaders::OceanQuadtreeParams<ocean_fft_shaders::CookProfile::Spirv, lodestone::LayoutRule::Std140>;

    inline constexpr int32_t k_FrameUploadSlots = 3;

    // Owns the imported GPU resources supplied to the Loom graph. Destroy after graph.reset() so every submit finishes
    // before ResourceContext retires them.
    struct GraphImports
    {
        GraphicsResource CascadeParams{};
        GraphicsResource SpectrumParams{};
        GraphicsResource AtmosphereParams{};
        GraphicsResource ExposureState{};
        GraphicsResource ManualExposureEv{};
        GraphicsResource PatchVertices{};
        GraphicsResource PatchIndices{};
        GraphicsResource NormalizationLut{};
        GraphicsResource FallbackFoamSurface{};
        GraphicsResource FallbackFoamNormal{};
        GraphicsResource SeabedColor{};
        GraphicsResource SeabedDepth{};
        GraphicsResource SkyDome{};
        GraphicsResource UiPlaceholder{};
        GraphicsResource BloomPlaceholder{};
        GraphicsResource HistoryColorPlaceholder{};
        std::array<GraphicsResource, k_FrameUploadSlots> ViewParamsRing{};
        std::array<GraphicsResource, k_FrameUploadSlots> FrameConstantsRing{};
        std::array<GraphicsResource, k_FrameUploadSlots> QuadtreeParamsRing{};
        std::array<GraphicsResource, k_FrameUploadSlots> SpectrumParamsRing{};
        std::array<GraphicsResource, k_FrameUploadSlots> AtmosphereParamsRing{};
        std::unique_ptr<ocean::FoamMaterial> FoamMaterial{};
        std::array<float, 3> FoamTint{ 1.0f, 1.0f, 1.0f };

        GraphImports() noexcept;
        ~GraphImports();
        GraphImports(const GraphImports&) = delete;
        GraphImports& operator=(const GraphImports&) = delete;
        GraphImports(GraphImports&&) noexcept;
        GraphImports& operator=(GraphImports&&) noexcept;
    };

    [[nodiscard]] GraphImports SupplyGraphImports(loom::Graph& graph,
                                                  ResourceContext& resource_context,
                                                  const std::filesystem::path& asset_folder);
    void DestroyGraphImports(ResourceContext& resource_context, GraphImports& imports);

    void UpdateFrameUniforms(loom::Graph& graph,
                             ResourceContext& resource_context,
                             const GraphImports& imports,
                             int32_t slot_index,
                             const ocean::HostViewParameters& view_params,
                             const ocean::HostFrameConstants& frame_constants,
                             const HostQuadtreeParams& quadtree_params);

    void UpdateSpectrumParams(loom::Graph& graph,
                              ResourceContext& resource_context,
                              const GraphImports& imports,
                              int32_t slot_index,
                              const ocean::SeaSettings& sea_settings);

    void UpdateAtmosphereParams(loom::Graph& graph,
                                ResourceContext& resource_context,
                                const GraphImports& imports,
                                int32_t slot_index,
                                const ocean::AtmosphereSettings& atmosphere_settings);

    [[nodiscard]] HostQuadtreeParams BuildQuadtreeParams(const ocean::HostViewParameters& view_params,
                                                         const math::Float3& camera_position,
                                                         const ocean::CdlodSettings& settings) noexcept;

    void SetSimulationParams(loom::Graph& graph, float time_seconds, float choppiness);
    void ApplyFoamStep(loom::Graph& graph, const ocean::FoamStepResult& step_result);

    inline constexpr loom::FrameTargetKey k_Screen{ "Ocean.Screen" };

    [[nodiscard]] loom::ParamsKey<HostCompositeParams> CompositeParamsKey() noexcept;
    [[nodiscard]] loom::AnchorKey CompositeDoneAnchor() noexcept;
    [[nodiscard]] loom::PassKey ManualExposurePassKey() noexcept;
    [[nodiscard]] loom::ResourceKey<loom::Image> SeabedColorKey() noexcept;
    [[nodiscard]] loom::ResourceKey<loom::Image> SeabedDepthKey() noexcept;

    // Imports the initial resources and sets up the graph-constant parameters
    void InitializeGraph(loom::GraphBuilder& graph);

    // Declares the screen target and its Output. Without a writer that runs, the screen is cleared to this color.
    void RegisterScreen(loom::GraphBuilder& graph);

    // The spectrum, the per-frame tick, the IFFT cascades, the resolve, the mips, and the optional persistent foam
    void RegisterSimulation(loom::GraphBuilder& graph,
                            ocean::OceanSimulationMipChains* mip_chains,
                            ocean::FoamMode foam_mode,
                            int32_t foam_resolution);

    // The Hillaire (2020) atmosphere LUTs and sky irradiance
    void RegisterEnvironment(loom::GraphBuilder& graph, ocean::AtmosphereMode mode);

    // The CDLOD cull and the surface G-buffer (mesh-shader path with classic vertex fallback)
    void RegisterSurface(loom::GraphBuilder& graph,
                         pyramid::LoomMipChain* sea_state_mask_mips,
                         ocean::SurfaceMeshShaderMode mesh_shaders,
                         ocean::SurfaceWireframeMode wireframe);

    // The deferred light, the TAA resolve (history images), and auto exposure
    void RegisterLighting(loom::GraphBuilder& graph,
                          ocean::DeferredSpecularAaMode specular_aa,
                          ocean::DeferredHiZMode hi_z,
                          ocean::TemporalTaaMode taa,
                          ocean::TemporalAutoExposureMode auto_exposure);

    // The ColorPipe composite into k_Screen
    void RegisterComposite(loom::GraphBuilder& graph,
                           ocean::TemporalTaaMode taa,
                           ocean::TemporalAutoExposureMode auto_exposure,
                           Delegate<void(loom::RecordContext&)> manual_exposure_record,
                           color::TonemapperKind tonemapper,
                           color::DisplayEncoding encoding);
}

#endif // !DIAMOND_DOGS_OCEAN_LOOM_GRAPH_HPP
