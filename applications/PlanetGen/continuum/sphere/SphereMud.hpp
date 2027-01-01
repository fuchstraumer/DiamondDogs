#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_MUD_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_MUD_HPP

#include "SphereTypes.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace continuum::sphere
{

// The whole room in one step. Every cell starts at it, so that the room alone decides.
inline constexpr float k_MostMudShare = 1.0f;

struct MudLaw
{
    double StepMy;
    double SlopeWearPerMy; // of the steepness of the ground, at the rain of today
    double CrustBuoyancy;  // km of height per km of crust
};

// The planet that the mud comes from and goes to. A process that is off has an empty span.
struct MudSurface
{
    std::span<const float> ThicknessKm;
    std::span<const float> AboveSeaKm;
    std::span<const float> OceanState; // 2 floats per cell: on sea floor, the second is the depth of the trench
    std::span<const float> BasinTargetKm;
    std::span<const float> RiverWearKmPerMy;
    std::span<const float> WaveWearKmPerMy;
};

struct MudMap
{
    std::vector<float> RoomShare; // the share of its room that a cell fills in one step
    std::vector<uint32_t> PieceOf;
    std::vector<float> CellShedKm;
    std::vector<double> ShedKm;   // per piece of crust and step
    std::vector<double> RoomKm;
    std::vector<float> ShareOf;
    std::vector<uint32_t> Front;
    float LargestShare;           // in RoomShare
};

/** Wear per My and per km of relief to the neighbours. Rivers cut in proportion to gravity, as in the erosion program. */
[[nodiscard]] double SlopeWearPerMy(const SphereMeshData& mesh, const RunOptions& options) noexcept;
[[nodiscard]] MudLaw MakeMudLaw(const SphereMeshData& mesh, const RunOptions& options, double step_my, double rain) noexcept;

/** Finds the share of its room that each margin cell fills: a piece of crust lays the mud of its own land on its own
 * edges, and only a full one gives to others. README, "Sediment routing". */
void SolveMud(const SphereMeshData& mesh, const MudSurface& surface, const MudLaw& law, MudMap& out_map);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_MUD_HPP
