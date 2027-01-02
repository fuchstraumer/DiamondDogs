#pragma once
#ifndef DIAMOND_DOGS_SVAROG_SVAROG_MESHES_HPP
#define DIAMOND_DOGS_SVAROG_SVAROG_MESHES_HPP
#include "math/MathStorage.hpp"
#include "world/WorldTypes.hpp"
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace svarog
{
inline constexpr int32_t k_ShapeCount{ 4 };

/** @brief One vertex of the geometry buffer. The layout matches SceneVertex in SvarogScene.slang. */
struct SceneVertex
{
    math::Float4 Position;
    math::Float4 Normal;
};

struct VertexRange
{
    int32_t First{ 0 };
    int32_t Count{ 0 };
};

/** @brief Unit primitives as a triangle list, followed by the ground grid as a line list. */
struct SceneGeometry
{
    std::vector<SceneVertex> Vertices;
    VertexRange Shapes[k_ShapeCount];
    VertexRange Grid;
};

/** @brief Returns the row of SceneGeometry::Shapes for a shape. */
[[nodiscard]] int32_t ShapeIndex(world::PrimitiveShape shape) noexcept;
[[nodiscard]] SceneGeometry BuildSceneGeometry();

/** @brief Returns the ray parameter of the closest front-facing triangle hit, or nothing on a miss. */
[[nodiscard]] std::optional<float> RayTriangles(const math::Float3& origin,
                                                const math::Float3& direction,
                                                std::span<const SceneVertex> triangles) noexcept;
} // namespace svarog

#endif // !DIAMOND_DOGS_SVAROG_SVAROG_MESHES_HPP
