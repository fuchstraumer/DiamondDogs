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
    // Coarse-level snapshot captured at the child level's start timestamp.
    struct LevelStart
    {
        std::vector<float> BedrockH;
        std::vector<float> SedimentH;
        std::vector<float> WearH;
        std::vector<float> RockRise;
        std::vector<LavaCell> Lava;
        std::vector<float> IceH;
        // 1 = ocean, 0 = land; inherited by child levels as their initial coastline.
        std::vector<float> Ocean;
        std::vector<float> PrecipEff;
    };

    struct LevelOutputs
    {
        std::vector<float> BedrockH;
        std::vector<float> SedimentH;
        std::vector<float> DrainArea;
        std::vector<float> WearH;
        std::vector<uint32_t> RockLayer;
        LevelStart NextStart;
        double NextStartYr;
        // Time series recorded from RunOptions::RecordFromStep to run end for ConnectToParent().
        std::vector<double> GroundFrameYr;
        std::vector<std::vector<float>> GroundFrames;
        std::vector<std::vector<float>> WaterFrames;
        std::vector<std::vector<float>> SedFluxFrames;
        // Packed MFD weights (Common.slang UnpackMfdByte).
        std::vector<std::vector<std::array<uint32_t, 2>>> RouteFrames;
        std::vector<std::vector<float>> IceFluxFrames;
        std::vector<std::vector<std::array<uint32_t, 2>>> IceRouteFrames;
        std::vector<std::vector<float>> RainFrames;
        std::vector<std::vector<float>> ReboundFrames;
        std::vector<std::vector<float>> RemovedFrames;
        std::vector<std::vector<float>> LakeFrames;
        std::vector<std::vector<float>> BedrockFrames;
    };

    // Computes MarineSpillH via Priority-Flood; if shape_floor is true (base level only), synthesizes
    // shelf/slope/abyss bathymetry without shallowing deeper input trenches.
    void PrepareOceanFloor(PatchData& patch, double shelf_width_km, bool shape_floor);

    // Exact O(N) 2D Euclidean SDF (Felzenszwalb & Huttenlocher 2012) in cells to the half-cell coastline
    // (negative in ocean, positive on land, +-inf if single-sided).
    [[nodiscard]] std::vector<float> ComputeSignedDistanceField(std::span<const float> ocean_base, int32_t width, int32_t height);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_CASCADE_HPP
