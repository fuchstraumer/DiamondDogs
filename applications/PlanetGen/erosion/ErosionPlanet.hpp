#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_PLANET_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_PLANET_HPP

namespace planet
{
    struct PlanetConstants;
}

namespace planet::erosion
{
    // The options store the river numbers for Earth. These return them for another planet (README, "Planet
    // and Gravity Scaling").
    [[nodiscard]] double RiverK(double base_k, double stream_n, const PlanetConstants& world) noexcept;
    [[nodiscard]] double RiverDepositionG(double deposition_g, double stream_n, const PlanetConstants& world) noexcept;
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_PLANET_HPP
