#pragma once
#ifndef DIAMOND_DOGS_PLANET_VIEW_PLANET_GRAPH_HPP
#define DIAMOND_DOGS_PLANET_VIEW_PLANET_GRAPH_HPP
#include "DisplayTarget.hpp"
#include "LoomKeys.hpp"
#include "PlanetCamera.hpp"
#include "PlanetView.host.hpp"
#include "ResourceTypes.hpp"
#include "math/MathDouble.hpp"
#include <cstdint>

namespace loom
{
    class Graph;
    class GraphBuilder;
}

class ResourceContext;

// The PlanetView frame as one Loom graph (README.md, "Frame"): the Hillaire atmosphere, the SceneDeferred GBuffer with
// the terrain as its only producer, the lighting classes, TAA and auto exposure, then the ColorPipe composite.
namespace planet_view
{
    using HostCompositeParams =
        planet_view_shaders::ColorComposite::ColorCompositeFS::Params<planet_view_shaders::CookProfile::Spirv>;

    inline constexpr loom::FrameTargetKey k_Screen{ "Planet.Screen" };

    // The imports that the graph needs besides the terrain's. The app owns them: read them from the graph before it goes,
    // and destroy them after it.
    struct GraphImports
    {
        GraphicsResource AtmosphereParams{};
        GraphicsResource ExposureState{};
        GraphicsResource UiPlaceholder{};
        GraphicsResource BloomPlaceholder{};
    };

    void DeclarePlanetGraph(loom::GraphBuilder& graph, color::TonemapperKind tonemapper, color::DisplayEncoding encoding);

    // Does not wait: the graph skips the passes that read an import until the import exists
    void SupplyGraphImports(loom::Graph& graph, ResourceContext& resource_context);
    // An import that does not exist yet is null here, and the ResourceContext frees it at its shutdown
    [[nodiscard]] GraphImports GraphImportsOf(const loom::Graph& graph) noexcept;
    void DestroyGraphImports(ResourceContext& resource_context, GraphImports& imports);

    // What the per-frame pass constants need
    struct FramePassInputs
    {
        uint32_t Width;
        uint32_t Height;
        float DeltaSeconds;
        // the jittered view frame -> clip matrix of this frame
        const Double4x4& JitteredViewProjection;
        math::Double3 EyeView;
        // toward the sun, in the view frame
        math::Double3 SunDirectionView;
        float SkyScale;
        // false turns off the sky and the aerial perspective (the eye is above the atmosphere: the LUTs assume a camera
        // inside it)
        bool UseAtmosphere;
        float ExposureCompensationEv;
        float TaaBlendAlpha;
        bool UseTaa;
        const color::DisplayTarget& Display;
    };

    void SetFramePassParams(loom::Graph& graph, const FramePassInputs& inputs);

    [[nodiscard]] loom::AnchorKey CompositeDoneAnchor() noexcept;
}

#endif // !DIAMOND_DOGS_PLANET_VIEW_PLANET_GRAPH_HPP
