#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_WAVES_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_WAVES_HPP

#include "SphereTypes.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace continuum::sphere
{

struct WaveLaw
{
    double RetreatKmPerMy; // how fast a coast of rock goes back in open sea
    double BaseKm;         // waves wear rock down to this depth
    double ShelterKm;      // waves lose 1 - 1/e of their strength over this much shallow sea
};

struct WaveMap
{
    std::vector<float> Strength; // 1 in deep open sea, less over shallow sea, 0 on land and in lakes
    std::vector<float> WearKmPerMy;
};

[[nodiscard]] bool HasWaves(const RunOptions& options) noexcept;
[[nodiscard]] WaveLaw MakeWaveLaw(const RunOptions& options) noexcept;

/** Finds how much rock the waves take from each cell: its coasts go back, down to the wave base. README, "Waves". */
void SolveWaves(const SphereMeshData& mesh,
                std::span<const float> above_sea_km,
                std::span<const uint8_t> connected_ocean,
                const WaveLaw& law,
                WaveMap& out_map);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_WAVES_HPP
