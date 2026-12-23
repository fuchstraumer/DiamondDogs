#pragma once
#ifndef DIAMOND_DOGS_PLANET_VIEW_PLANET_SKY_HPP
#define DIAMOND_DOGS_PLANET_VIEW_PLANET_SKY_HPP
#include "LoomKeys.hpp"
#include "PlanetCamera.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "math/MathDouble.hpp"
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>

namespace loom
{
    class Graph;
    class GraphBuilder;
}

class ResourceContext;

// The T0 star background (README.md, "Sky"): a BC6H cube map behind the planet, added to the sky pixels after the
// SceneDeferred lighting. A stand-in until the procedural space sky.
namespace planet_view
{
    // Owns the star cube. Before the graph goes, call ReclaimFrom; after it, Destroy, so every submit has finished.
    class StarCube
    {
    public:
        // Loads a KTX cube map in BC6H (unsigned) with a full mip chain, as megapack cube writes it. Without a path,
        // a black 4 x 4 cube, so that the graph is the same with and without stars.
        [[nodiscard]] static std::expected<StarCube, std::string> Load(ResourceContext& resource_context,
                                                                       const std::optional<std::filesystem::path>& path);

        StarCube(StarCube&& other) noexcept;
        StarCube& operator=(StarCube&& other) noexcept;
        StarCube(const StarCube&) = delete;
        StarCube& operator=(const StarCube&) = delete;
        ~StarCube();

        // Hands the creation future to the graph, so call it once. A failed creation is the graph's LM702.
        void Supply(loom::Graph& graph);
        void ReclaimFrom(const loom::Graph& graph) noexcept;
        void Destroy();
        [[nodiscard]] int32_t FaceSize() const noexcept;

    private:
        StarCube(ResourceContext& resource_context, rhi::ResourceFuture<GraphicsResource>&& cube, int32_t face_size) noexcept;

        ResourceContext* resources;
        rhi::ResourceFuture<GraphicsResource> creation;
        // null until ReclaimFrom
        GraphicsResource image{};
        int32_t faceSize;
    };

    // What the stars pass reads each frame
    struct StarsFrameInputs
    {
        uint32_t Width;
        uint32_t Height;
        // the jittered view frame -> clip matrix of this frame
        const Double4x4& JitteredViewProjection;
        const ViewFrame& View;
        // the camera's height above sea level (m)
        double Altitude;
        // the vertical field of view (radians)
        double FieldOfView;
        int32_t FaceSize;
        float RadianceScale;
        bool InsideAtmosphere;
    };

    // Declares the star cube import, its sampler and the stars pass: after `after_lighting`, before the anchor that
    // StarsDoneAnchor returns.
    void DeclareStars(loom::GraphBuilder& graph,
                      loom::AnchorKey after_lighting,
                      loom::ResourceKey<loom::Buffer> atmosphere_params,
                      loom::ResourceKey<loom::Image> transmittance_lut,
                      loom::ResourceKey<loom::Sampler> linear_sampler);

    void SetStarsParams(loom::Graph& graph, const StarsFrameInputs& inputs);

    [[nodiscard]] loom::AnchorKey StarsDoneAnchor() noexcept;
}

#endif // !DIAMOND_DOGS_PLANET_VIEW_PLANET_SKY_HPP
