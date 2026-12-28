#include "ErosionAnchor.hpp"
#include "math/MathDouble.hpp"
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
    using math::DoubleMatrix;
    using math::DoubleVector;
    using math::IntVector4;
    using math::VectorMaskD;

    constexpr int32_t k_Lanes = 4;

    // The lowest cell of a block gets this share of the correction, against 1 more for the highest.
    constexpr double k_AnchorFloorWeight = 0.1;
    // Below this relief in a block the correction gets more even, until all cells get the same. On a plain the highest cells are
    // bumps of a few metres, and with the whole correction they grew into lumps with square pits between them.
    constexpr double k_AnchorFlatReliefM = 300.0;

    // The share of a cell at above_low_m over the lowest cell of a block with relief_m, before the scale to a mean of 1.
    [[nodiscard]] double AnchorWeight(double above_low_m, double relief_m) noexcept;
    [[nodiscard]] DoubleVector AnchorWeight4(DoubleVector above_low_m, DoubleVector relief_m) noexcept;
    // Returns cells 0 to 3 of one row of four neighbouring blocks: row j holds cell j, and lane l block l.
    [[nodiscard]] DoubleMatrix LoadFourBlocks(const float* cells, int32_t block_cells) noexcept;
    // Rounds each lane to float, so that a sum of two floats has the bits of the float sum.
    [[nodiscard]] DoubleVector RoundedToFloat(DoubleVector value) noexcept;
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
                                  std::span<const float> counted_sed,
                                  double now_yr,
                                  double end_yr,
                                  float sea_level_m)
    {
        // Land of the coarse level's end: the same cells in every update.
        const std::span<const float> finalH = target.EndGroundH;
        const FrameBlend nowT = BlendAt(target.FrameYr, now_yr);
        const FrameBlend endT = BlendAt(target.FrameYr, end_yr);
        const auto targetAt = [&](const FrameBlend& at, size_t i) -> double
        {
            return (static_cast<double>(target.FrameH[at.Before][i]) * (1.0 - at.T)) +
                   (static_cast<double>(target.FrameH[at.Next][i]) * at.T);
        };
        const size_t blockCount = static_cast<size_t>(BlocksX * BlocksY);
        // room for a whole group of lanes at the last block
        const size_t paddedCount = (blockCount + 3u) & ~static_cast<size_t>(3u);
        std::vector<double> sum(paddedCount, 0.0);
        std::vector<double> planned(paddedCount, 0.0);
        std::vector<double> targetNow(paddedCount, 0.0);
        std::vector<double> targetEnd(paddedCount, 0.0);
        std::vector<int32_t> count(paddedCount, 0);
        std::vector<double> lowH(paddedCount, std::numeric_limits<double>::infinity());
        std::vector<double> highH(paddedCount, -std::numeric_limits<double>::infinity());

        // The blocks that lie inside the grid along x go four at a time, one block in each lane, so that each
        // block adds its cells row by row. The cut blocks at the right edge, and blocks of another size, go
        // cell by cell.
        const int32_t fullBlocks = Width / BlockCells;
        const bool tiles = ((BlockCells % k_Lanes) == 0) && (fullBlocks >= k_Lanes);
        const int32_t wideBlocks = tiles ? fullBlocks : 0;
        const ptrdiff_t width = Width;
        const DoubleVector zero = DoubleVector::Zero();
        const DoubleVector one = DoubleVector::Replicate(1.0);
        const DoubleVector sea = DoubleVector::Replicate(static_cast<double>(sea_level_m));
        const DoubleVector lastX = DoubleVector::Replicate(static_cast<double>(Width - 2));
        const double blockStep = static_cast<double>(BlockCells);
        const DoubleVector lanePlace{ 0.0, blockStep, 2.0 * blockStep, 3.0 * blockStep };
        const DoubleVector nowShare = DoubleVector::Replicate(nowT.T);
        const DoubleVector nowRest = DoubleVector::Replicate(1.0 - nowT.T);
        const DoubleVector endShare = DoubleVector::Replicate(endT.T);
        const DoubleVector endRest = DoubleVector::Replicate(1.0 - endT.T);
        const float* const nowBefore = target.FrameH[nowT.Before].data();
        const float* const nowNext = target.FrameH[nowT.Next].data();
        const float* const endBefore = target.FrameH[endT.Before].data();
        const float* const endNext = target.FrameH[endT.Next].data();
        const bool hasPlan = !target.PlannedM.empty();

        for (int32_t by = 0; by < BlocksY; ++by)
        {
            const int32_t yBegin = std::max(by * BlockCells, 1);
            const int32_t yEnd = std::min((by + 1) * BlockCells, Height - 1);
            const size_t blockRow = static_cast<size_t>(by) * static_cast<size_t>(BlocksX);

            for (int32_t group = 0; group < wideBlocks; group += k_Lanes)
            {
                // the last group overlaps the one before it, and gets the same sums for the shared blocks
                const int32_t bx = std::min(group, wideBlocks - k_Lanes);
                const size_t b = blockRow + static_cast<size_t>(bx);
                DoubleVector sumLanes = zero;
                DoubleVector plannedLanes = zero;
                DoubleVector nowLanes = zero;
                DoubleVector endLanes = zero;
                DoubleVector countLanes = zero;
                DoubleVector lowLanes = DoubleVector::Replicate(std::numeric_limits<double>::infinity());
                DoubleVector highLanes = DoubleVector::Replicate(-std::numeric_limits<double>::infinity());

                for (int32_t y = yBegin; y < yEnd; ++y)
                {
                    for (int32_t x = bx * BlockCells; x < (bx + 1) * BlockCells; x += k_Lanes)
                    {
                        const ptrdiff_t i = (y * width) + x;
                        const DoubleMatrix ocean = LoadFourBlocks(target.OceanBase.data() + i, BlockCells);
                        const DoubleMatrix finals = LoadFourBlocks(finalH.data() + i, BlockCells);
                        const DoubleMatrix rock = LoadFourBlocks(bed.data() + i, BlockCells);
                        const DoubleMatrix loose = LoadFourBlocks(sed.data() + i, BlockCells);
                        const DoubleMatrix counted = LoadFourBlocks(counted_sed.data() + i, BlockCells);
                        const DoubleMatrix lava =
                            hasPlan ? LoadFourBlocks(target.PlannedM.data() + i, BlockCells)
                                    : DoubleMatrix{ zero, zero, zero, zero };
                        const DoubleMatrix now0 = LoadFourBlocks(nowBefore + i, BlockCells);
                        const DoubleMatrix now1 = LoadFourBlocks(nowNext + i, BlockCells);
                        const DoubleMatrix end0 = LoadFourBlocks(endBefore + i, BlockCells);
                        const DoubleMatrix end1 = LoadFourBlocks(endNext + i, BlockCells);
                        const DoubleVector firstX =
                            DoubleVector::Replicate(static_cast<double>(x)) + lanePlace;

                        for (size_t j = 0u; j < 4u; ++j)
                        {
                            const DoubleVector cellX =
                                firstX + DoubleVector::Replicate(static_cast<double>(j));
                            const VectorMaskD inside =
                                cellX.CompareGreaterOrEqual(one) & cellX.CompareLessOrEqual(lastX);
                            const VectorMaskD sunk =
                                ocean.GetRow(j).CompareGreaterOrEqual(sea) |
                                finals.GetRow(j).CompareLessOrEqual(sea);
                            const VectorMaskD land = inside & ~sunk;
                            const DoubleVector h = RoundedToFloat(rock.GetRow(j) + loose.GetRow(j));
                            const DoubleVector followed = RoundedToFloat(rock.GetRow(j) + counted.GetRow(j));
                            const DoubleVector atNow =
                                now0.GetRow(j).MultiplyAdd(nowRest, now1.GetRow(j) * nowShare);
                            const DoubleVector atEnd =
                                end0.GetRow(j).MultiplyAdd(endRest, end1.GetRow(j) * endShare);
                            sumLanes += math::Select(land, zero, followed);
                            plannedLanes += math::Select(land, zero, lava.GetRow(j));
                            nowLanes += math::Select(land, zero, atNow);
                            endLanes += math::Select(land, zero, atEnd);
                            countLanes += math::Select(land, zero, one);
                            lowLanes = math::Select(land, lowLanes, h.Min(lowLanes));
                            highLanes = math::Select(land, highLanes, h.Max(highLanes));
                        }
                    }
                }

                sumLanes.Store(sum.data() + b);
                plannedLanes.Store(planned.data() + b);
                nowLanes.Store(targetNow.data() + b);
                endLanes.Store(targetEnd.data() + b);
                countLanes.ToInt().Store(count.data() + b);
                lowLanes.Store(lowH.data() + b);
                highLanes.Store(highH.data() + b);
            }

            for (int32_t bx = wideBlocks; bx < BlocksX; ++bx)
            {
                const size_t b = blockRow + static_cast<size_t>(bx);

                for (int32_t y = yBegin; y < yEnd; ++y)
                {
                    const int32_t xEnd = std::min((bx + 1) * BlockCells, Width - 1);

                    for (int32_t x = std::max(bx * BlockCells, 1); x < xEnd; ++x)
                    {
                        const size_t i =
                            (static_cast<size_t>(y) * static_cast<size_t>(Width)) + static_cast<size_t>(x);

                        if (target.OceanBase[i] >= sea_level_m || finalH[i] <= sea_level_m)
                        {
                            continue;
                        }

                        const double hCell = static_cast<double>(bed[i] + sed[i]);
                        sum[b] += static_cast<double>(bed[i] + counted_sed[i]);
                        planned[b] += target.PlannedM.empty() ? 0.0 : static_cast<double>(target.PlannedM[i]);
                        targetNow[b] += targetAt(nowT, i);
                        targetEnd[b] += targetAt(endT, i);
                        ++count[b];
                        lowH[b] = std::min(lowH[b], hCell);
                        highH[b] = std::max(highH[b], hCell);
                    }
                }
            }
        }

        const int32_t minCount = (BlockCells * BlockCells) / 4;
        double errSum = 0.0;
        double errSq = 0.0;
        int32_t used = 0;

        const DoubleVector windowYr = DoubleVector::Replicate(end_yr - now_yr);
        const DoubleVector sinceYr = DoubleVector::Replicate(now_yr - PrevYr);
        const DoubleVector mostRate = DoubleVector::Replicate(target.MaxRateMYr);
        const DoubleVector leastRate = DoubleVector::Replicate(-target.MaxRateMYr);

        for (size_t first = 0u; first < blockCount; first += 4u)
        {
            const size_t lanes = std::min<size_t>(4u, blockCount - first);
            // only the last group, when it is not whole, reads through a buffer
            const double* lastMean = PrevMean.data() + first;
            const double* lastPlanned = PrevPlanned.data() + first;
            const double* lastRate = Rate.data() + first;
            std::array<double, 4> tailMean{};
            std::array<double, 4> tailPlanned{};
            std::array<double, 4> tailRate{};

            if (lanes < 4u)
            {
                std::copy_n(lastMean, lanes, tailMean.begin());
                std::copy_n(lastPlanned, lanes, tailPlanned.begin());
                std::copy_n(lastRate, lanes, tailRate.begin());
                lastMean = tailMean.data();
                lastPlanned = tailPlanned.data();
                lastRate = tailRate.data();
            }

            const DoubleVector cells = DoubleVector::FromInt(IntVector4::Load(count.data() + first));
            const DoubleVector mean = DoubleVector::Load(sum.data() + first) / cells;
            const DoubleVector e = mean - (DoubleVector::Load(targetNow.data() + first) / cells);
            const DoubleVector moved = mean - DoubleVector::Load(lastMean) - DoubleVector::Load(lastPlanned);
            const DoubleVector drift =
                HavePrevious ? ((moved / sinceYr) - DoubleVector::Load(lastRate)) : zero;
            const DoubleVector plannedMean = DoubleVector::Load(planned.data() + first) / cells;
            const DoubleVector endMean = DoubleVector::Load(targetEnd.data() + first) / cells;
            const DoubleVector wanted = ((endMean - mean - plannedMean) / windowYr) - drift;
            // std::clamp of each lane
            const DoubleVector capped = math::Select(mostRate.CompareLess(wanted), wanted, mostRate);
            const DoubleVector rate = math::Select(wanted.CompareLess(leastRate), capped, leastRate);

            math::Double4 means{};
            math::Double4 errors{};
            math::Double4 plannedMeans{};
            math::Double4 rates{};
            mean.Store(means);
            e.Store(errors);
            plannedMean.Store(plannedMeans);
            rate.Store(rates);

            // the sums over all blocks keep their order
            for (size_t lane = 0u; lane < lanes; ++lane)
            {
                const size_t b = first + lane;

                if (count[b] < minCount)
                {
                    Rate[b] = 0.0;
                    PrevMean[b] = 0.0;
                    PrevPlanned[b] = 0.0;
                    continue;
                }

                Rate[b] = rates[lane];
                PrevPlanned[b] = plannedMeans[lane];
                PrevMean[b] = means[lane];
                MaxAbsRate = std::max(MaxAbsRate, std::abs(Rate[b]));
                errSum += errors[lane];
                errSq += errors[lane] * errors[lane];
                ++used;
            }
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
        std::vector<double> norm(paddedCount, 0.0);

        for (int32_t by = 0; by < BlocksY; ++by)
        {
            const int32_t yBegin = std::max(by * BlockCells, 1);
            const int32_t yEnd = std::min((by + 1) * BlockCells, Height - 1);
            const size_t blockRow = static_cast<size_t>(by) * static_cast<size_t>(BlocksX);

            for (int32_t group = 0; group < wideBlocks; group += k_Lanes)
            {
                const int32_t bx = std::min(group, wideBlocks - k_Lanes);
                const size_t b = blockRow + static_cast<size_t>(bx);
                const DoubleVector low = DoubleVector::Load(lowH.data() + b);
                const DoubleVector span = DoubleVector::Load(highH.data() + b) - low;
                DoubleVector weights = zero;

                for (int32_t y = yBegin; y < yEnd; ++y)
                {
                    for (int32_t x = bx * BlockCells; x < (bx + 1) * BlockCells; x += k_Lanes)
                    {
                        const ptrdiff_t i = (y * width) + x;
                        const DoubleMatrix ocean = LoadFourBlocks(target.OceanBase.data() + i, BlockCells);
                        const DoubleMatrix finals = LoadFourBlocks(finalH.data() + i, BlockCells);
                        const DoubleMatrix rock = LoadFourBlocks(bed.data() + i, BlockCells);
                        const DoubleMatrix loose = LoadFourBlocks(sed.data() + i, BlockCells);
                        const DoubleVector firstX =
                            DoubleVector::Replicate(static_cast<double>(x)) + lanePlace;

                        for (size_t j = 0u; j < 4u; ++j)
                        {
                            const DoubleVector cellX =
                                firstX + DoubleVector::Replicate(static_cast<double>(j));
                            const VectorMaskD inside =
                                cellX.CompareGreaterOrEqual(one) & cellX.CompareLessOrEqual(lastX);
                            const VectorMaskD land =
                                inside & ocean.GetRow(j).CompareLess(sea) &
                                finals.GetRow(j).CompareGreater(sea);
                            const DoubleVector h = RoundedToFloat(rock.GetRow(j) + loose.GetRow(j));
                            weights += math::Select(land, zero, AnchorWeight4(h - low, span));
                        }
                    }
                }

                weights.Store(norm.data() + b);
            }

            for (int32_t bx = wideBlocks; bx < BlocksX; ++bx)
            {
                const size_t b = blockRow + static_cast<size_t>(bx);

                for (int32_t y = yBegin; y < yEnd; ++y)
                {
                    const int32_t xEnd = std::min((bx + 1) * BlockCells, Width - 1);

                    for (int32_t x = std::max(bx * BlockCells, 1); x < xEnd; ++x)
                    {
                        const size_t i =
                            (static_cast<size_t>(y) * static_cast<size_t>(Width)) + static_cast<size_t>(x);

                        if (count[b] > 0 && target.OceanBase[i] < sea_level_m && finalH[i] > sea_level_m)
                        {
                            const double span = highH[b] - lowH[b];
                            norm[b] += AnchorWeight(static_cast<double>(bed[i] + sed[i]) - lowH[b], span);
                        }
                    }
                }
            }
        }

        for (size_t b = 0u; b < paddedCount; b += 4u)
        {
            const DoubleVector cells = DoubleVector::FromInt(IntVector4::Load(count.data() + b));
            const DoubleVector scale = cells / DoubleVector::Load(norm.data() + b);
            math::Select(cells.CompareGreater(zero), zero, scale).Store(norm.data() + b);
        }

        // The block columns beside a cell depend only on x. They stay the same over a run of cells.
        std::vector<int32_t> columnBlock(static_cast<size_t>(Width), 0);
        std::vector<double> columnShare(static_cast<size_t>(Width) + 3u, 0.0);

        for (int32_t x = 0; x < Width; ++x)
        {
            const double place = ((static_cast<double>(x) + 0.5) / static_cast<double>(BlockCells)) - 0.5;
            const double bx = std::clamp(place, 0.0, static_cast<double>(BlocksX - 1));
            const int32_t x0 = std::min(static_cast<int32_t>(bx), BlocksX - 1);
            columnBlock[static_cast<size_t>(x)] = x0;
            columnShare[static_cast<size_t>(x)] = bx - static_cast<double>(x0);
        }

        const DoubleVector toRate = DoubleVector::Replicate(toU);
        const DoubleVector leastWeights = DoubleVector::Replicate(1.0e-9);

        for (int32_t y = 0; y < Height; ++y)
        {
            const double by = std::clamp(((static_cast<double>(y) + 0.5) / static_cast<double>(BlockCells)) - 0.5, 0.0, static_cast<double>(BlocksY - 1));
            const int32_t y0 = std::min(static_cast<int32_t>(by), BlocksY - 1);
            const int32_t y1 = std::min(y0 + 1, BlocksY - 1);
            const double fy = by - static_cast<double>(y0);
            const DoubleVector upShare = DoubleVector::Replicate(fy);
            const DoubleVector downShare = DoubleVector::Replicate(1.0 - fy);
            int32_t runEnd = 0;

            for (int32_t runBegin = 0; runBegin < Width; runBegin = runEnd)
            {
                const int32_t x0 = columnBlock[static_cast<size_t>(runBegin)];
                const int32_t x1 = std::min(x0 + 1, BlocksX - 1);

                runEnd = runBegin + 1;

                while (runEnd < Width && columnBlock[static_cast<size_t>(runEnd)] == x0)
                {
                    ++runEnd;
                }

                const std::array<size_t, 4> corner
                {
                    (static_cast<size_t>(y0) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x0),
                    (static_cast<size_t>(y0) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x1),
                    (static_cast<size_t>(y1) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x0),
                    (static_cast<size_t>(y1) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x1),
                };
                std::array<bool, 4> counted{};
                std::array<DoubleVector, 4> cornerRate;
                std::array<DoubleVector, 4> cornerLow;
                std::array<DoubleVector, 4> cornerSpan;
                std::array<DoubleVector, 4> cornerNorm;

                for (size_t k = 0u; k < 4u; ++k)
                {
                    counted[k] = count[corner[k]] > 0;
                    cornerRate[k] = DoubleVector::Replicate(Rate[corner[k]]);
                    cornerLow[k] = DoubleVector::Replicate(lowH[corner[k]]);
                    cornerSpan[k] = DoubleVector::Replicate(highH[corner[k]] - lowH[corner[k]]);
                    cornerNorm[k] = DoubleVector::Replicate(norm[corner[k]]);
                }

                for (int32_t x = runBegin; x < runEnd; x += k_Lanes)
                {
                    const size_t i =
                        (static_cast<size_t>(y) * static_cast<size_t>(Width)) + static_cast<size_t>(x);
                    const int32_t lanes = std::min(k_Lanes, runEnd - x);
                    const DoubleVector fx = DoubleVector::Load(columnShare.data() + x);
                    const DoubleVector restX = one - fx;
                    const std::array<DoubleVector, 4> bw
                    {
                        downShare * restX,
                        downShare * fx,
                        upShare * restX,
                        upShare * fx,
                    };
                    const DoubleVector top = restX.MultiplyAdd(cornerRate[0], fx * cornerRate[1]);
                    const DoubleVector bottom = restX.MultiplyAdd(cornerRate[2], fx * cornerRate[3]);
                    const DoubleVector r = downShare.MultiplyAdd(top, upShare * bottom);
                    DoubleVector wSum = zero;
                    DoubleVector low = zero;
                    DoubleVector span = zero;
                    DoubleVector scale = zero;

                    for (size_t k = 0u; k < 4u; ++k)
                    {
                        if (counted[k])
                        {
                            wSum += bw[k];
                            low = bw[k].MultiplyAdd(cornerLow[k], low);
                            span = bw[k].MultiplyAdd(cornerSpan[k], span);
                            scale = bw[k].MultiplyAdd(cornerNorm[k], scale);
                        }
                    }

                    // the last cells of a run that is not a multiple of four go through a buffer
                    DoubleVector h;

                    if (lanes == k_Lanes)
                    {
                        const DoubleVector rock = DoubleVector::LoadFloat(bed.data() + i);
                        h = RoundedToFloat(rock + DoubleVector::LoadFloat(sed.data() + i));
                    }
                    else
                    {
                        std::array<float, 4> last{};

                        for (size_t lane = 0u; lane < static_cast<size_t>(lanes); ++lane)
                        {
                            last[lane] = bed[i + lane] + sed[i + lane];
                        }

                        h = DoubleVector::LoadFloat(last.data());
                    }

                    const DoubleVector byWeight =
                        (scale / wSum) * AnchorWeight4(h - (low / wSum), span / wSum);
                    const DoubleVector weight =
                        math::Select(wSum.CompareGreater(leastWeights), one, byWeight);
                    // The weight can be about 10 on a few high cells, so the limit holds for each cell too.
                    const DoubleVector wanted = r * weight;
                    const DoubleVector capped = math::Select(mostRate.CompareLess(wanted), wanted, mostRate);
                    const DoubleVector cellRate =
                        math::Select(wanted.CompareLess(leastRate), capped, leastRate) * toRate;

                    if (lanes == k_Lanes)
                    {
                        cellRate.StoreFloat(CellU.data() + i);
                    }
                    else
                    {
                        std::array<float, 4> last{};
                        cellRate.StoreFloat(last.data());
                        std::copy_n(last.begin(), lanes, CellU.begin() + static_cast<ptrdiff_t>(i));
                    }
                }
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

    DoubleVector AnchorWeight4(DoubleVector above_low_m, DoubleVector relief_m) noexcept
    {
        // AnchorWeight of each lane, with the branches of std::min, std::max and std::clamp
        const DoubleVector zero = DoubleVector::Zero();
        const DoubleVector one = DoubleVector::Replicate(1.0);
        const DoubleVector steep = one.Min(relief_m / DoubleVector::Replicate(k_AnchorFlatReliefM));
        const DoubleVector height = above_low_m / one.Max(relief_m);
        const DoubleVector capped = math::Select(one.CompareLess(height), height, one);
        const DoubleVector share = math::Select(height.CompareLess(zero), capped, zero);
        const DoubleVector byHeight = DoubleVector::Replicate(k_AnchorFloorWeight) + share;
        return (byHeight - one).MultiplyAdd(steep, one);
    }

    DoubleMatrix LoadFourBlocks(const float* cells, int32_t block_cells) noexcept
    {
        const ptrdiff_t step = block_cells;
        const DoubleMatrix byBlock
        {
            DoubleVector::LoadFloat(cells),
            DoubleVector::LoadFloat(cells + step),
            DoubleVector::LoadFloat(cells + (2 * step)),
            DoubleVector::LoadFloat(cells + (3 * step)),
        };
        return byBlock.Transpose();
    }

    DoubleVector RoundedToFloat(DoubleVector value) noexcept
    {
        const math::Float4 rounded = value.ToFloat4();
        return DoubleVector::LoadFloat(&rounded.x);
    }
}
