#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_FLOOD_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_FLOOD_HPP

#include "SphereTypes.hpp"
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace continuum::sphere
{

constexpr float k_FloodAtSea = -std::numeric_limits<float>::infinity();
constexpr float k_FloodNotReached = std::numeric_limits<float>::infinity();

/** Which neighbours water can flow to; the value is the step through SphereMeshData::CellRing. A valley that runs
 * over corners is a chain of pits to a flood that sees only sides. */
enum class FlowWays : uint8_t
{
    Invalid = 0,
    SidesAndCorners = 1,
    Sides = 2,
};

/** How water leaves the land. The vectors keep their memory from one flood to the next. */
struct LandFlood
{
    std::vector<float> LevelKm;            // lowest level at which water leaves the cell: its height, or its rim
    std::vector<uint32_t> Receiver;        // the cell it drains to; itself in the ocean basins
    std::vector<uint32_t> DownstreamFirst; // every cell that drains to the sea, after the cell it drains to
    FlowWays Ways;
    size_t FirstLand;                      // the cells before this place in DownstreamFirst are at the sea
    std::vector<uint64_t> LandByHeight;    // work memory: height above, cell below
    std::vector<uint64_t> SortScratch;
    std::vector<uint32_t> HeightRank;
    std::vector<uint64_t> Waiting;
};

/** Floods the land from the ocean basins, lowest cell first. README, "Depressions and basin infill". */
void FloodLand(const SphereMeshData& mesh,
               std::span<const float> thickness,
               std::span<const float> elev_km,
               double sea_level_km,
               FlowWays ways,
               LandFlood& io_flood);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_FLOOD_HPP
