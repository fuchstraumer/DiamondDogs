#include "ErosionRebound.hpp"
#include "ErosionAnchor.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

namespace
{
    // The planet's flexure uses the same values (SphereConstants.hpp).
    constexpr double k_CrustKgPerM3 = 2800.0;
    constexpr double k_MantleKgPerM3 = 3300.0;
    // River and lake deposits a few hundred metres deep, with water in their pores.
    constexpr double k_SedimentKgPerM3 = 2200.0;
    constexpr double k_GravityMPerS2 = 9.81;
    constexpr double k_YoungsModulusPa = 7.0e10;
    constexpr double k_PoissonRatio = 0.25;
    // Blocks per flexural length. The plate hides everything smaller.
    constexpr double k_BlocksPerFlexuralLength = 4.0;

    // The field of a frame list at a time. Zero when the list is empty.
    [[nodiscard]] std::vector<float> FieldAt(std::span<const double> frame_yr, std::span<const std::vector<float>> frames, double time_yr, size_t count);
    // Matrix product: a is rows x inner, b is inner x columns.
    void Multiply(std::span<const float> a, std::span<const float> b, size_t inner, std::span<float> out_c);
    // cos(pi mode (sample + 0.5) / length) for all samples and modes, as samples x modes or as modes x samples.
    [[nodiscard]] std::vector<float> CosineTable(size_t samples, size_t modes, double length, bool modes_first);
}

namespace planet::erosion
{
    double ReboundRatio() noexcept
    {
        return k_CrustKgPerM3 / k_MantleKgPerM3;
    }

    double SedimentWeight() noexcept
    {
        return k_SedimentKgPerM3 / k_CrustKgPerM3;
    }

    PlateSolver::PlateSolver(int32_t width, int32_t height, double dx_m, double plate_km) :
        flexuralM4{ 0.0 },
        blockCells{ 1 },
        columns{},
        rows{}
    {
        const double plateM = plate_km * 1000.0;
        const double rigidity = k_YoungsModulusPa * plateM * plateM * plateM / (12.0 * (1.0 - (k_PoissonRatio * k_PoissonRatio)));
        flexuralM4 = rigidity / (k_MantleKgPerM3 * k_GravityMPerS2);

        if (flexuralM4 <= 0.0)
        {
            return;
        }

        const double flexuralLengthM = std::pow(4.0 * flexuralM4, 0.25);
        blockCells = std::max(1, static_cast<int32_t>(flexuralLengthM / (k_BlocksPerFlexuralLength * dx_m)));
        const auto makeAxis = [this, dx_m](int32_t cells, bool is_column) -> Axis
        {
            const int32_t blocks = (cells + blockCells - 1) / blockCells;
            const double lengthCells = static_cast<double>(blocks) * static_cast<double>(blockCells);
            Axis axis
            {
                .Cells = cells,
                .Blocks = blocks,
                .WaveNumber = std::vector<double>(static_cast<size_t>(blocks)),
                .AtBlock = CosineTable(static_cast<size_t>(blocks), static_cast<size_t>(blocks), static_cast<double>(blocks), !is_column),
                .AtCell = CosineTable(static_cast<size_t>(cells), static_cast<size_t>(blocks), lengthCells, is_column),
            };

            for (int32_t mode = 0; mode < blocks; ++mode)
            {
                axis.WaveNumber[static_cast<size_t>(mode)] = std::numbers::pi * static_cast<double>(mode) / (lengthCells * dx_m);
            }

            return axis;
        };

        columns = makeAxis(width, true);
        rows = makeAxis(height, false);
        const size_t blocksX = static_cast<size_t>(columns.Blocks);
        const size_t blocksY = static_cast<size_t>(rows.Blocks);
        blockLoad.assign(blocksX * blocksY, 0.0f);
        halfway.assign(blocksX * blocksY, 0.0f);
        modes.assign(blocksX * blocksY, 0.0f);
        modeRows.assign(static_cast<size_t>(height) * blocksX, 0.0f);
    }

    void PlateSolver::Solve(std::span<const float> removed_m, std::span<float> out_rise_m)
    {
        const float ratio = static_cast<float>(ReboundRatio());

        if (flexuralM4 <= 0.0)
        {
            for (size_t i = 0u; i < removed_m.size(); ++i)
            {
                out_rise_m[i] = ratio * removed_m[i];
            }

            return;
        }

        const size_t blocksX = static_cast<size_t>(columns.Blocks);
        const size_t blocksY = static_cast<size_t>(rows.Blocks);
        const size_t width = static_cast<size_t>(columns.Cells);
        const size_t height = static_cast<size_t>(rows.Cells);

        const size_t blockSide = static_cast<size_t>(blockCells);
        const size_t fullBlocksX = width / blockSide;

        for (size_t by = 0u; by < blocksY; ++by)
        {
            size_t bx = 0u;

            // one block in each lane, so that each sum keeps the order of its cells
            for (; bx + 4u <= fullBlocksX; bx += 4u)
            {
                const size_t y0 = by * blockSide;
                const size_t y1 = std::min(y0 + blockSide, height);
                math::DoubleVector sum = math::DoubleVector::Zero();

                for (size_t y = y0; y < y1; ++y)
                {
                    const float* row = removed_m.data() + (y * width) + (bx * blockSide);

                    for (size_t x = 0u; x < blockSide; ++x)
                    {
                        const float* cell = row + x;
                        const size_t side = blockSide;
                        sum += math::DoubleVector(cell[0], cell[side], cell[2u * side], cell[3u * side]);
                    }
                }

                const math::DoubleVector mean = sum / static_cast<double>(blockSide * (y1 - y0));
                mean.StoreFloat(blockLoad.data() + (by * blocksX) + bx);
            }

            for (; bx < blocksX; ++bx)
            {
                const size_t x0 = bx * static_cast<size_t>(blockCells);
                const size_t y0 = by * static_cast<size_t>(blockCells);
                const size_t x1 = std::min(x0 + static_cast<size_t>(blockCells), width);
                const size_t y1 = std::min(y0 + static_cast<size_t>(blockCells), height);
                double sum = 0.0;

                for (size_t y = y0; y < y1; ++y)
                {
                    for (size_t x = x0; x < x1; ++x)
                    {
                        sum += static_cast<double>(removed_m[(y * width) + x]);
                    }
                }

                blockLoad[(by * blocksX) + bx] = static_cast<float>(sum / static_cast<double>((x1 - x0) * (y1 - y0)));
            }
        }

        // The load as a sum of cosines.
        Multiply(blockLoad, columns.AtBlock, blocksX, halfway);
        Multiply(rows.AtBlock, halfway, blocksY, modes);

        // Each cosine bends the plate on its own: a wide load rises by the full ratio, a narrow one is carried by the plate.
        const double share = ReboundRatio();
        const double modeCount = static_cast<double>(blocksX * blocksY);
        const math::DoubleVector one(1.0);
        const math::DoubleVector plate(flexuralM4);

        for (size_t m = 0u; m < blocksY; ++m)
        {
            const double rowNorm = (m == 0u) ? 1.0 : 2.0;
            const math::DoubleVector rowWave(rows.WaveNumber[m]);
            float* row = modes.data() + (m * blocksX);
            size_t n = 0u;

            for (; n + 4u <= blocksX; n += 4u)
            {
                const math::DoubleVector wave = math::DoubleVector::Load(columns.WaveNumber.data() + n);
                const math::DoubleVector columnNorm =
                    (n == 0u) ? math::DoubleVector(1.0, 2.0, 2.0, 2.0) : math::DoubleVector(2.0);
                const math::DoubleVector k2 = rowWave.MultiplyAdd(rowWave, wave * wave);
                const math::DoubleVector norm = columnNorm * rowNorm / modeCount;
                const math::DoubleVector gain = norm * share / (plate * k2).MultiplyAdd(k2, one);
                std::array<float, 4> factor;
                gain.StoreFloat(factor.data());

                // a product of two floats is exact in double, so this rounds once, as a float multiply does
                const math::DoubleVector rounded = math::DoubleVector::LoadFloat(factor.data());
                const math::DoubleVector scaled = math::DoubleVector::LoadFloat(row + n) * rounded;
                scaled.StoreFloat(row + n);
            }

            for (; n < blocksX; ++n)
            {
                const double k2 = (rows.WaveNumber[m] * rows.WaveNumber[m]) + (columns.WaveNumber[n] * columns.WaveNumber[n]);
                const double norm = rowNorm * ((n == 0u) ? 1.0 : 2.0) / modeCount;
                row[n] *= static_cast<float>(norm * share / (1.0 + (flexuralM4 * k2 * k2)));
            }
        }

        // The sum of the cosines at every cell.
        Multiply(rows.AtCell, modes, blocksY, modeRows);
        Multiply(modeRows, columns.AtCell, blocksX, out_rise_m);
    }

    void ReboundController::Init(int32_t width, int32_t height, const ParentRebound& parent)
    {
        Width = width;
        Height = height;
        Parent = parent;
        const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
        Bedrock.assign(count, 0.0f);
        Sediment.assign(count, 0.0f);
        Removed.assign(count, 0.0f);
        RemovedBefore.assign(count, 0.0f);
        Applied.assign(count, 0.0f);
        Rate.assign(count, 0.0f);
    }

    void ReboundController::Accumulate(const ReboundInputs& in, double now_yr)
    {
        const size_t width = static_cast<size_t>(Width);
        const size_t count = Bedrock.size();

        if (!HaveGround)
        {
            Bedrock.assign(in.BedrockH.begin(), in.BedrockH.end());
            Sediment.assign(in.SedimentH.begin(), in.SedimentH.end());
            Removed = FieldAt(Parent.FrameYr, Parent.RemovedM, now_yr, count);
            Applied = FieldAt(Parent.FrameYr, Parent.RiseM, now_yr, count);
            GroundYr = now_yr;
            HaveGround = true;
            return;
        }

        const float upliftM = static_cast<float>((now_yr - GroundYr) * in.UpliftScale);
        const float sedimentWeight = static_cast<float>(SedimentWeight());

        const math::FloatVector8 seaLevel = math::FloatVector8::Replicate(in.SeaLevelM);
        const math::FloatVector8 uplift = math::FloatVector8::Replicate(upliftM);
        const math::FloatVector8 weight = math::FloatVector8::Replicate(sedimentWeight);

        // the border of a level follows the level above, so only the cells inside it count
        for (size_t first = width; first + width < count; first += width)
        {
            size_t i = first + 1u;
            const size_t end = first + width - 1u;

            for (; i + 8u <= end; i += 8u)
            {
                const math::FloatVector8 ocean = math::FloatVector8::Load(in.OceanBase.data() + i);
                const math::FloatVector8 tectonic = math::FloatVector8::Load(in.UpliftRate.data() + i);
                const math::FloatVector8 host = math::FloatVector8::Load(in.HostU.data() + i);
                const math::FloatVector8 upliftRate = tectonic + host;
                const math::FloatVector8 bedrock = math::FloatVector8::Load(Bedrock.data() + i);
                const math::FloatVector8 bedrockNow = math::FloatVector8::Load(in.BedrockH.data() + i);
                const math::FloatVector8 rock = upliftRate.MultiplyAdd(uplift, bedrock) - bedrockNow;
                const math::FloatVector8 supply = math::FloatVector8::Load(in.SedSupply.data() + i);
                const math::FloatVector8 loose = math::FloatVector8::Load(Sediment.data() + i);
                const math::FloatVector8 looseNow = math::FloatVector8::Load(in.SedimentH.data() + i);
                const math::FloatVector8 sediment = supply.MultiplyAdd(uplift, loose) - looseNow;
                const math::FloatVector8 removed = math::FloatVector8::Load(Removed.data() + i);
                const math::FloatVector8 grown = removed + sediment.MultiplyAdd(weight, rock);
                const math::VectorMask8 isLand = ocean.CompareGreaterOrEqual(seaLevel);
                math::Select(isLand, removed, grown).Store(Removed.data() + i);
            }

            for (; i < end; ++i)
            {
                if (in.OceanBase[i] >= in.SeaLevelM)
                {
                    const float rock =
                        Bedrock[i] + ((in.UpliftRate[i] + in.HostU[i]) * upliftM) - in.BedrockH[i];
                    const float sediment = Sediment[i] + (in.SedSupply[i] * upliftM) - in.SedimentH[i];
                    Removed[i] += rock + (sediment * sedimentWeight);
                }
            }
        }

        std::ranges::copy(in.BedrockH.first(count), Bedrock.begin());
        std::ranges::copy(in.SedimentH.first(count), Sediment.begin());

        GroundYr = now_yr;
    }

    void ReboundController::PlanWindow(PlateSolver& plate, double strength, double now_yr, double end_yr)
    {
        const size_t count = Bedrock.size();
        const double windowYr = end_yr - now_yr;
        const std::vector<float> parentRise = FieldAt(Parent.FrameYr, Parent.RiseM, end_yr, count);
        std::vector<float> rise(count, 0.0f);

        // The first window has no erosion rate of its own yet: a finer level follows its parent alone.
        if (HaveWindow)
        {
            // The erosion of the last window goes on in the next one.
            const float ahead = static_cast<float>(windowYr / (now_yr - WindowStartYr));
            const std::vector<float> parentRemoved = FieldAt(Parent.FrameYr, Parent.RemovedM, end_yr, count);
            std::vector<float> load(count, 0.0f);

            const math::FloatVector8 aheadShare = math::FloatVector8::Replicate(ahead);

            // the last group overlaps the one before it, here and below; a level has more than 8 cells
            for (size_t next = 0u; next < count; next += 8u)
            {
                const size_t i = std::min(next, count - 8u);
                const math::FloatVector8 removed = math::FloatVector8::Load(Removed.data() + i);
                const math::FloatVector8 before = math::FloatVector8::Load(RemovedBefore.data() + i);
                const math::FloatVector8 change = removed - before;
                const math::FloatVector8 parentPart = math::FloatVector8::Load(parentRemoved.data() + i);
                (change.MultiplyAdd(aheadShare, removed) - parentPart).Store(load.data() + i);
            }

            plate.Solve(load, rise);
        }

        const math::FloatVector8 plateShare = math::FloatVector8::Replicate(static_cast<float>(strength));
        const math::FloatVector8 years = math::FloatVector8::Replicate(static_cast<float>(windowYr));
        size_t i = 0u;

        for (; i + 8u <= count; i += 8u)
        {
            const math::FloatVector8 own = math::FloatVector8::Load(rise.data() + i);
            const math::FloatVector8 inherited = math::FloatVector8::Load(parentRise.data() + i);
            const math::FloatVector8 wanted = plateShare.MultiplyAdd(own, inherited);
            ((wanted - math::FloatVector8::Load(Applied.data() + i)) / years).Store(Rate.data() + i);
            wanted.Store(Applied.data() + i);
        }

        for (; i < count; ++i)
        {
            const float wanted = parentRise[i] + (static_cast<float>(strength) * rise[i]);
            Rate[i] = (wanted - Applied[i]) / static_cast<float>(windowYr);
            Applied[i] = wanted;
        }

        RemovedBefore = Removed;
        HaveWindow = true;
        WindowStartYr = now_yr;
        WindowEndYr = end_yr;
    }

    std::vector<float> ReboundController::RiseAt(double time_yr) const
    {
        const float leftYr = static_cast<float>(std::max(WindowEndYr - time_yr, 0.0));
        std::vector<float> rise(Applied.size(), 0.0f);

        const math::FloatVector8 left = math::FloatVector8::Replicate(leftYr);

        for (size_t next = 0u; next < rise.size(); next += 8u)
        {
            const size_t i = std::min(next, rise.size() - 8u);
            const math::FloatVector8 rate = math::FloatVector8::Load(Rate.data() + i);
            (-rate).MultiplyAdd(left, math::FloatVector8::Load(Applied.data() + i)).Store(rise.data() + i);
        }

        return rise;
    }
}

namespace
{
    std::vector<float> FieldAt(std::span<const double> frame_yr, std::span<const std::vector<float>> frames, double time_yr, size_t count)
    {
        std::vector<float> field(count, 0.0f);

        if (frames.empty())
        {
            return field;
        }

        const planet::erosion::FrameBlend at = planet::erosion::BlendAt(frame_yr, time_yr);
        const std::vector<float>& before = frames[at.Before];
        const std::vector<float>& next = frames[at.Next];
        const float t = static_cast<float>(at.T);

        const math::FloatVector8 share = math::FloatVector8::Replicate(t);

        for (size_t group = 0u; group < count; group += 8u)
        {
            const size_t i = std::min(group, count - 8u);
            const math::FloatVector8 from = math::FloatVector8::Load(before.data() + i);
            const math::FloatVector8 change = math::FloatVector8::Load(next.data() + i) - from;
            change.MultiplyAdd(share, from).Store(field.data() + i);
        }

        return field;
    }

    void Multiply(std::span<const float> a, std::span<const float> b, size_t inner, std::span<float> out_c)
    {
        const size_t rowCount = a.size() / inner;
        const size_t columnCount = b.size() / inner;

        for (size_t r = 0u; r < rowCount; ++r)
        {
            float* outRow = out_c.data() + (r * columnCount);
            std::fill_n(outRow, columnCount, 0.0f);

            for (size_t k = 0u; k < inner; ++k)
            {
                const float weight = a[(r * inner) + k];
                const float* bRow = b.data() + (k * columnCount);

                for (size_t c = 0u; c < columnCount; ++c)
                {
                    outRow[c] += weight * bRow[c];
                }
            }
        }
    }

    std::vector<float> CosineTable(size_t samples, size_t modes, double length, bool modes_first)
    {
        std::vector<float> table(samples * modes, 0.0f);

        for (size_t sample = 0u; sample < samples; ++sample)
        {
            const double x = std::numbers::pi * (static_cast<double>(sample) + 0.5) / length;

            for (size_t mode = 0u; mode < modes; ++mode)
            {
                const size_t i = modes_first ? ((mode * samples) + sample) : ((sample * modes) + mode);
                table[i] = static_cast<float>(std::cos(x * static_cast<double>(mode)));
            }
        }

        return table;
    }
}
