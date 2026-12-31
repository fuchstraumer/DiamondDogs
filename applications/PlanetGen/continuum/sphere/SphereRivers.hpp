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
struct RainField;

struct RiverLaw
{
    double WearPerReliefMy;    // km of rock per My and per km that the ground stands above its river
    double SteepnessKm;        // steepness of a river that cuts 1 km per My; the cut goes with its square
    double LeastClosedDepthKm; // a basin at least this deep keeps its water, 0 = none does
    double ValleyWidthKm;      // width of the valley of a river that drains k_ValleyAreaKm2
    double Wander;             // how much steeper or flatter a cell can look to a river than its height, as a share
    double KmLowerPerKmRock;   // the crust rises when rock goes
    double StepMy;
};

struct RiverMap
{
    std::vector<uint32_t> Receiver; // the cell it drains to, one of eight; itself in the ocean basins
    std::vector<double> AreaKm2; // land that drains through the cell, times its rain
    std::vector<double> RiverKm; // height of the river above the sea
    std::vector<double> GroundKm; // height of the cell above the sea after StepMy, of the water in a basin
    std::vector<float> WearKmPerMy;
};

[[nodiscard]] bool HasRivers(const RunOptions& options) noexcept;
[[nodiscard]] RiverLaw MakeRiverLaw(const RunOptions& options, double step_my) noexcept;

/** Finds the river under each cell: as steep as it must be to cut as fast as the ground above it wears. Large rivers
 * also cut their own cell. Rivers end in the sea or on the floor of a closed basin. low_share is the share of low ground in each cell. README, "River wear". */
void SolveRivers(const SphereMeshData& mesh,
                 std::span<const float> elev_km,
                 double sea_level_km,
                 const LandFlood& flood,
                 const BasinMap& basins,
                 std::span<const float> low_share,
                 const RainField& rain,
                 const RiverLaw& law,
                 RiverMap& out_map);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_RIVERS_HPP
