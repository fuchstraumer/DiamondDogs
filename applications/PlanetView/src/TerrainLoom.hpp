#pragma once
#ifndef DIAMOND_DOGS_PLANET_VIEW_TERRAIN_LOOM_HPP
#define DIAMOND_DOGS_PLANET_VIEW_TERRAIN_LOOM_HPP
#include "LoomKeys.hpp"
#include "PlanetCamera.hpp"
#include "ResourceTypes.hpp"
#include "math/MathDouble.hpp"
#include <array>
#include <cstdint>
#include <vector>

namespace loom
{
    class Graph;
    class GraphBuilder;
}

class ResourceContext;

// The T0 terrain: one opaque producer of the SceneDeferred GBuffer (README.md, "Terrain"; terrain plan section 12)
namespace planet_view
{
    struct HeightField;

    inline constexpr int32_t k_TerrainUploadSlots = 3;

    // What the terrain draw reads each frame
    struct TerrainFrameInputs
    {
        const CameraFrame& Camera;
        // view frame -> jittered clip space, this frame and the previous frame
        const Double4x4& JitteredViewProjection;
        const Double4x4& PreviousJitteredViewProjection;
        const ViewFrame& PreviousFrame;
        double JitterX;
        double JitterY;
        double PreviousJitterX;
        double PreviousJitterY;
        float HeightScale;
    };

    // Owns the terrain's imported resources. Destroy after the graph, so every submit has finished.
    class TerrainResources
    {
    public:
        TerrainResources(ResourceContext& resource_context, const HeightField& field, double planet_radius);
        ~TerrainResources();
        TerrainResources(const TerrainResources&) = delete;
        TerrainResources& operator=(const TerrainResources&) = delete;

        // Hands the heights and the first ring slot to the graph
        void Supply(loom::Graph& graph);
        // Writes this frame's constants and patch centres into the slot and hands it to the graph
        void Update(loom::Graph& graph, int32_t slot, const TerrainFrameInputs& inputs);
        void Destroy();

    private:
        ResourceContext* resources;
        double radius;
        uint32_t dataOrder;
        // the sea-level patch centres in the planet frame, in draw order (face * 256 + y * 16 + x)
        std::vector<math::Double3> patchCentres;
        std::vector<math::Float4> centreScratch;
        GraphicsResource heights{};
        std::array<GraphicsResource, k_TerrainUploadSlots> frameRing{};
        std::array<GraphicsResource, k_TerrainUploadSlots> centreRing{};
    };

    // Declares the imports and the GBuffer draw, after SceneDeferredGraph::GBufferOpenAnchor. The GBuffer images come
    // from SceneDeferredGraph::DeclareGBuffer.
    void DeclareTerrain(loom::GraphBuilder& graph);

    [[nodiscard]] loom::AnchorKey TerrainDoneAnchor() noexcept;
    [[nodiscard]] loom::PassKey TerrainPassKey() noexcept;
}

#endif // !DIAMOND_DOGS_PLANET_VIEW_TERRAIN_LOOM_HPP
