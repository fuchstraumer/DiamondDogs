#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_PLATE_DRIFT_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_PLATE_DRIFT_HPP

#include "SphereTypes.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace continuum::sphere
{

// The turns are solved on order 4 and handed to the GPU on order 6, whatever the order of the run.
inline constexpr uint32_t k_PlateSolveOrder = 4u;
inline constexpr uint32_t k_PlateTurnOrder = 6u;
inline constexpr size_t k_PlateTurnCells = size_t{ 12u } << (2u * k_PlateTurnOrder);

struct PlateDriftGrid
{
    static constexpr size_t k_NearCount = 9u;

    std::vector<math::Double3> Dirs;
    std::vector<std::array<uint32_t, 4>> Sides;
    // For each cell of the table: the solve cell that it lies in and its neighbours, and their weights
    std::vector<std::array<uint32_t, k_NearCount>> Near;
    std::vector<std::array<double, k_NearCount>> NearWeights;
    double CellWidthKm;
};

[[nodiscard]] bool HasPlateDrift(const RunOptions& options) noexcept;
[[nodiscard]] PlateDriftGrid MakePlateDriftGrid(double planet_radius_km);
/** Returns the share of continental crust in each solve cell. */
[[nodiscard]] std::vector<double> ContinentShares(const SphereMeshData& mesh, std::span<const float> thickness_km);
/** Finds, for each place, the one turn of the continent around it that fits the push best. Writes 4 floats per cell of the
 * table: the pole times the speed (km/My), then 1, or 0 where there is no continent. README, "Plate drift". */
void SolvePlateTurns(const PlateDriftGrid& grid,
                     std::span<const double> continent_shares,
                     std::span<const math::Double3> push_km_per_my,
                     double reach_km,
                     std::vector<float>& out_turns);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_PLATE_DRIFT_HPP
