#include "BasinRim.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <limits>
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

        const math::IntVector8 noStep = math::IntVector8::Replicate(-1);
        const math::IntVector8 firstCell = math::IntVector8::Zero();
        const math::FloatVector8 foot = math::FloatVector8::Replicate(footPx);
        const math::FloatVector8 slope = math::FloatVector8::Replicate(footPx - flatPx);
        const math::FloatVector8 largest = math::FloatVector8::Replicate(std::numeric_limits<float>::max());
        const math::FloatVector8 zero = math::FloatVector8::Zero();
        const math::FloatVector8 half = math::FloatVector8::Replicate(0.5f);
        const math::FloatVector8 one = math::FloatVector8::Replicate(1.0f);
        const math::FloatVector8 two = math::FloatVector8::Replicate(2.0f);
        const math::FloatVector8 three = math::FloatVector8::Replicate(3.0f);

        // a padded cell of the last group is beyond the reach, so it stays as it is
        math::Int32x8 tailOceanSteps{};
        math::Int32x8 tailBasinSteps{};
        math::Int32x8 tailSource{};
        math::Float32x8 tailStart{};
        tailOceanSteps.values.fill(-1);

        for (size_t i = 0u; i < count; i += 8u)
        {
            const size_t rest = std::min<size_t>(count - i, 8u);
            const int32_t* oceanPtr = &fromOcean.Steps[i];
            const int32_t* basinPtr = &fromBasin.Steps[i];
            const int32_t* sourcePtr = &fromBasin.Source[i];
            float* ioPtr = &io_start_m[i];

            if (rest < 8u)
            {
                std::copy_n(oceanPtr, rest, tailOceanSteps.values.begin());
                std::copy_n(basinPtr, rest, tailBasinSteps.values.begin());
                std::copy_n(sourcePtr, rest, tailSource.values.begin());
                std::copy_n(ioPtr, rest, tailStart.values.begin());
                oceanPtr = tailOceanSteps.values.data();
                basinPtr = tailBasinSteps.values.data();
                sourcePtr = tailSource.values.data();
                ioPtr = tailStart.values.data();
            }

            const math::IntVector8 oceanSteps = math::IntVector8::Load(oceanPtr);
            const math::IntVector8 basinSteps = math::IntVector8::Load(basinPtr);
            const math::VectorMask8 isNear =
                oceanSteps.CompareGreater(noStep) & basinSteps.CompareGreater(noStep);

            // most cells are far from one of the two
            if (isNear.LaneBits() == 0u)
            {
                continue;
            }

            // a cell beyond the reach has no source, and reads cell 0 for nothing
            const math::FloatVector8 rim =
                math::FloatVector8::Gather(rim_m.data(), math::IntVector8::Load(sourcePtr).Max(firstCell));
            const math::FloatVector8 start = math::FloatVector8::Load(ioPtr);
            // The line of the ridge is as far from the ocean as from the basin.
            const math::FloatVector8 offLine =
                half * math::FloatVector8::FromInt(oceanSteps - basinSteps).Abs();
            const math::VectorMask8 isRaised =
                isNear & ~start.CompareGreaterOrEqual(rim) & ~offLine.CompareGreaterOrEqual(foot);
            const math::FloatVector8 t = ((foot - offLine) / slope).Max(zero).Min(one);
            const math::FloatVector8 ease = t * t * (three - (two * t));

            // std::lerp(start, rim, ease) for start < rim
            const math::VectorMask8 crossesZero =
                start.CompareLessOrEqual(zero) & rim.CompareGreaterOrEqual(zero);
            const math::FloatVector8 across = ease.MultiplyAdd(rim, (one - ease) * start);
            const math::FloatVector8 along =
                math::Select(ease.CompareEqual(one), ease.MultiplyAdd(rim - start, start).Min(rim), rim);
            const math::VectorMask8 isFinite =
                start.Abs().CompareLessOrEqual(largest) & rim.Abs().CompareLessOrEqual(largest);
            math::Select(isRaised, start, math::Select(crossesZero, along, across)).Store(ioPtr);
            const uint32_t oddBits = (isRaised & ~isFinite).LaneBits();

            if (oddBits != 0u)
            {
                math::Float32x8 from{};
                math::Float32x8 to{};
                math::Float32x8 at{};
                start.Store(from);
                rim.Store(to);
                ease.Store(at);

                for (uint32_t bits = oddBits; bits != 0u; bits &= bits - 1u)
                {
                    const int32_t lane = std::countr_zero(bits);
                    ioPtr[lane] = std::lerp(from[lane], to[lane], at[lane]);
                }
            }

            raised += std::popcount(isRaised.LaneBits());
        }

        // a group that raised nothing left the copy as it was
        if (count % 8u != 0u)
        {
            const size_t done = count - (count % 8u);
            std::copy_n(tailStart.values.begin(), count - done, &io_start_m[done]);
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
