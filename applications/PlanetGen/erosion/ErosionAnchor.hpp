#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_ANCHOR_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_ANCHOR_HPP
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace planet::erosion
{
    struct FrameBlend
    {
        size_t Before;
        size_t Next;
        double T;
    };

    [[nodiscard]] FrameBlend BlendAt(std::span<const double> frame_yr, double time_yr);

    struct AnchorTarget
    {
        int32_t Width;
        int32_t Height;
        int32_t BlockCells;
        std::span<const double> FrameYr;
        std::span<const std::vector<float>> FrameH;
        // Parent's final surface elevation (bed + sed) for land/ocean classification even when FrameH tracks bedrock only.
        std::span<const float> EndGroundH;
        std::span<const float> OceanBase;
        // Max correction rate (m/yr) clamped at both block and cell level.
        double MaxRateMYr;
        // Anticipated lava + caldera displacement through end_yr (empty = none).
        std::span<const float> PlannedM;
    };

    // Deadbeat block-mean anchor controller (see erosion/README.md); bilinearly interpolates per-block uplift corrections.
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
        std::vector<double> PrevPlanned;
        std::vector<double> Rate;
        // Per-cell correction in UpliftRate units.
        std::vector<float> CellU;
        double MaxAbsRate{ 0.0 };
        double LastMeanError{ 0.0 };
        double LastRmsError{ 0.0 };
        int32_t Updates{ 0 };

        void Init(const AnchorTarget& target, double uplift_scale);
        // counted_sed selects how much sediment enters block means (matches FrameH's rock vs. ground target).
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
