#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_ROCKS_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_ROCKS_HPP
#include "geo/Strata.hpp"
#include <array>
#include <cstddef>

// The strength of rocks, as the shaders take it (README, "Rock layers move with the rock" and "Basement rock by depth").
namespace planet::erosion
{
    struct RockStrength
    {
        double Erodibility;
        double Diffusivity;
        double TalusDeg;
        double ScreeDeg;
    };

    // Two families change with depth, metamorphic rock and shale, and each has three grades: slate, gneiss, granulite.
    constexpr size_t k_GradedRockCount = 6u;

    // The strength of a rock (K multiplier) after --rock-contrast: an exponent around the middle rock, which keeps its strength. So
    // the contrast sets how much the rocks differ, and --base-k sets how fast the land wears.
    [[nodiscard]] double ContrastedStrength(double erodibility, double rock_contrast) noexcept;

    // The steepest angle of a rock in place, between the angle of the patch (dial 0) and our research table (dial 1).
    [[nodiscard]] double CliffAngleDeg(geo::RockFamily family, double patch_deg, double cliff_angles) noexcept;

    // K multiplier, D multiplier, tangent of the talus angle, tangent of the scree angle.
    [[nodiscard]] std::array<float, 4> RockProps(const RockStrength& rock, double rock_contrast) noexcept;

    // Young sand and mud in a basin: the middle of sandstone and shale in the rock table of the patch tool.
    [[nodiscard]] std::array<float, 4> FillRockProps(double rock_contrast) noexcept;

    // The grades of metamorphic rock, then those of shale.
    [[nodiscard]] std::array<std::array<float, 4>, k_GradedRockCount> GradedRockProps(double rock_contrast) noexcept;
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_ROCKS_HPP
