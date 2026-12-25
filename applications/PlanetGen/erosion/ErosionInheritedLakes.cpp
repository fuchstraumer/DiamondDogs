#include "ErosionInheritedLakes.hpp"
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
    using math::VectorMaskD;

    constexpr int32_t k_Lanes = 4;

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

        const size_t blockCount = mean.size();

        // no block is held before the level above has a lake
        const bool beforeNearer = at.T < 0.5;
        const DoubleVector zero = DoubleVector::Zero();
        const DoubleVector one = DoubleVector::Replicate(1.0);
        const DoubleVector share = DoubleVector::Replicate(at.T);
        const DoubleVector rest = DoubleVector::Replicate(1.0 - at.T);
        const DoubleVector windowYr = DoubleVector::Replicate(end_yr - now_yr);
        const DoubleVector sinceYr = DoubleVector::Replicate(now_yr - PrevYr);
        const DoubleVector mostRate = DoubleVector::Replicate(MaxRateMYr);
        const DoubleVector leastRate = DoubleVector::Replicate(-MaxRateMYr);

        for (size_t first = 0u; first < blockCount; first += 4u)
        {
            const size_t lanes = std::min<size_t>(4u, blockCount - first);
            // only the last group, when it is not whole, reads through a buffer
            const size_t nearer = beforeNearer ? at.Before : at.Next;
            const uint8_t* holds = lakes.Hold[nearer].data() + first;
            const float* before = lakes.BedrockM[at.Before].data() + first;
            const float* next = lakes.BedrockM[at.Next].data() + first;
            const double* means = mean.data() + first;
            const double* lastMeans = PrevMean.data() + first;
            const double* applied = AppliedMean.data() + first;
            const double* plannedMeans = planned.data() + first;
            std::array<uint8_t, 4> tailHolds{};
            std::array<std::array<float, 4>, 2> tailRock{};
            std::array<std::array<double, 4>, 4> tailMeans{};

            if (lanes < 4u)
            {
                std::copy_n(holds, lanes, tailHolds.begin());
                std::copy_n(before, lanes, tailRock[0].begin());
                std::copy_n(next, lanes, tailRock[1].begin());
                std::copy_n(means, lanes, tailMeans[0].begin());
                std::copy_n(lastMeans, lanes, tailMeans[1].begin());
                std::copy_n(applied, lanes, tailMeans[2].begin());
                std::copy_n(plannedMeans, lanes, tailMeans[3].begin());
                holds = tailHolds.data();
                before = tailRock[0].data();
                next = tailRock[1].data();
                means = tailMeans[0].data();
                lastMeans = tailMeans[1].data();
                applied = tailMeans[2].data();
                plannedMeans = tailMeans[3].data();
            }

            const VectorMaskD held = VectorMaskD::LoadBytes(holds);
            const DoubleVector meanLanes = DoubleVector::Load(means);
            const DoubleVector nextPart = DoubleVector::LoadFloat(next) * share;
            const DoubleVector target = DoubleVector::LoadFloat(before).MultiplyAdd(rest, nextPart);
            // What the rock does without the controller goes on as in the last window.
            const DoubleVector moved = (meanLanes - DoubleVector::Load(lastMeans)) / sinceYr;
            const DoubleVector drift = HavePrevious ? (moved - DoubleVector::Load(applied)) : zero;
            const DoubleVector wanted =
                ((target - meanLanes - DoubleVector::Load(plannedMeans)) / windowYr) - drift;
            // std::clamp of each lane
            const DoubleVector capped = math::Select(mostRate.CompareLess(wanted), wanted, mostRate);
            const DoubleVector rate = math::Select(wanted.CompareLess(leastRate), capped, leastRate);
            math::Double4 rates{};
            math::Double4 shares{};
            math::Select(held, zero, rate).Store(rates);
            math::Select(held, zero, one).Store(shares);

            for (size_t lane = 0u; lane < lanes; ++lane)
            {
                blockRate[first + lane] = rates[lane];
                blockShare[first + lane] = shares[lane];
            }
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

        // The count of cells of a block depends only on its place.
        for (int32_t by = 0; by < lakes.BlocksY; ++by)
        {
            const int32_t bottom = std::min((by + 1) * lakes.BlockCells, height);
            const int32_t rows = std::max(bottom - (by * lakes.BlockCells), 0);

            for (int32_t bx = 0; bx < lakes.BlocksX; ++bx)
            {
                const int32_t right = std::min((bx + 1) * lakes.BlockCells, width);
                const int32_t columns = std::max(right - (bx * lakes.BlockCells), 0);
                const size_t block =
                    (static_cast<size_t>(by) * static_cast<size_t>(lakes.BlocksX)) + static_cast<size_t>(bx);
                count[block] = rows * columns;
            }
        }

        // Four neighbouring blocks in the lanes, so that each block adds its cells row by row. The blocks
        // that the grid cuts go cell by cell.
        const int32_t blockCells = lakes.BlockCells;
        const int32_t fullBlocks = width / blockCells;
        const int32_t wideBlocks = (fullBlocks >= k_Lanes) ? fullBlocks : 0;

        for (int32_t y = 0; y < height; ++y)
        {
            const float* const cells = field.data() + (static_cast<size_t>(y) * static_cast<size_t>(width));
            const size_t blockRow = static_cast<size_t>(y / blockCells) * static_cast<size_t>(lakes.BlocksX);
            double* const rowSum = sum.data() + blockRow;

            for (int32_t group = 0; group < wideBlocks; group += k_Lanes)
            {
                // a block of the last group that the group before it has added stays as it is
                const int32_t bx = std::min(group, wideBlocks - k_Lanes);
                const float* const first = cells + (static_cast<ptrdiff_t>(bx) * blockCells);
                const DoubleVector before = DoubleVector::Load(rowSum + bx);
                DoubleVector added = before;

                if ((blockCells % k_Lanes) == 0)
                {
                    for (int32_t k = 0; k < blockCells; k += k_Lanes)
                    {
                        const DoubleMatrix tile
                        {
                            DoubleVector::LoadFloat(first + k),
                            DoubleVector::LoadFloat(first + blockCells + k),
                            DoubleVector::LoadFloat(first + (2 * blockCells) + k),
                            DoubleVector::LoadFloat(first + (3 * blockCells) + k),
                        };
                        const DoubleMatrix byCell = tile.Transpose();

                        for (size_t j = 0u; j < 4u; ++j)
                        {
                            added += byCell.GetRow(j);
                        }
                    }
                }
                else
                {
                    for (int32_t k = 0; k < blockCells; ++k)
                    {
                        added += DoubleVector
                        {
                            static_cast<double>(first[k]),
                            static_cast<double>(first[blockCells + k]),
                            static_cast<double>(first[(2 * blockCells) + k]),
                            static_cast<double>(first[(3 * blockCells) + k]),
                        };
                    }
                }

                const double place = static_cast<double>(bx);
                const DoubleVector blockPlace{ place, place + 1.0, place + 2.0, place + 3.0 };
                const VectorMaskD fresh =
                    blockPlace.CompareGreaterOrEqual(DoubleVector::Replicate(static_cast<double>(group)));
                math::Select(fresh, before, added).Store(rowSum + bx);
            }

            for (int32_t x = wideBlocks * blockCells; x < width; ++x)
            {
                rowSum[x / blockCells] += static_cast<double>(cells[x]);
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
        // The blocks before and after a cell along x depend only on x. They stay the same over a run of
        // cells.
        std::vector<BlockLerp> columns(static_cast<size_t>(width));
        std::vector<double> columnShare(static_cast<size_t>(width) + 3u, 0.0);

        for (int32_t x = 0; x < width; ++x)
        {
            columns[static_cast<size_t>(x)] = BlocksAt(x, lakes.BlockCells, lakes.BlocksX);
            columnShare[static_cast<size_t>(x)] = columns[static_cast<size_t>(x)].T;
        }

        for (int32_t y = 0; y < height; ++y)
        {
            const BlockLerp row = BlocksAt(y, lakes.BlockCells, lakes.BlocksY);
            const double* above = blocks.data() + (static_cast<size_t>(row.First) * static_cast<size_t>(lakes.BlocksX));
            const double* below = blocks.data() + (static_cast<size_t>(row.Second) * static_cast<size_t>(lakes.BlocksX));
            const DoubleVector rowShare = DoubleVector::Replicate(row.T);
            float* const out = out_cells.data() + (static_cast<size_t>(y) * static_cast<size_t>(width));
            int32_t runEnd = 0;

            for (int32_t runBegin = 0; runBegin < width; runBegin = runEnd)
            {
                const BlockLerp column = columns[static_cast<size_t>(runBegin)];

                runEnd = runBegin + 1;

                while (runEnd < width && columns[static_cast<size_t>(runEnd)].First == column.First)
                {
                    ++runEnd;
                }

                const DoubleVector aboveFirst = DoubleVector::Replicate(above[column.First]);
                const DoubleVector aboveSecond = DoubleVector::Replicate(above[column.Second]);
                const DoubleVector belowFirst = DoubleVector::Replicate(below[column.First]);
                const DoubleVector belowSecond = DoubleVector::Replicate(below[column.Second]);

                for (int32_t x = runBegin; x < runEnd; x += k_Lanes)
                {
                    const DoubleVector t = DoubleVector::Load(columnShare.data() + x);
                    const DoubleVector top = math::Lerp(aboveFirst, aboveSecond, t);
                    const DoubleVector bottom = math::Lerp(belowFirst, belowSecond, t);
                    const DoubleVector value = math::Lerp(top, bottom, rowShare);

                    if ((runEnd - x) >= k_Lanes)
                    {
                        value.StoreFloat(out + x);
                    }
                    else
                    {
                        // the end of a run that is not a multiple of four
                        std::array<float, 4> last{};
                        value.StoreFloat(last.data());
                        std::copy_n(last.begin(), runEnd - x, out + x);
                    }
                }
            }
        }
    }
}
