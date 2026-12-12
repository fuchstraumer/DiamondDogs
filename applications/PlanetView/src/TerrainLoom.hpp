#pragma once
#ifndef DIAMOND_DOGS_PLANET_VIEW_TERRAIN_LOOM_HPP
#define DIAMOND_DOGS_PLANET_VIEW_TERRAIN_LOOM_HPP
#include "LoomKeys.hpp"
#include "PlanetCamera.hpp"
#include "ResourceTypes.hpp"
#include "TerrainLod.hpp"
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

// The terrain: one opaque producer of the SceneDeferred GBuffer (README.md, "Terrain" and "Terrain LOD")
namespace planet_view
{
    struct HeightField;

    inline constexpr int32_t k_TerrainUploadSlots = 3;
    // the most patches one frame draws; the selection is cut there and the panel says so
    inline constexpr uint32_t k_TerrainMaxPatches = 16384u;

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
        // the LOD split threshold in pixels, and the viewport height it is measured against
        float PixelThreshold;
        uint32_t ViewportHeight;
        double FieldOfViewY;
        // tint each patch by its LOD level
        bool ShowLevels;
    };

    // The last selection, for the panel
    struct TerrainLodReport
    {
        LodStats Stats;
        uint32_t Uploaded;
        bool Truncated;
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
        // Selects the patches, writes this frame's constants and patch records into the slot, and hands it to the graph
        void Update(loom::Graph& graph, int32_t slot, const TerrainFrameInputs& inputs);
        [[nodiscard]] const TerrainLodReport& Report() const noexcept;
        void Destroy();

    private:
        ResourceContext* resources;
        double radius;
        uint32_t dataOrder;
        TerrainLod lod;
        std::vector<LodPatch> leaves;
        // the leaves above the horizon, in upload order
        std::vector<const LodPatch*> drawn;
        // the patch records of one frame, in the shader's PlanetTerrainPatch layout
        std::vector<std::byte> patchScratch;
        TerrainLodReport report{};
        GraphicsResource heights{};
        std::array<GraphicsResource, k_TerrainUploadSlots> frameRing{};
        std::array<GraphicsResource, k_TerrainUploadSlots> patchRing{};
    };

    // Declares the imports and the GBuffer draw, after SceneDeferredGraph::GBufferOpenAnchor. The GBuffer images come
    // from SceneDeferredGraph::DeclareGBuffer.
    void DeclareTerrain(loom::GraphBuilder& graph);

    [[nodiscard]] loom::AnchorKey TerrainDoneAnchor() noexcept;
    [[nodiscard]] loom::PassKey TerrainPassKey() noexcept;
}

#endif // !DIAMOND_DOGS_PLANET_VIEW_TERRAIN_LOOM_HPP
