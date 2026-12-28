#pragma once
#ifndef DIAMOND_DOGS_TESTS_PLANET_EROSION_TEST_TERRAIN_HPP
#define DIAMOND_DOGS_TESTS_PLANET_EROSION_TEST_TERRAIN_HPP
#include <cstdint>
#include <vector>

namespace test_terrain
{

struct Terrain
{
    int32_t Width;
    int32_t Height;
    std::vector<float> GroundH;
    std::vector<float> SedimentH;
    std::vector<float> IceH;
    // 1 on the border and below sea level
    std::vector<uint8_t> IsSeed;
    std::vector<float> WaterSource;
    std::vector<uint32_t> RockLayer;
    std::vector<uint32_t> StrataIndex;
    std::vector<uint32_t> FillIndex;
    std::vector<uint8_t> PrevOutlet;
};

// A small random terrain. The seed also selects its character: heights on a coarse step (flats and equal saddles), steps
// of a float ulp (near ties), a dry climate, ice, walls on the border, and the grid size.
[[nodiscard]] Terrain MakeTerrain(uint32_t seed);

}

#endif // !DIAMOND_DOGS_TESTS_PLANET_EROSION_TEST_TERRAIN_HPP
