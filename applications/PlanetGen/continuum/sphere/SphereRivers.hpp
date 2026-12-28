#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_RIVERS_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_RIVERS_HPP

#include "SphereTypes.hpp"
#include <span>
#include <vector>

namespace continuum::sphere
{

struct BasinMap;
struct LandFlood;

struct RiverLaw
{
    double WearPerReliefMy;    // km of rock per My and per km that the ground stands above its river
    double SteepnessKm;        // steepness of a river that cuts 1 km per My; the cut goes with its square
    double LeastClosedDepthKm; // a basin at least this deep keeps its water
};

struct RiverMap
{
    std::vector<double> AreaKm2; // land that drains through the cell
    std::vector<double> RiverKm; // height of the river above the sea
    std::vector<float> WearKmPerMy;
};

[[nodiscard]] RiverLaw MakeRiverLaw(double river_wear, double least_closed_depth_km, double gravity_in_earths) noexcept;

/** Finds the river under each cell: as steep as it must be to cut as fast as the ground above it wears. Rivers end in
 * the sea or on the floor of a closed basin. README, "River wear". */
void SolveRivers(const SphereMeshData& mesh,
                 std::span<const float> elev_km,
                 double sea_level_km,
                 const LandFlood& flood,
                 const BasinMap& basins,
                 const RiverLaw& law,
                 RiverMap& out_map);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_RIVERS_HPP
