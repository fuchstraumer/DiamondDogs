#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_CELL_SPLIT_HPP
#define DIAMOND_DOGS_PLANETGEN_CELL_SPLIT_HPP

#include <cstdint>
#include <span>

namespace continuum::sphere
{

struct SphereMeshData;

// Nested HEALPix parent/child mesh pair (parent cell p maps to children 4p..4p+3).
struct SplitMeshes
{
    const SphereMeshData& Coarse;
    const SphereMeshData& Fine;
};

/** Splits per-cell fields via slope-limited least-squares plane fit, preserving parent mean and neighbor bounds. */
void SplitValues(const SplitMeshes& meshes,
                 int32_t component_count,
                 std::span<const float> parents,
                 std::span<float> out_children) noexcept;

/** Splits thickness-weighted crustal tracers (volc, T*trait, T*damage) by fitting amount/thickness to conserve mass. */
void SplitShares(const SplitMeshes& meshes,
                 std::span<const float> parent_thickness,
                 std::span<const float> child_thickness,
                 std::span<const float> parents,
                 std::span<float> out_children) noexcept;

/** Splits OceanState ((age, trench) on seafloor; (subduction, forearc) on continents), inheriting neighbor age for newly thin children. */
void SplitOceanState(const SplitMeshes& meshes,
                     std::span<const float> parent_thickness,
                     std::span<const float> child_thickness,
                     std::span<const float> parents,
                     std::span<float> out_children) noexcept;

/** Projects 4-float cell velocities onto each cell's tangent plane. */
void ProjectVelocitiesToGround(const SphereMeshData& mesh, std::span<float> velocities) noexcept;

/** Computes seafloor elevation from crustal age (0 on continents), matching ArcDepositCS. */
void SeaFloorHeights(std::span<const float> thickness,
                     std::span<const float> ocean_state,
                     std::span<float> out_heights) noexcept;

}

#endif // !DIAMOND_DOGS_PLANETGEN_CELL_SPLIT_HPP
