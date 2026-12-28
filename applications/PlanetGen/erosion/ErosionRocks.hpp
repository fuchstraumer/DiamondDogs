#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_ROCKS_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_ROCKS_HPP
#include "geo/Strata.hpp"
#include <array>
#include <cstddef>

namespace planet::erosion
{
    struct RockStrength
    {
        double Erodibility;
        double Diffusivity;
        double TalusDeg;
        double ScreeDeg;
    };

    // 2 families (metamorphic, shale) x 3 grades (slate, gneiss, granulite).
    constexpr size_t k_GradedRockCount = 6u;

    // Applies --rock-contrast pivoted around 0.5 so contrast varies spread without shifting mean erodibility.
    [[nodiscard]] double ContrastedStrength(double erodibility, double rock_contrast) noexcept;

    [[nodiscard]] double CliffAngleDeg(geo::RockFamily family, double patch_deg, double cliff_angles) noexcept;

    // Returns (K_mult, D_mult, tan(talus), tan(scree)).
    [[nodiscard]] std::array<float, 4> RockProps(const RockStrength& rock, double rock_contrast) noexcept;

    [[nodiscard]] std::array<float, 4> FillRockProps(double rock_contrast) noexcept;

    // Ordered as [metamorphic: slate, gneiss, granulite, shale: slate, gneiss, granulite].
    [[nodiscard]] std::array<std::array<float, 4>, k_GradedRockCount> GradedRockProps(double rock_contrast) noexcept;
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_ROCKS_HPP
