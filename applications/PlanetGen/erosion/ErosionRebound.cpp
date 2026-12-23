#include "ErosionRebound.hpp"
#include "ErosionAnchor.hpp"
#include <algorithm>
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

    PlateSolver::PlateSolver(int32_t _width, int32_t _height, double dx_m, double plate_km) :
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

        columns = makeAxis(_width, true);
        rows = makeAxis(_height, false);
        const size_t blocksX = static_cast<size_t>(columns.Blocks);
        const size_t blocksY = static_cast<size_t>(rows.Blocks);
        blockLoad.assign(blocksX * blocksY, 0.0f);
        halfway.assign(blocksX * blocksY, 0.0f);
        modes.assign(blocksX * blocksY, 0.0f);
        modeRows.assign(static_cast<size_t>(_height) * blocksX, 0.0f);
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

        for (size_t by = 0u; by < blocksY; ++by)
        {
            for (size_t bx = 0u; bx < blocksX; ++bx)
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
        for (size_t m = 0u; m < blocksY; ++m)
        {
            for (size_t n = 0u; n < blocksX; ++n)
            {
                const double k2 = (rows.WaveNumber[m] * rows.WaveNumber[m]) + (columns.WaveNumber[n] * columns.WaveNumber[n]);
                const double norm = ((m == 0u) ? 1.0 : 2.0) * ((n == 0u) ? 1.0 : 2.0) / static_cast<double>(blocksX * blocksY);
                modes[(m * blocksX) + n] *= static_cast<float>(norm * ReboundRatio() / (1.0 + (flexuralM4 * k2 * k2)));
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

        for (size_t i = 0u; i < count; ++i)
        {
            const size_t x = i % width;
            const bool border = (x == 0u) || (x + 1u == width) || (i < width) || (i + width >= count);

            if (!border && (in.OceanBase[i] >= in.SeaLevelM))
            {
                const float rock = Bedrock[i] + ((in.UpliftRate[i] + in.HostU[i]) * upliftM) - in.BedrockH[i];
                const float sediment = Sediment[i] + (in.SedSupply[i] * upliftM) - in.SedimentH[i];
                Removed[i] += rock + (sediment * sedimentWeight);
            }

            Bedrock[i] = in.BedrockH[i];
            Sediment[i] = in.SedimentH[i];
        }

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

            for (size_t i = 0u; i < count; ++i)
            {
                load[i] = Removed[i] + ((Removed[i] - RemovedBefore[i]) * ahead) - parentRemoved[i];
            }

            plate.Solve(load, rise);
        }

        for (size_t i = 0u; i < count; ++i)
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

        for (size_t i = 0u; i < rise.size(); ++i)
        {
            rise[i] = Applied[i] - (Rate[i] * leftYr);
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

        for (size_t i = 0u; i < count; ++i)
        {
            field[i] = before[i] + ((next[i] - before[i]) * t);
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
