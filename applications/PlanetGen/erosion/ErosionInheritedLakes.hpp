#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_INHERITED_LAKES_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_INHERITED_LAKES_HPP
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace planet::erosion
{
    constexpr float k_NoLakeM = -1.0e30f;

    // Parent large-lake bedrock and mask history sampled on coarse-cell blocks (empty FrameYr = no lakes).
    struct InheritedLakes
    {
        int32_t BlockCells;
        int32_t BlocksX;
        int32_t BlocksY;
        std::vector<double> FrameYr;
        std::vector<std::vector<float>> BedrockM;
        std::vector<std::vector<uint8_t>> Hold;
    };

    struct LakeSurface
    {
        int32_t Width;
        int32_t Height;
        std::span<const float> GroundH;
        std::span<const float> Water;
        std::span<const float> State;
    };

    // Returns water level for lakes deeper than min_depth_m, and k_NoLakeM elsewhere.
    [[nodiscard]] std::vector<float> LargeLakeLevels(const LakeSurface& lakes, double min_depth_m);

    [[nodiscard]] float BlendLakeLevel(float before, float next, double t) noexcept;

    // Tracks parent bedrock height on inherited lakes and rims so child deltas fill basins without pushing floors down.
    struct LakeBedController
    {
        int32_t Width{ 0 };
        int32_t Height{ 0 };
        double MaxRateMYr{ 0.0 };
        double PrevYr{ 0.0 };
        bool HavePrevious{ false };
        std::vector<double> PrevMean;
        std::vector<double> AppliedMean;
        std::vector<float> Rate;
        // Blend weight [0, 1] used to suppress AnchorController inside held lakes.
        std::vector<float> Share;

        void Init(int32_t width, int32_t height, const InheritedLakes& lakes, double max_rate_m_yr);
        // planned_m is anticipated lava + caldera displacement through end_yr (empty = none).
        void Update(const InheritedLakes& lakes, std::span<const float> bed, std::span<const float> planned_m, double now_yr, double end_yr);
    };
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_INHERITED_LAKES_HPP
