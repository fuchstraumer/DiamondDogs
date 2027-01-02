#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_SEA_MUD_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_SEA_MUD_HPP

#include "SphereTypes.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace continuum::sphere
{

struct LandFlood;

// Nothing rides on the floor of such a sea. Ocean.slang, SeaMudStepCS.
inline constexpr float k_ClosedSea = -1.0f;

/** The mud that the rivers bring to the deep sea. The vectors keep their memory from one solve to the next. */
struct SeaMudMap
{
    std::vector<float> SourceKmPerMy; // per cell of the sea floor, k_ClosedSea in a closed sea
    std::vector<double> LoadKm;       // mud that passes through each cell in one step
    std::vector<int32_t> FanNbrs;     // 4 per fan cell
    std::vector<float> FanLoadKm;     // per fan cell, the sum over its mesh cells
    std::vector<float> FanNextKm;
    std::vector<float> FanSeaCells;
    std::vector<uint8_t> IsOpen;      // sea floor of an ocean
    std::vector<uint32_t> Sea;        // the cells of one sea
};

[[nodiscard]] bool HasSeaMud(const RunOptions& options) noexcept;

/** Carries the share of the mud that leaves the shelves down the rivers and over the shelf to the sea floor, and
 * spreads it there in a fan. A closed sea gets none: what its rivers bring lies on its margins. receiver is the cell that each cell drains to. README, "Coast ranges from trench mud". */
void SolveSeaMud(const SphereMeshData& mesh,
                 const LandFlood& flood,
                 std::span<const uint32_t> receiver,
                 std::span<const float> shed_km,
                 double step_my,
                 SeaMudMap& io_map);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_SEA_MUD_HPP
