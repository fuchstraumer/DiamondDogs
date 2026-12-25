#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_ROCK_CRACKS_HPP
#define DIAMOND_DOGS_PLANET_GEN_ROCK_CRACKS_HPP
#include <cstdint>
#include <span>
#include <vector>

// How cracked the rock at the surface is, from the strain that it saw while it was cold. README, "Cracks".
namespace planet::patch
{
    // One frame of the planet, a value per cell
    struct CrackFrame
    {
        double TimeMy;
        std::span<const float> StrainPerMy;
        std::span<const float> MagmaKm;
        std::span<const float> WornKm;
        std::span<const float> VelEastMmYr;
        std::span<const float> VelNorthMmYr;
    };

    // The strain that broke the rock which is now at the surface of each cell of `cells`. The frames are oldest first, and the last one is now.
    [[nodiscard]] std::vector<float> SurfaceRockStrain(uint32_t healpix_order,
                                                       double radius_km,
                                                       std::span<const CrackFrame> frames,
                                                       std::span<const int32_t> cells);

    // log10 of the joints per metre
    [[nodiscard]] std::vector<float> JointsPerMetreLog10(std::span<const float> strain);

    // The rock of a young mountain belt, 10 joints per metre: from here on the erosion changes nothing.
    inline constexpr float k_BeltJointsLog10 = 1.0f;
}

#endif // !DIAMOND_DOGS_PLANET_GEN_ROCK_CRACKS_HPP
