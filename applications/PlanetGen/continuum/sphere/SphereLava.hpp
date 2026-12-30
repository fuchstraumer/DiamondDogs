#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_LAVA_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_LAVA_HPP

#include "math/MathDouble.hpp"
#include <span>
#include <vector>

namespace continuum::sphere
{
    struct SphereMeshData;

    // The planet at the start of an eruption, one value per cell
    struct LavaGround
    {
        std::span<const float> HeightKm;
        std::span<const float> ThicknessKm;
        std::span<const float> TraitMass;
    };

    /** The volume of the flood basalt at this vent: most_km3 times a share that follows from the place (README, "Flood basalts"). */
    [[nodiscard]] double FloodLavaVolumeKm3(const math::Double3& vent, double most_km3) noexcept;
    /** Lays a flood basalt of volume_km3 on the ground: a few flows, one after the other, from cracks along weak crust. */
    void LayFloodLava(const SphereMeshData& mesh,
                      const LavaGround& ground,
                      const math::Double3& vent,
                      double volume_km3,
                      std::vector<float>& out_lava_km);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_LAVA_HPP
