#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_SURFACE_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_SURFACE_HPP

#include "SphereTypes.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace continuum::sphere
{

struct LandFlood;

struct BasinMap
{
    std::vector<float> DepthKm;      // depth of the cell under the rim of its basin, 0 outside basins
    std::vector<float> DeepestKm;    // depth of the deepest cell of the basin, 0 outside
    std::vector<float> FillTargetKm; // height above the sea that sediment may reach, k_NoBasinTargetKm outside
};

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

// Closed basins of the flooded surface: groups of cells below the rim that water leaves over.
[[nodiscard]] DepressionStats SolveDepressions(const SphereMeshData& mesh,
                                               std::span<const float> elev_km,
                                               double sea_level_km,
                                               double min_depth_km,
                                               double fill_fraction,
                                               const LandFlood& flood,
                                               BasinMap& out_basins);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_SURFACE_HPP
