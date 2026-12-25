#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_ANCHOR_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_ANCHOR_HPP
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace planet::erosion
{
    // Two frames of a coarse path and the weight of the second at a time.
    struct FrameBlend
    {
        size_t Before;
        size_t Next;
        double T;
    };

    [[nodiscard]] FrameBlend BlendAt(std::span<const double> frame_yr, double time_yr);

    // The coarse level's path that a fine level follows.
    struct AnchorTarget
    {
        int32_t Width;
        int32_t Height;
        int32_t BlockCells;
        std::span<const double> FrameYr;
        std::span<const std::vector<float>> FrameH;
        // The coarse level's ground at the end: a cell under the sea there is not land. FrameH can leave silt out, this never does.
        std::span<const float> EndGroundH;
        std::span<const float> OceanBase;
        // no correction of a block or of a cell is faster than this
        double MaxRateMYr;
        // Metres that lava will add to each cell until end_yr. Empty = none.
        std::span<const float> PlannedM;
    };

    // Block-mean anchoring (erosion README, "Block-mean anchoring"). At the end of each window the host reads the terrain,
    // takes the land mean height of each block, and sets a U correction per block that brings it to the coarse level's
    // height at the end of the next window, and cancels the drift that it measured in the last window (deadbeat). Bilinear
    // weights between block centres spread the correction over the cells.
    // counted_sed is the silt that the means count, as FrameH does: all of sed, or a share of it (README, "The anchor follows the rock").
    struct AnchorController
    {
        int32_t Width{ 0 };
        int32_t Height{ 0 };
        int32_t BlockCells{ 0 };
        int32_t BlocksX{ 0 };
        int32_t BlocksY{ 0 };
        double PrevYr{ 0.0 };
        double UpliftScale{ 0.0 };
        bool HavePrevious{ false };
        std::vector<double> PrevMean;
        // the block mean of PlannedM of the last update
        std::vector<double> PrevPlanned;
        std::vector<double> Rate;
        // the correction of each cell, in the units of UpliftRate
        std::vector<float> CellU;
        double MaxAbsRate{ 0.0 };
        double LastMeanError{ 0.0 };
        double LastRmsError{ 0.0 };
        int32_t Updates{ 0 };

        void Init(const AnchorTarget& target, double uplift_scale);
        void Update(const AnchorTarget& target,
                    std::span<const float> bed,
                    std::span<const float> sed,
                    std::span<const float> counted_sed,
                    double now_yr,
                    double end_yr,
                    float sea_level_m);
    };
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_ANCHOR_HPP
