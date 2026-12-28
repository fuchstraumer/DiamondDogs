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
// Returns sea level holding target_water_vol (km^3), or the global elevation minimum when water is zero.
[[nodiscard]] double SolveSeaLevelForWaterVolume(std::span<const float> elev_km,
                                                 double cell_area_km2,
                                                 double target_water_vol) noexcept;

// Priority-flood from connected oceanic crust below sea level: outputs depth below spill height (0 outside
// depressions) and partial-infill floor targets (k_NoBasinTargetKm outside depressions).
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
