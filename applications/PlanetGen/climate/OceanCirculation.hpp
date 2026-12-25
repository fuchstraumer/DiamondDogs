#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_OCEAN_CIRCULATION_HPP
#define DIAMOND_DOGS_PLANET_GEN_OCEAN_CIRCULATION_HPP
#include "ClimateTypes.hpp"
#include "SphereSolver.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace planet::climate
{
// Reusable Stommel operator, MG hierarchy, and island basis across repeated wind refreshes on the same mask.
struct StommelOceanCache
{
    bool Built{ false };
    bool PinnedFirstCell{ false };
    int32_t IslandCount{ 0 };
    double FrictionR{ 0.0 };
    double BoundaryWidthCells{ 0.0 };
    std::vector<uint8_t> StommelOcean;
    std::vector<int32_t> IslandId;
    std::array<std::vector<float>, 4> EdgeUnitEast;
    std::array<std::vector<float>, 4> EdgeUnitNorth;
    ScalarLinearSystem Sys;
    ScalarMgHierarchy Hierarchy;
    std::vector<std::vector<double>> IslandPsi;
    ScalarSolverWorkspace Workspace;
};

/** Computes wind stress tau = rho_air * c_D * |u| * u on connected ocean cells. */
void ComputeWindStress(const SphereMeshFV& mesh,
                       std::span<const uint8_t> connected_ocean,
                       std::span<const float> wind_east,
                       std::span<const float> wind_north,
                       double rho_air_kg_m3,
                       std::vector<float>& out_tau_east,
                       std::vector<float>& out_tau_north);

/** Legacy overload using Earth reference air density. */
void ComputeWindStress(const SphereMeshFV& mesh,
                       std::span<const uint8_t> connected_ocean,
                       std::span<const float> wind_east,
                       std::span<const float> wind_north,
                       std::vector<float>& out_tau_east,
                       std::vector<float>& out_tau_north);

/** Detects 4-connected land landmasses, merges islands smaller than min_island_cells into ocean,
 * and labels the largest landmass as 0 and remaining islands as 1..M. */
int32_t BuildStommelMaskAndIslands(const SphereMeshFV& mesh,
                                   std::span<const uint8_t> connected_ocean,
                                   int32_t min_island_cells,
                                   std::vector<uint8_t>& out_stommel_ocean,
                                   std::vector<int32_t>& out_island_id);

/** Solves Stommel barotropic transport streamfunction with island circulation constants,
 * gyre transport u_T = k x grad(psi), Ekman transport M_E, and discrete upwelling w_E. */
[[nodiscard]] ClimateResult<OceanState> SolveOceanCirculation(const SphereMeshFV& mesh,
                                                              const ClimateMask& mask,
                                                              std::span<const float> wind_east,
                                                              std::span<const float> wind_north,
                                                              const GenotypeParams& params,
                                                              const SolverParams& solver_params,
                                                              bool use_island_constants);

/** Solves Stommel circulation while building or reusing cached MG hierarchy and island basis solutions. */
[[nodiscard]] ClimateResult<OceanState> SolveOceanCirculationWithCache(const SphereMeshFV& mesh,
                                                                       const ClimateMask& mask,
                                                                       std::span<const float> wind_east,
                                                                       std::span<const float> wind_north,
                                                                       const GenotypeParams& params,
                                                                       const SolverParams& solver_params,
                                                                       bool use_island_constants,
                                                                       StommelOceanCache& io_cache);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_OCEAN_CIRCULATION_HPP
