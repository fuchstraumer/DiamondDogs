#include "ErosionAnchor.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace
{
    // The lowest cell of a block gets this share of the correction, against 1 more for the highest.
    constexpr double k_AnchorFloorWeight = 0.1;
    // Below this relief in a block the correction gets more even, until all cells get the same. On a plain the highest cells are
    // bumps of a few metres, and with the whole correction they grew into lumps with square pits between them.
    constexpr double k_AnchorFlatReliefM = 300.0;

    // The share of a cell at above_low_m over the lowest cell of a block with relief_m, before the scale to a mean of 1.
    [[nodiscard]] double AnchorWeight(double above_low_m, double relief_m) noexcept;
}

namespace planet::erosion
{
    FrameBlend BlendAt(std::span<const double> frame_yr, double time_yr)
    {
        const auto nextIt = std::upper_bound(frame_yr.begin(), frame_yr.end(), time_yr);
        const size_t next = std::min(static_cast<size_t>(nextIt - frame_yr.begin()), frame_yr.size() - 1u);
        const size_t before = (next > 0u) ? (next - 1u) : 0u;
        const double gapYr = frame_yr[next] - frame_yr[before];
        const double t = (gapYr > 0.0) ? std::clamp((time_yr - frame_yr[before]) / gapYr, 0.0, 1.0) : 1.0;
        return FrameBlend{ .Before = before, .Next = next, .T = t };
    }

    void AnchorController::Init(const AnchorTarget& target, double uplift_scale)
    {
        Width = target.Width;
        Height = target.Height;
        BlockCells = target.BlockCells;
        BlocksX = (Width + BlockCells - 1) / BlockCells;
        BlocksY = (Height + BlockCells - 1) / BlockCells;
        UpliftScale = uplift_scale;
        PrevMean.assign(static_cast<size_t>(BlocksX * BlocksY), 0.0);
        PrevPlanned.assign(static_cast<size_t>(BlocksX * BlocksY), 0.0);
        Rate.assign(static_cast<size_t>(BlocksX * BlocksY), 0.0);
        CellU.assign(static_cast<size_t>(Width) * static_cast<size_t>(Height), 0.0f);
    }

    void AnchorController::Update(const AnchorTarget& target,
                                  std::span<const float> bed,
                                  std::span<const float> sed,
                                  double now_yr,
                                  double end_yr,
                                  float sea_level_m)
    {
        // Land of the coarse level's end: the same cells in every update.
        const std::vector<float>& finalH = target.FrameH.back();
        const FrameBlend nowT = BlendAt(target.FrameYr, now_yr);
        const FrameBlend endT = BlendAt(target.FrameYr, end_yr);
        const auto targetAt = [&](const FrameBlend& at, size_t i) -> double
        {
            return (static_cast<double>(target.FrameH[at.Before][i]) * (1.0 - at.T)) +
                   (static_cast<double>(target.FrameH[at.Next][i]) * at.T);
        };
        const size_t blockCount = static_cast<size_t>(BlocksX * BlocksY);
        std::vector<double> sum(blockCount, 0.0);
        std::vector<double> planned(blockCount, 0.0);
        std::vector<double> targetNow(blockCount, 0.0);
        std::vector<double> targetEnd(blockCount, 0.0);
        std::vector<int32_t> count(blockCount, 0);
        std::vector<double> lowH(blockCount, std::numeric_limits<double>::infinity());
        std::vector<double> highH(blockCount, -std::numeric_limits<double>::infinity());

        for (int32_t y = 1; y + 1 < Height; ++y)
        {
            for (int32_t x = 1; x + 1 < Width; ++x)
            {
                const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(Width)) + static_cast<size_t>(x);
                if (target.OceanBase[i] >= sea_level_m || finalH[i] <= sea_level_m)
                {
                    continue;
                }

                const size_t b = (static_cast<size_t>(y / BlockCells) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x / BlockCells);
                const double hCell = static_cast<double>(bed[i] + sed[i]);
                sum[b] += hCell;
                planned[b] += target.PlannedM.empty() ? 0.0 : static_cast<double>(target.PlannedM[i]);
                targetNow[b] += targetAt(nowT, i);
                targetEnd[b] += targetAt(endT, i);
                ++count[b];
                lowH[b] = std::min(lowH[b], hCell);
                highH[b] = std::max(highH[b], hCell);
            }
        }

        const int32_t minCount = (BlockCells * BlockCells) / 4;
        double errSum = 0.0;
        double errSq = 0.0;
        int32_t used = 0;

        for (size_t b = 0u; b < blockCount; ++b)
        {
            if (count[b] < minCount)
            {
                Rate[b] = 0.0;
                PrevMean[b] = 0.0;
                PrevPlanned[b] = 0.0;
                continue;
            }

            const double cells = static_cast<double>(count[b]);
            const double mean = sum[b] / cells;
            const double e = mean - (targetNow[b] / cells);
            const double drift = HavePrevious ? (((mean - PrevMean[b] - PrevPlanned[b]) / (now_yr - PrevYr)) - Rate[b]) : 0.0;
            const double plannedMean = planned[b] / cells;
            Rate[b] = std::clamp((((targetEnd[b] / cells) - mean - plannedMean) / (end_yr - now_yr)) - drift, -target.MaxRateMYr, target.MaxRateMYr);
            PrevPlanned[b] = plannedMean;
            PrevMean[b] = mean;
            MaxAbsRate = std::max(MaxAbsRate, std::abs(Rate[b]));
            errSum += e;
            errSq += e * e;
            ++used;
        }

        LastMeanError = (used > 0) ? (errSum / used) : 0.0;
        LastRmsError = (used > 0) ? std::sqrt(errSq / used) : 0.0;
        HavePrevious = true;
        PrevYr = now_yr;
        ++Updates;
        const double toU = (UpliftScale > 0.0) ? (1.0 / UpliftScale) : 0.0;

        // Within a block the correction goes mostly to high ground: weight k_AnchorFloorWeight + (h - low) /
        // (high - low), scaled to a block mean of 1. A uniform correction moved valley floors too and dammed
        // valleys. The block low, span and scale are interpolated between block centres like the rate: taken per
        // block, the weight jumped at block edges and printed the blocks into the terrain as flats and square lakes.
        std::vector<double> norm(blockCount, 0.0);
        for (int32_t y = 1; y + 1 < Height; ++y)
        {
            for (int32_t x = 1; x + 1 < Width; ++x)
            {
                const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(Width)) + static_cast<size_t>(x);
                const size_t b = (static_cast<size_t>(y / BlockCells) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x / BlockCells);
                if (count[b] > 0 && target.OceanBase[i] < sea_level_m && finalH[i] > sea_level_m)
                {
                    const double span = highH[b] - lowH[b];
                    norm[b] += AnchorWeight(static_cast<double>(bed[i] + sed[i]) - lowH[b], span);
                }
            }
        }

        for (size_t b = 0u; b < blockCount; ++b)
        {
            norm[b] = (count[b] > 0) ? (static_cast<double>(count[b]) / norm[b]) : 0.0;
        }

        for (int32_t y = 0; y < Height; ++y)
        {
            const double by = std::clamp(((static_cast<double>(y) + 0.5) / static_cast<double>(BlockCells)) - 0.5, 0.0, static_cast<double>(BlocksY - 1));
            const int32_t y0 = std::min(static_cast<int32_t>(by), BlocksY - 1);
            const int32_t y1 = std::min(y0 + 1, BlocksY - 1);
            const double fy = by - static_cast<double>(y0);
            for (int32_t x = 0; x < Width; ++x)
            {
                const double bx = std::clamp(((static_cast<double>(x) + 0.5) / static_cast<double>(BlockCells)) - 0.5, 0.0, static_cast<double>(BlocksX - 1));
                const int32_t x0 = std::min(static_cast<int32_t>(bx), BlocksX - 1);
                const int32_t x1 = std::min(x0 + 1, BlocksX - 1);
                const double fx = bx - static_cast<double>(x0);
                const double r00 = Rate[(static_cast<size_t>(y0) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x0)];
                const double r10 = Rate[(static_cast<size_t>(y0) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x1)];
                const double r01 = Rate[(static_cast<size_t>(y1) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x0)];
                const double r11 = Rate[(static_cast<size_t>(y1) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x1)];
                const double r = ((1.0 - fy) * (((1.0 - fx) * r00) + (fx * r10))) + (fy * (((1.0 - fx) * r01) + (fx * r11)));
                const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(Width)) + static_cast<size_t>(x);
                const std::array<size_t, 4> corner{
                    (static_cast<size_t>(y0) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x0),
                    (static_cast<size_t>(y0) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x1),
                    (static_cast<size_t>(y1) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x0),
                    (static_cast<size_t>(y1) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x1),
                };
                const std::array<double, 4> bw{ (1.0 - fy) * (1.0 - fx), (1.0 - fy) * fx, fy * (1.0 - fx), fy * fx };
                double wSum = 0.0;
                double low = 0.0;
                double span = 0.0;
                double scale = 0.0;
                for (size_t k = 0u; k < 4u; ++k)
                {
                    if (count[corner[k]] > 0)
                    {
                        wSum += bw[k];
                        low += bw[k] * lowH[corner[k]];
                        span += bw[k] * (highH[corner[k]] - lowH[corner[k]]);
                        scale += bw[k] * norm[corner[k]];
                    }
                }
                double weight = 1.0;
                if (wSum > 1.0e-9)
                {
                    low /= wSum;
                    span /= wSum;
                    scale /= wSum;
                    weight = scale * AnchorWeight(static_cast<double>(bed[i] + sed[i]) - low, span);
                }
                // The weight can be about 10 on a few high cells, so the limit holds for each cell and not only for each block.
                const double cellRate = std::clamp(r * weight, -target.MaxRateMYr, target.MaxRateMYr);
                CellU[i] = static_cast<float>(cellRate * toU);
            }
        }
    }
}

namespace
{
    double AnchorWeight(double above_low_m, double relief_m) noexcept
    {
        const double steep = std::min(relief_m / k_AnchorFlatReliefM, 1.0);
        // A cell that no block counts (a block left out beside a lake) can stand above the range of the blocks around it. Without the
        // upper limit it rose faster the higher it stood, and grew a square ring of hills.
        const double byHeight = k_AnchorFloorWeight + std::clamp(above_low_m / std::max(relief_m, 1.0), 0.0, 1.0);
        return 1.0 + ((byHeight - 1.0) * steep);
    }
}
