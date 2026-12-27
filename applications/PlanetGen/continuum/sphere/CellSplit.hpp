#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_CELL_SPLIT_HPP
#define DIAMOND_DOGS_PLANETGEN_CELL_SPLIT_HPP

#include <cstdint>
#include <span>

namespace continuum::sphere
{

struct SphereMeshData;

// A mesh and the mesh of the next order: cell p has the children 4p to 4p + 3. README, "A new order during a
// run".
struct SplitMeshes
{
    const SphereMeshData& Coarse;
    const SphereMeshData& Fine;
};

/** Gives each child a value on a sloped plane through its parent. The mean of the children is the parent, and
 * no child leaves the range of the parent and its neighbours. Each cell has component_count floats. */
void SplitValues(const SplitMeshes& meshes,
                 int32_t component_count,
                 std::span<const float> parents,
                 std::span<float> out_children) noexcept;

/** Splits an amount that is a part of the crust (volcanic crust, thickness x stiffness). The slope belongs to
 * amount / thickness, so that this share stays in the range of the neighbours. The sum stays the same. */
void SplitShares(const SplitMeshes& meshes,
                 std::span<const float> parent_thickness,
                 std::span<const float> child_thickness,
                 std::span<const float> parents,
                 std::span<float> out_children) noexcept;

/** Splits the state of the ocean pass: (age, trench depth) on sea floor, (subduction speed, forearc flag) on
 * continents. A child can be sea floor when its parent is not. */
void SplitOceanState(const SplitMeshes& meshes,
                     std::span<const float> parent_thickness,
                     std::span<const float> child_thickness,
                     std::span<const float> parents,
                     std::span<float> out_children) noexcept;

/** Removes the part of each velocity that points out of the ground. Four floats per cell. */
void ProjectVelocitiesToGround(const SphereMeshData& mesh, std::span<float> velocities) noexcept;

/** Writes the height of the sea floor from its age, 0 on continents. ArcDepositCS has the same law. */
void SeaFloorHeights(std::span<const float> thickness,
                     std::span<const float> ocean_state,
                     std::span<float> out_heights) noexcept;

}

#endif // !DIAMOND_DOGS_PLANETGEN_CELL_SPLIT_HPP
