#pragma once
#ifndef DIAMOND_DOGS_OCEAN_LOOM_GRAPH_HPP
#define DIAMOND_DOGS_OCEAN_LOOM_GRAPH_HPP
#include "DeferredLoom.hpp"
#include "LoomKeys.hpp"
#include "OceanSimulationLoom.hpp"
#include "ResourceTypes.hpp"
#include "SurfaceLoom.hpp"
#include "TemporalLoom.hpp"
#include <cstdint>

namespace loom
{
    class GraphBuilder;
    class Graph;
}

class ResourceContext;

namespace ocean
{
    struct FoamStepResult;
}

// The OceanFft frame as one Loom graph. Each Register function adds one stage of the frame. The shell fills in only
// RegisterUi; the other stages are empty, and the port fills them in.
namespace ocean_loom
{
    struct SimulationImports
    {
        GraphicsResource CascadeParams;
        GraphicsResource SpectrumParams;
        GraphicsResource NormalizationLut;
        GraphicsResource QuadtreeParams;
    };

    [[nodiscard]] SimulationImports SupplySimulation(loom::Graph& graph, ResourceContext& resource_context);
    void SetSimulationParams(loom::Graph& graph, float time_seconds, float choppiness);
    void ApplyFoamStep(loom::Graph& graph, const ocean::FoamStepResult& step_result);

    inline constexpr loom::FrameTargetKey k_Screen{ "Ocean.Screen" };

    // Imports the initial resources and sets up the graph-constant parameters
    void InitializeGraph(loom::GraphBuilder& graph);

    // Declares the screen target and its Output. Without a writer that runs, the screen is cleared to this color.
    void RegisterScreen(loom::GraphBuilder& graph);

    // The spectrum, the per-frame tick, the IFFT cascades, the resolve, the mips, and the optional persistent foam
    void RegisterSimulation(loom::GraphBuilder& graph,
                            ocean::OceanSimulationMipChains* mip_chains,
                            ocean::FoamMode foam_mode,
                            int32_t foam_resolution);

    // The atmosphere precompute and the environment (WhenInputsChange)
    void RegisterEnvironment(loom::GraphBuilder& graph);

    // The CDLOD cull and the surface G-buffer (mesh-shader path with classic vertex fallback)
    void RegisterSurface(loom::GraphBuilder& graph,
                         ocean::SurfaceMeshShaderMode mesh_shaders,
                         ocean::SurfaceWireframeMode wireframe);

    // The deferred light, the TAA resolve (history images), and auto exposure
    void RegisterLighting(loom::GraphBuilder& graph,
                          ocean::DeferredSpecularAaMode specular_aa,
                          ocean::DeferredHiZMode hi_z,
                          ocean::TemporalTaaMode taa,
                          ocean::TemporalAutoExposureMode auto_exposure);

    // The ColorPipe composite into k_Screen
    void RegisterComposite(loom::GraphBuilder& graph);
}

#endif // !DIAMOND_DOGS_OCEAN_LOOM_GRAPH_HPP
