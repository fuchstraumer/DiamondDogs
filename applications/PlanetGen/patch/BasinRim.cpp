#include "BasinRim.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

namespace
{
    // The ridge is a part of a planet cell wide: flat out to the first distance from its line, gone at the second.
    constexpr double k_FlatCells = 0.12;
    constexpr double k_FootCells = 0.5;
    // A rim is one or two planet cells wide.
    constexpr double k_ReachCells = 2.0;

    struct Reach
    {
        // steps to the nearest mask pixel, or -1 beyond the reach
        std::vector<int32_t> Steps;
        // that mask pixel
        std::vector<int32_t> Source;
    };

    [[nodiscard]] Reach ReachFrom(int32_t width, int32_t height, std::span<const uint8_t> mask, int32_t reach_px);
}

namespace planet::patch
{
    int32_t RestoreBasinRims(int32_t width,
                             int32_t height,
                             double cell_px,
                             std::span<const uint8_t> ocean_mask,
                             std::span<const uint8_t> basin_mask,
                             std::span<const float> rim_m,
                             std::span<float> io_start_m)
    {
        const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);

        if (width <= 0 || height <= 0 || cell_px <= 0.0 || ocean_mask.size() != count || basin_mask.size() != count ||
            rim_m.size() != count || io_start_m.size() != count)
        {
            return 0;
        }

        const int32_t reachPx = static_cast<int32_t>(std::ceil(k_ReachCells * cell_px));
        const Reach fromOcean = ReachFrom(width, height, ocean_mask, reachPx);
        const Reach fromBasin = ReachFrom(width, height, basin_mask, reachPx);
        const float flatPx = static_cast<float>(std::max(k_FlatCells * cell_px, 1.0));
        const float footPx = std::max(static_cast<float>(k_FootCells * cell_px), flatPx + 1.0f);
        int32_t raised = 0;

        for (size_t i = 0u; i < count; ++i)
        {
            if (fromOcean.Steps[i] < 0 || fromBasin.Steps[i] < 0)
            {
                continue;
            }

            const float rim = rim_m[static_cast<size_t>(fromBasin.Source[i])];
            // The line of the ridge is as far from the ocean as from the basin.
            const float offLine = 0.5f * static_cast<float>(std::abs(fromOcean.Steps[i] - fromBasin.Steps[i]));

            if (io_start_m[i] >= rim || offLine >= footPx)
            {
                continue;
            }

            const float t = std::clamp((footPx - offLine) / (footPx - flatPx), 0.0f, 1.0f);
            io_start_m[i] = std::lerp(io_start_m[i], rim, t * t * (3.0f - (2.0f * t)));
            ++raised;
        }

        return raised;
    }
}

namespace
{
    Reach ReachFrom(int32_t width, int32_t height, std::span<const uint8_t> mask, int32_t reach_px)
    {
        // edge neighbours first
        constexpr std::array<int32_t, 8> k_Dx{ -1, 1, 0, 0, -1, 1, -1, 1 };
        constexpr std::array<int32_t, 8> k_Dy{ 0, 0, -1, 1, -1, -1, 1, 1 };
        Reach reach
        {
            .Steps = std::vector<int32_t>(mask.size(), -1),
            .Source = std::vector<int32_t>(mask.size(), -1),
        };
        std::vector<int32_t> front;
        std::vector<int32_t> next;

        for (size_t i = 0u; i < mask.size(); ++i)
        {
            if (mask[i] != 0u)
            {
                reach.Steps[i] = 0;
                reach.Source[i] = static_cast<int32_t>(i);
                front.push_back(static_cast<int32_t>(i));
            }
        }

        for (int32_t step = 1; step <= reach_px && !front.empty(); ++step)
        {
            // steps with 4 and with 8 neighbours take turns, so equal steps lie nearly on a circle
            const size_t neighborCount = (step % 2 == 1) ? 4u : 8u;
            next.clear();

            for (const int32_t cell : front)
            {
                const int32_t x = cell % width;
                const int32_t y = cell / width;
                bool hasOpenCorner = false;

                for (size_t k = 0u; k < k_Dx.size(); ++k)
                {
                    const int32_t nx = x + k_Dx[k];
                    const int32_t ny = y + k_Dy[k];

                    if (nx < 0 || ny < 0 || nx >= width || ny >= height)
                    {
                        continue;
                    }

                    const size_t other = (static_cast<size_t>(ny) * static_cast<size_t>(width)) + static_cast<size_t>(nx);

                    if (reach.Steps[other] >= 0)
                    {
                        continue;
                    }

                    if (k < neighborCount)
                    {
                        reach.Steps[other] = step;
                        reach.Source[other] = reach.Source[static_cast<size_t>(cell)];
                        next.push_back(static_cast<int32_t>(other));
                    }
                    else
                    {
                        hasOpenCorner = true;
                    }
                }

                if (hasOpenCorner)
                {
                    next.push_back(cell);
                }
            }

            std::swap(front, next);
        }

        return reach;
    }
}
