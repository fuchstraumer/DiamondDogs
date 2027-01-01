#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_ARC_PAUSES_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_ARC_PAUSES_HPP

#include "math/BatchDouble.hpp"
#include <array>
#include <cstdint>

namespace continuum::sphere
{

inline constexpr int32_t k_ArcPauseWaves = 24;

// Which stretches of the arcs get much lava: a sum of waves with random ways and phases
struct ArcPauses
{
    std::array<double, k_ArcPauseWaves> WaveX; // radians per planet radius
    std::array<double, k_ArcPauseWaves> WaveY;
    std::array<double, k_ArcPauseWaves> WaveZ;
    std::array<double, k_ArcPauseWaves> Phase;
    double Strength; // 0 = lava everywhere, 1 = full pauses
    double PerMean;  // 1 over the mean share of an arc that flares up
};

[[nodiscard]] ArcPauses MakeArcPauses(double radius_km, double strength, uint32_t seed) noexcept;
/** Returns how much lava the arcs at four unit directions get: 1 - Strength where they rest, and as much more where they flare
 * up that the mean over many planets is 1. */
[[nodiscard]] math::Batch<double, 4> ArcSupplyAt(const ArcPauses& pauses,
                                                 math::Batch<double, 4> x,
                                                 math::Batch<double, 4> y,
                                                 math::Batch<double, 4> z) noexcept;

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_ARC_PAUSES_HPP
