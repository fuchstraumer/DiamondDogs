#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_CASCADE_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_CASCADE_HPP
#include "ErosionTypes.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace planet::erosion
{
    // The state of a coarse level at the time where the next level starts.
    struct LevelStart
    {
        std::vector<float> BedrockH;
        std::vector<float> SedimentH;
        std::vector<float> WearH;
        std::vector<float> RockRise;
        std::vector<LavaCell> Lava;
        // Zero on a level without glaciers.
        std::vector<float> IceH;
        // 1 where the cell was ocean, else 0. The next level takes its coastline from it.
        std::vector<float> Ocean;
        // Effective precipitation after orographic FFT when enabled; empty when disabled.
        std::vector<float> PrecipEff;
    };

    struct LevelOutputs
    {
        std::vector<float> BedrockH;
        std::vector<float> SedimentH;
        std::vector<float> DrainArea;
        std::vector<float> WearH;
        std::vector<uint32_t> RockLayer;
        // The state after step RunOptions.RecordFromStep.
        LevelStart NextStart;
        // The time since this level started where the next level starts.
        double NextStartYr;
        // Ground (bed + sediment) from RunOptions.RecordFromStep to the end of the run, with the time of each frame since
        // the level started. ConnectToParent gives these frames to the next level.
        std::vector<double> GroundFrameYr;
        std::vector<std::vector<float>> GroundFrames;
        // Drainage area, sediment flux and packed MFD weights (Common.slang, UnpackMfdByte) at the same times.
        std::vector<std::vector<float>> WaterFrames;
        std::vector<std::vector<float>> SedFluxFrames;
        std::vector<std::vector<std::array<uint32_t, 2>>> RouteFrames;
        // Ice flux (m3/yr) and its own weights at the same times; empty without glaciers or without IceInflow.
        std::vector<std::vector<float>> IceFluxFrames;
        std::vector<std::vector<std::array<uint32_t, 2>>> IceRouteFrames;
        // Effective rain at the same times; empty without orographic rain.
        std::vector<std::vector<float>> RainFrames;
        // Isostatic rise and removed rock since the first level started, at the same times; empty without rebound.
        std::vector<std::vector<float>> ReboundFrames;
        std::vector<std::vector<float>> RemovedFrames;
        // LargeLakeLevels and the top of the rock at the same times; empty when the level solves no lakes.
        std::vector<std::vector<float>> LakeFrames;
        std::vector<std::vector<float>> BedrockFrames;
    };

    // Gives every initial ocean cell a seafloor (shelf, slope, abyss by distance to the coast, never shallower than the
    // input seafloor), and fills MarineSpillH with a Priority-Flood from the ocean cells. The shaders treat a cell as
    // ocean while the current sea level is above its MarineSpillH, so the shore follows the sea-level swing.
    // shape_floor is true on the base level only: a fine level keeps the evolved seafloor of the coarse level.
    void PrepareOceanFloor(PatchData& patch, double shelf_width_km, bool shape_floor);

    // Exact O(N) 2D Euclidean signed distance field (Felzenszwalb & Huttenlocher 2012).
    // In cells, to the coast, which lies half a cell past the last cell centre of each side. Negative on ocean cells,
    // positive on land cells; infinite when the patch has no cell of the other side.
    [[nodiscard]] std::vector<float> ComputeSignedDistanceField(std::span<const float> ocean_base, int32_t width, int32_t height);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_CASCADE_HPP
