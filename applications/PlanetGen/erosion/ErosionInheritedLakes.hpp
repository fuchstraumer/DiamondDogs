#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_INHERITED_LAKES_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_INHERITED_LAKES_HPP
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace planet::erosion
{
    // The lake level of a cell without a lake.
    constexpr float k_NoLakeM = -1.0e30f;

    // The large lakes of the level above, on the blocks of a fine level: one block per cell of the level above.
    struct InheritedLakes
    {
        int32_t BlockCells;
        int32_t BlocksX;
        int32_t BlocksY;
        // The time of each frame since the fine level started. Empty = no lakes.
        std::vector<double> FrameYr;
        // frames x blocks: the top of the rock of the level above, and 1 on the blocks of a large lake and on its rim
        std::vector<std::vector<float>> BedrockM;
        std::vector<std::vector<uint8_t>> Hold;
    };

    // The lakes of one level at one time, as the lake solver gives them (LakeOutputs).
    struct LakeSurface
    {
        int32_t Width;
        int32_t Height;
        std::span<const float> GroundH;
        std::span<const float> Water;
        std::span<const float> State;
    };

    // Returns the water level of each cell of a lake whose deepest point is at least min_depth_m, and k_NoLakeM elsewhere. A
    // smaller lake is a pond that can dry out in a season (erosion README, "Inherited lakes").
    [[nodiscard]] std::vector<float> LargeLakeLevels(const LakeSurface& lakes, double min_depth_m);

    // The level between two frames. When only one of them has the lake, the nearer frame decides.
    [[nodiscard]] float BlendLakeLevel(float before, float next, double t) noexcept;

    // Keeps the basin and the rim of the parent's large lakes. At the end of each window it compares the mean top of the rock in
    // each block with the parent's, and sets the uplift that brings it there at the end of the next window. The relief inside a
    // block and the sediment on the rock are the child's own: with the ground as the target, each new delta pushed the floor
    // down, and the lake swallowed twice the sediment.
    struct LakeBedController
    {
        int32_t Width{ 0 };
        int32_t Height{ 0 };
        double MaxRateMYr{ 0.0 };
        double PrevYr{ 0.0 };
        bool HavePrevious{ false };
        std::vector<double> PrevMean;
        // the mean over each block of Rate and of what lava and sinking ground added in the last window (m/yr)
        std::vector<double> AppliedMean;
        // the correction of each cell (m/yr)
        std::vector<float> Rate;
        // 1 inside a held lake, 0 away from it, with a slope between. The block anchor gives way by this share: it follows the ground
        // and not the rock, and two controllers on one lake floor threw it 148 m off.
        std::vector<float> Share;

        void Init(int32_t width, int32_t height, const InheritedLakes& lakes, double max_rate_m_yr);
        // planned_m is what lava and sinking ground will add to each cell until end_yr. Empty = nothing.
        void Update(const InheritedLakes& lakes, std::span<const float> bed, std::span<const float> planned_m, double now_yr, double end_yr);
    };
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_INHERITED_LAKES_HPP
