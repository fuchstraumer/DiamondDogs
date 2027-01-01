#pragma once
#ifndef DIAMOND_DOGS_SVAROG_SVAROG_GRAPH_HPP
#define DIAMOND_DOGS_SVAROG_SVAROG_GRAPH_HPP
#include "DisplayTarget.hpp"
#include "LoomKeys.hpp"
#include "ResourceTypes.hpp"
#include "SvarogMeshes.hpp"
#include "math/MathStorage.hpp"
#include <cstdint>
#include <vector>

class ResourceContext;

namespace loom
{
    class Graph;
    class GraphBuilder;
}

namespace svarog
{
inline constexpr loom::FrameTargetKey k_Screen{ "Svarog.Screen" };
inline constexpr loom::PassKey k_UiPass{ "Svarog.Ui" };
inline constexpr int32_t k_MaxInstancesPerShape{ 1024 };

/** @brief The layout matches SceneInstance in SvarogScene.slang. */
struct SceneInstance
{
    math::Float4 Rotation;
    math::Float4 Offset;
    math::Float4 Extent;
    math::Float4 Color;
};

/** @brief The layout matches SceneFrame in SvarogScene.slang. */
struct SceneFrame
{
    math::Float4 ViewProjection[4];
    math::Float4 Eye;
    // linear Rec.709
    math::Float4 Backdrop;
};

/** @brief What the world viewport draws this frame. */
struct SceneFrameData
{
    SceneFrame Frame{};
    // k_MaxInstancesPerShape slots for each shape, in ShapeIndex order. Sized once
    std::vector<SceneInstance> Instances;
    int32_t Counts[k_ShapeCount]{};
};

struct SceneResources
{
    GraphicsResource Vertices;
    GraphicsResource Bloom;
    GraphicsResource Exposure;
};

void DeclareSvarogGraph(loom::GraphBuilder& graph,
                        const SceneGeometry& geometry,
                        color::DisplayEncoding encoding);
void SupplySvarogGraph(loom::Graph& graph,
                       ResourceContext& resources,
                       const SceneGeometry& geometry,
                       const color::DisplayTarget& display);
/** @brief Passes the frame's instances and camera to the graph. */
void WriteScene(loom::Graph& graph, const SceneGeometry& geometry, const SceneFrameData& scene);
[[nodiscard]] SceneResources SceneResourcesOf(const loom::Graph& graph) noexcept;
void DestroySceneResources(ResourceContext& resources, const SceneResources& scene);
} // namespace svarog

#endif // !DIAMOND_DOGS_SVAROG_SVAROG_GRAPH_HPP
