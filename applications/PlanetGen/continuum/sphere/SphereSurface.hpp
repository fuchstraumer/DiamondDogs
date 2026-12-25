#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_SURFACE_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_SURFACE_HPP

#include "SphereTypes.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace continuum::sphere
{

void ComputeElevationField(std::span<const float> thickness,
                           std::span<const float> ocean_elev_km,
                           std::span<const float> ocean_state,
                           std::span<const float> flexure_km,
                           std::span<const float> dynamic_topo_km,
                           double crust_buoyancy,
                           std::vector<float>& out_elev_km);
[[nodiscard]] ShelfStats MeasureShelf(std::span<const float> thickness,
                                      std::span<const float> elev_km,
                                      std::span<const uint8_t> connected_ocean,
                                      const SphereMeshData& mesh,
                                      double sea_level_km,
                                      double time_my,
                                      double max_cfl);
[[nodiscard]] double ComputeWaterVolumeForSeaLevel(std::span<const float> elev_km,
                                                   double cell_area_km2,
                                                   double sea_level_km) noexcept;
[[nodiscard]] int64_t CountBasinCells(std::span<const float> thickness) noexcept;
[[nodiscard]] double SolveSeaLevelForWaterVolume(std::span<const float> elev_km,
                                                 double cell_area_km2,
                                                 double target_water_vol) noexcept;
// Closed depressions at capture time (continuum README, "Depressions"). A priority-flood from the true ocean
// (oceanic crust below the sea): every cell gets the lowest level at which water from it can reach the ocean (its
// spill height). A cell whose spill height is above the sea, by more than min_depth_km above its surface, is in a
// closed depression; below-sea basins with no path to the ocean count too. L0 does not decide what holds water
// (no rivers, no climate); L1 erosion does. out_depth_km: depth below the spill height, 0 elsewhere.
// out_basin_target: per depression cell, the partial-infill target (a flat floor fill_fraction of the basin's
// depth up from its deepest point) in the unified height measure above sea; k_NoBasinTargetKm elsewhere.
[[nodiscard]] DepressionStats SolveDepressions(const SphereMeshData& mesh,
                                   std::span<const float> thickness,
                                   std::span<const float> elev_km,
                                   double sea_level_km,
                                   double min_depth_km,
                                   double fill_fraction,
                                   std::vector<float>& out_depth_km,
                                   std::vector<float>& out_basin_target);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_SURFACE_HPP
