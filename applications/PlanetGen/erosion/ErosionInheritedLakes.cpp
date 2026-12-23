#include "ErosionInheritedLakes.hpp"
#include "ErosionAnchor.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace
{
    // LakeOutputs.State
    constexpr float k_OpenLake = 1.0f;
    constexpr float k_ClosedLake = 2.0f;

    // The block before and after a cell on one axis, by their centres, and the weight of the second.
    struct BlockLerp
    {
        int32_t First;
        int32_t Second;
        double T;
    };

    [[nodiscard]] BlockLerp BlocksAt(int32_t cell, int32_t block_cells, int32_t blocks);
    [[nodiscard]] std::vector<double> BlockMeans(const planet::erosion::InheritedLakes& lakes, int32_t width, int32_t height, std::span<const float> field);
    // Bilinear between the block centres.
    void SpreadBlocks(const planet::erosion::InheritedLakes& lakes, int32_t width, int32_t height, std::span<const double> blocks, std::span<float> out_cells);
}

namespace planet::erosion
{
    std::vector<float> LargeLakeLevels(const LakeSurface& lakes, double min_depth_m)
    {
        const size_t count = lakes.State.size();
        std::vector<float> level(count, k_NoLakeM);
        std::vector<uint8_t> seen(count, 0u);
        std::vector<int32_t> cells;

        for (size_t start = 0u; start < count; ++start)
        {
            const float state = lakes.State[start];

            if ((seen[start] != 0u) || ((state != k_OpenLake) && (state != k_ClosedLake)))
            {
                continue;
            }

            cells.assign(1u, static_cast<int32_t>(start));
            seen[start] = 1u;
            float lowest = std::numeric_limits<float>::infinity();
            float highest = -std::numeric_limits<float>::infinity();
            float deepest = 0.0f;

            for (size_t next = 0u; next < cells.size(); ++next)
            {
                const int32_t cell = cells[next];
                const float ground = lakes.GroundH[static_cast<size_t>(cell)];
                lowest = std::min(lowest, ground);
                highest = std::max(highest, ground);
                deepest = std::max(deepest, lakes.Water[static_cast<size_t>(cell)] - ground);
                const int32_t x = cell % lakes.Width;
                const int32_t y = cell / lakes.Width;

                for (int32_t ny = std::max(y - 1, 0); ny <= std::min(y + 1, lakes.Height - 1); ++ny)
                {
                    for (int32_t nx = std::max(x - 1, 0); nx <= std::min(x + 1, lakes.Width - 1); ++nx)
                    {
                        const size_t beside = (static_cast<size_t>(ny) * static_cast<size_t>(lakes.Width)) + static_cast<size_t>(nx);

                        if ((seen[beside] == 0u) && (lakes.State[beside] == state))
                        {
                            seen[beside] = 1u;
                            cells.push_back(static_cast<int32_t>(beside));
                        }
                    }
                }
            }

            // The solver's surface of a closed lake is the rim of its basin. The water reaches up to its highest wet cell.
            const bool closed = state == k_ClosedLake;
            const float depth = closed ? (highest - lowest) : deepest;

            if (static_cast<double>(depth) < min_depth_m)
            {
                continue;
            }

            for (const int32_t cell : cells)
            {
                level[static_cast<size_t>(cell)] = closed ? highest : lakes.Water[static_cast<size_t>(cell)];
            }
        }

        return level;
    }

    float BlendLakeLevel(float before, float next, double t) noexcept
    {
        if ((before != k_NoLakeM) && (next != k_NoLakeM))
        {
            return static_cast<float>((static_cast<double>(before) * (1.0 - t)) + (static_cast<double>(next) * t));
        }

        return (t < 0.5) ? before : next;
    }

    void LakeBedController::Init(int32_t width, int32_t height, const InheritedLakes& lakes, double max_rate_m_yr)
    {
        Width = width;
        Height = height;
        MaxRateMYr = max_rate_m_yr;
        PrevMean.assign(static_cast<size_t>(lakes.BlocksX) * static_cast<size_t>(lakes.BlocksY), 0.0);
        AppliedMean.assign(PrevMean.size(), 0.0);
        Rate.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0.0f);
        Share.assign(Rate.size(), 0.0f);
    }

    void LakeBedController::Update(const InheritedLakes& lakes,
                                   std::span<const float> bed,
                                   std::span<const float> planned_m,
                                   double now_yr,
                                   double end_yr)
    {
        const FrameBlend at = BlendAt(lakes.FrameYr, end_yr);
        const std::vector<double> mean = BlockMeans(lakes, Width, Height, bed);
        const std::vector<double> planned = planned_m.empty() ? std::vector<double>(mean.size(), 0.0) : BlockMeans(lakes, Width, Height, planned_m);
        std::vector<double> blockRate(mean.size(), 0.0);
        std::vector<double> blockShare(mean.size(), 0.0);

        for (size_t b = 0u; b < mean.size(); ++b)
        {
            const bool held = ((at.T < 0.5) ? lakes.Hold[at.Before][b] : lakes.Hold[at.Next][b]) != 0u;

            if (!held)
            {
                continue;
            }

            blockShare[b] = 1.0;
            const double target = (static_cast<double>(lakes.BedrockM[at.Before][b]) * (1.0 - at.T)) + (static_cast<double>(lakes.BedrockM[at.Next][b]) * at.T);
            // What the rock does without the controller goes on as in the last window.
            const double drift = HavePrevious ? (((mean[b] - PrevMean[b]) / (now_yr - PrevYr)) - AppliedMean[b]) : 0.0;
            blockRate[b] = std::clamp(((target - mean[b] - planned[b]) / (end_yr - now_yr)) - drift, -MaxRateMYr, MaxRateMYr);
        }

        SpreadBlocks(lakes, Width, Height, blockRate, Rate);
        SpreadBlocks(lakes, Width, Height, blockShare, Share);
        AppliedMean = BlockMeans(lakes, Width, Height, Rate);

        for (size_t b = 0u; b < AppliedMean.size(); ++b)
        {
            AppliedMean[b] += planned[b] / (end_yr - now_yr);
        }

        PrevMean = mean;
        PrevYr = now_yr;
        HavePrevious = true;
    }
}

namespace
{
    BlockLerp BlocksAt(int32_t cell, int32_t block_cells, int32_t blocks)
    {
        const double s = std::clamp(((static_cast<double>(cell) + 0.5) / static_cast<double>(block_cells)) - 0.5, 0.0, static_cast<double>(blocks - 1));
        const int32_t first = static_cast<int32_t>(s);
        return BlockLerp{ .First = first, .Second = std::min(first + 1, blocks - 1), .T = s - static_cast<double>(first) };
    }

    std::vector<double> BlockMeans(const planet::erosion::InheritedLakes& lakes, int32_t width, int32_t height, std::span<const float> field)
    {
        std::vector<double> sum(static_cast<size_t>(lakes.BlocksX) * static_cast<size_t>(lakes.BlocksY), 0.0);
        std::vector<int32_t> count(sum.size(), 0);

        for (int32_t y = 0; y < height; ++y)
        {
            for (int32_t x = 0; x < width; ++x)
            {
                const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x);
                const size_t block = (static_cast<size_t>(y / lakes.BlockCells) * static_cast<size_t>(lakes.BlocksX)) + static_cast<size_t>(x / lakes.BlockCells);
                sum[block] += static_cast<double>(field[i]);
                ++count[block];
            }
        }

        for (size_t block = 0u; block < sum.size(); ++block)
        {
            sum[block] /= static_cast<double>(count[block]);
        }

        return sum;
    }

    void SpreadBlocks(const planet::erosion::InheritedLakes& lakes, int32_t width, int32_t height, std::span<const double> blocks, std::span<float> out_cells)
    {
        for (int32_t y = 0; y < height; ++y)
        {
            const BlockLerp row = BlocksAt(y, lakes.BlockCells, lakes.BlocksY);
            const double* above = blocks.data() + (static_cast<size_t>(row.First) * static_cast<size_t>(lakes.BlocksX));
            const double* below = blocks.data() + (static_cast<size_t>(row.Second) * static_cast<size_t>(lakes.BlocksX));

            for (int32_t x = 0; x < width; ++x)
            {
                const BlockLerp column = BlocksAt(x, lakes.BlockCells, lakes.BlocksX);
                const double top = std::lerp(above[column.First], above[column.Second], column.T);
                const double bottom = std::lerp(below[column.First], below[column.Second], column.T);
                out_cells[(static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x)] = static_cast<float>(std::lerp(top, bottom, row.T));
            }
        }
    }
}
