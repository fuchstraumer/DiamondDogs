#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_ROCK_CRACKS_HPP
#define DIAMOND_DOGS_PLANET_GEN_ROCK_CRACKS_HPP
#include <cstdint>
#include <span>
#include <vector>

// How cracked the rock at the surface is, from the strain that the markers of the planet remember. README,
// "Basement Cracks and Volcanoes".
namespace planet::patch
{
    // log10 of the joints per metre. Crust up to sea_floor_km thick gets the rock of a young belt. The size is a multiple of 8.
    [[nodiscard]] std::vector<float> JointsPerMetreLog10(std::span<const float> cold_strain, std::span<const float> thickness_km, float sea_floor_km);

    // The rock of a young mountain belt, 10 joints per metre: from here on the erosion changes nothing.
    inline constexpr float k_BeltJointsLog10 = 1.0f;
}

#endif // !DIAMOND_DOGS_PLANET_GEN_ROCK_CRACKS_HPP
