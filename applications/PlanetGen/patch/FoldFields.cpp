#include "FoldFields.hpp"
#include "geo/Strata.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace
{
    using math::DoubleVector;
    using planet::patch::FoldDirections;
    using planet::patch::FoldPath;
    using planet::patch::TerraneStructure;

    constexpr double k_StepM{ 4000.0 };
    // the pull of the terrane's own axis: it wins only where the planet has almost no folds
    constexpr double k_OwnAxisWeight{ 0.03 };
    // a band is never drawn out further than the path reaches
    constexpr double k_MostAlongM{ 30000.0 };
    // wide folds stay flat: they bend by at most this much, as a spread
    constexpr double k_MostFoldSpreadM{ 700.0 };
    // the wavelength of tight folds
    constexpr double k_GrowingFoldWaveM{ 22000.0 };
    // A bent layer of spread s and wavelength w is shorter by 2 pi^2 s^2 / w^2, so a tight fold grows by this many times the squeeze.
    constexpr double k_FoldGain{ (k_GrowingFoldWaveM * k_GrowingFoldWaveM) / (4.0 * std::numbers::pi * std::numbers::pi * k_MostFoldSpreadM * k_MostFoldSpreadM) };
    constexpr int32_t k_ProbeCount{ 2048 };
    constexpr double k_RoughestWaveM{ 7500.0 };
    constexpr double k_BendCells{ 2.5 };
    constexpr double k_DegToRad{ std::numbers::pi / 180.0 };
    constexpr uint32_t k_BandSalt{ 0x17150E9Du };
    constexpr uint32_t k_FaultSalt{ 0x78DDE6E4u };
    constexpr uint32_t k_FoldSalt{ 0x3C6EF372u };
    constexpr size_t k_Lanes{ 4u };
    static_assert(k_ProbeCount % static_cast<int32_t>(k_Lanes) == 0);

    // Four paths, one per lane: { x of each path, y of each path } for every point.
    using PathLanes = std::array<std::array<DoubleVector, 2>, std::tuple_size_v<FoldPath>>;

    // Cells of one terrane that wait until there is one for every lane.
    struct PendingCells
    {
        std::array<size_t, k_Lanes> Cells{};
        size_t Count{ 0u };
    };

    // Noise averaged along a path, for one width across it.
    struct PathNoise
    {
        double WidthM{ 1.0 };
        uint32_t Seed{ 0u };
        std::array<double, std::tuple_size_v<FoldPath>> Weights{};
        double InverseSpread{ 1.0 };
    };

    struct TerraneNoise
    {
        PathNoise Band;
        PathNoise Fault;
        PathNoise Fold;
    };

    // FollowFolds for four starts, each in its lane: { x of each start, y of each start }
    void FollowFolds4(const FoldDirections& directions,
                      const std::array<double, 2>& terrane_axis,
                      const std::array<DoubleVector, 2>& start,
                      PathLanes& out_paths) noexcept;
    // std::lerp of each lane, with its bits, for t in [0, 1]
    [[nodiscard]] DoubleVector Lerp4(DoubleVector a, DoubleVector b, DoubleVector t) noexcept;
    // the average of each path, in its lane
    [[nodiscard]] DoubleVector AveragePath4(const PathNoise& noise, const PathLanes& paths) noexcept;
    // Sets the weights, and the spread from probes of straight paths. out_probes: the sorted values of those probes.
    [[nodiscard]] PathNoise MakePathNoise(double width_m, double stretch, uint32_t seed, std::vector<double>& out_probes);
    [[nodiscard]] double SmoothRange(double low, double high, double value) noexcept;
}

namespace planet::patch
{
    FoldPath FollowFolds(const FoldDirections& directions, const std::array<double, 2>& terrane_axis, std::array<double, 2> start) noexcept
    {
        PathLanes lanes;
        FollowFolds4(directions, terrane_axis, { DoubleVector::Replicate(start[0]), DoubleVector::Replicate(start[1]) }, lanes);
        FoldPath path{};

        for (size_t i = 0u; i < path.size(); ++i)
        {
            path[i] = { lanes[i][0].x(), lanes[i][1].x() };
        }

        return path;
    }

    FoldFields BuildFoldFields(const FoldDirections& directions,
                               std::span<const float> fold_shortening,
                               std::span<const float> squeeze_per_my,
                               std::span<const float> terrane_id,
                               std::span<TerraneStack> io_stacks)
    {
        std::vector<TerraneNoise> noises(io_stacks.size());
        std::vector<double> probes;

        for (size_t slot = 0u; slot < io_stacks.size(); ++slot)
        {
            TerraneStack& stack = io_stacks[slot];
            const TerraneStructure& structure = stack.Structure;
            const uint32_t seed = stack.Params.Seed;
            noises[slot].Fault = MakePathNoise(structure.FaultSpacingM, structure.Stretch, seed ^ k_FaultSalt, probes);
            // gradient noise repeats about every two cells of its grid
            noises[slot].Fold = MakePathNoise(0.5 * structure.FoldWavelengthM, structure.Stretch, seed ^ k_FoldSalt, probes);
            noises[slot].Band = MakePathNoise(structure.BandWidthM, structure.Stretch, seed ^ k_BandSalt, probes);
            const double place = std::clamp(structure.BandShare, 0.0, 1.0) * static_cast<double>(probes.size() - 1u);
            stack.Stack.Bands.Threshold = probes[static_cast<size_t>(std::lround(place))];
        }

        const size_t cellCount = terrane_id.size();
        FoldFields fields
        {
            .Band = std::vector<float>(cellCount),
            .FaultM = std::vector<float>(cellCount),
            .LiftM = std::vector<float>(cellCount),
            .GrowthMPerYr = std::vector<float>(cellCount),
        };
        std::vector<float> fault(cellCount);
        std::vector<uint32_t> slotOf(cellCount);

        // one terrane per group, so all lanes share the noise seeds and widths
        const auto buildCells = [&](size_t slot, const std::array<size_t, k_Lanes>& cells)
        {
            const TerraneStack& stack = io_stacks[slot];
            const TerraneStructure& structure = stack.Structure;
            std::array<double, k_Lanes> placeX{};
            std::array<double, k_Lanes> placeY{};

            for (size_t lane = 0u; lane < k_Lanes; ++lane)
            {
                placeX[lane] = directions.OriginM[0] + (static_cast<double>(cells[lane] % static_cast<size_t>(directions.Width)) * directions.DxM);
                placeY[lane] = directions.OriginM[1] + (static_cast<double>(cells[lane] / static_cast<size_t>(directions.Width)) * directions.DxM);
            }

            const std::array<DoubleVector, 2> place{ DoubleVector::Load(placeX.data()), DoubleVector::Load(placeY.data()) };
            const std::array<DoubleVector, 2> rough = geo::BendStrataEdge4(place, k_RoughestWaveM, k_BendCells * directions.DxM);
            PathLanes pathLanes;
            FollowFolds4(directions, stack.Facts.FoldAxis, rough, pathLanes);

            const TerraneNoise& noise = noises[slot];
            std::array<double, k_Lanes> band{};
            std::array<double, k_Lanes> faultNoise{};
            std::array<double, k_Lanes> foldNoise{};
            AveragePath4(noise.Band, pathLanes).Store(band.data());
            AveragePath4(noise.Fault, pathLanes).Store(faultNoise.data());
            AveragePath4(noise.Fold, pathLanes).Store(foldNoise.data());

            for (size_t lane = 0u; lane < k_Lanes; ++lane)
            {
                const size_t i = cells[lane];
                fields.Band[i] = static_cast<float>(band[lane]);
                fault[i] = static_cast<float>(faultNoise[lane]);

                // the folds are as steep as the planet's own shortening here
                const double shortening = fold_shortening.empty() ? 1.0 : static_cast<double>(fold_shortening[i]);
                const double dipDeg = std::lerp(structure.QuietDipDeg, structure.SteepDipDeg, 1.0 - SmoothRange(0.35, 0.85, shortening));
                // a sine wave of this steepest dip and wavelength has this spread
                const double spreadM = std::min(std::tan(dipDeg * k_DegToRad) * structure.FoldWavelengthM / (2.0 * std::numbers::pi * std::numbers::sqrt2), k_MostFoldSpreadM);
                const double liftM = spreadM * foldNoise[lane];
                fields.LiftM[i] = static_cast<float>(liftM);
                const double squeezePerYr = squeeze_per_my.empty() ? 0.0 : (1.0e-6 * static_cast<double>(squeeze_per_my[i]));
                fields.GrowthMPerYr[i] = static_cast<float>(k_FoldGain * squeezePerYr * liftM);
            }
        };

        std::vector<PendingCells> pending(io_stacks.size());

        for (size_t i = 0u; i < cellCount; ++i)
        {
            const auto byId = [](const TerraneStack& stack) -> int32_t { return stack.Facts.Id; };
            const size_t slot = static_cast<size_t>(std::ranges::lower_bound(io_stacks, static_cast<int32_t>(terrane_id[i]), {}, byId) - io_stacks.begin());
            slotOf[i] = static_cast<uint32_t>(slot);
            PendingCells& waiting = pending[slot];
            waiting.Cells[waiting.Count] = i;
            ++waiting.Count;

            if (waiting.Count == k_Lanes)
            {
                buildCells(slot, waiting.Cells);
                waiting.Count = 0u;
            }
        }

        for (size_t slot = 0u; slot < pending.size(); ++slot)
        {
            PendingCells& waiting = pending[slot];

            if (waiting.Count == 0u)
            {
                continue;
            }

            // the spare lanes do the first cell again, which writes the same values
            std::fill(waiting.Cells.begin() + static_cast<std::ptrdiff_t>(waiting.Count), waiting.Cells.end(), waiting.Cells[0]);
            buildCells(slot, waiting.Cells);
        }

        for (size_t i = 0u; i < cellCount; ++i)
        {
            const TerraneStructure& structure = io_stacks[slotOf[i]].Structure;
            const int32_t x = static_cast<int32_t>(i % static_cast<size_t>(directions.Width));
            const int32_t y = static_cast<int32_t>(i / static_cast<size_t>(directions.Width));

            // the slope of the fault noise, from neighbours of the same terrane
            const auto slope = [&](bool has_before, bool has_after, size_t stride) -> double
            {
                const size_t before = (has_before && slotOf[i - stride] == slotOf[i]) ? (i - stride) : i;
                const size_t after = (has_after && slotOf[i + stride] == slotOf[i]) ? (i + stride) : i;
                const double span = static_cast<double>((after - before) / stride) * directions.DxM;
                return (span > 0.0) ? ((static_cast<double>(fault[after]) - static_cast<double>(fault[before])) / span) : 0.0;
            };

            const double slopeX = slope(x > 0, x + 1 < directions.Width, 1u);
            const double slopeY = slope(y > 0, y + 1 < directions.Height, static_cast<size_t>(directions.Width));
            // A fault runs where its noise changes sign. On a flat top of the noise near 0 there is none.
            const double steepness = std::max(std::hypot(slopeX, slopeY), 1.0 / structure.FaultSpacingM);
            const double away = static_cast<double>(fault[i]) / steepness;
            fields.FaultM[i] = static_cast<float>(std::min(std::abs(away), structure.FaultSpacingM));
            fields.LiftM[i] += static_cast<float>(0.5 * structure.FaultThrowM * std::clamp(away / directions.DxM, -1.0, 1.0));
        }

        return fields;
    }
}

namespace
{
    void FollowFolds4(const FoldDirections& directions,
                      const std::array<double, 2>& terrane_axis,
                      const std::array<DoubleVector, 2>& start,
                      PathLanes& out_paths) noexcept
    {
        const DoubleVector ownCos = DoubleVector::Replicate(k_OwnAxisWeight * ((terrane_axis[0] * terrane_axis[0]) - (terrane_axis[1] * terrane_axis[1])));
        const DoubleVector ownSin = DoubleVector::Replicate(k_OwnAxisWeight * 2.0 * terrane_axis[0] * terrane_axis[1]);
        const DoubleVector inverseDx = DoubleVector::Replicate(1.0 / directions.DxM);
        const DoubleVector originX = DoubleVector::Replicate(directions.OriginM[0]);
        const DoubleVector originY = DoubleVector::Replicate(directions.OriginM[1]);
        const DoubleVector lastX = DoubleVector::Replicate(static_cast<double>(directions.Width - 1));
        const DoubleVector lastY = DoubleVector::Replicate(static_cast<double>(directions.Height - 1));
        const DoubleVector lastCellX = DoubleVector::Replicate(static_cast<double>(directions.Width - 2));
        const DoubleVector lastCellY = DoubleVector::Replicate(static_cast<double>(directions.Height - 2));
        const DoubleVector zero = DoubleVector::Zero();
        const DoubleVector stepM = DoubleVector::Replicate(k_StepM);
        const size_t width = static_cast<size_t>(directions.Width);
        const math::IntVector4 rowStride = math::IntVector4::Replicate(directions.Width);

        // turns io_heading to the local direction at each place, on the side that it already points to
        const auto turnToFolds = [&](const std::array<DoubleVector, 2>& place, std::array<DoubleVector, 2>& io_heading)
        {
            const DoubleVector gx = lastX.Min(zero.Max((place[0] - originX) * inverseDx));
            const DoubleVector gy = lastY.Min(zero.Max((place[1] - originY) * inverseDx));
            const DoubleVector x0 = lastCellX.Min(gx.Floor());
            const DoubleVector y0 = lastCellY.Min(gy.Floor());
            const DoubleVector tx = gx - x0;
            const DoubleVector ty = gy - y0;
            std::array<int32_t, k_Lanes> at{};
            ((y0.ToInt() * rowStride) + x0.ToInt()).Store(at.data());

            const auto sample = [&](const std::vector<float>& field) -> DoubleVector
            {
                const auto corner = [&](size_t offset) -> DoubleVector
                {
                    return DoubleVector
                    {
                        static_cast<double>(field[static_cast<size_t>(at[0]) + offset]),
                        static_cast<double>(field[static_cast<size_t>(at[1]) + offset]),
                        static_cast<double>(field[static_cast<size_t>(at[2]) + offset]),
                        static_cast<double>(field[static_cast<size_t>(at[3]) + offset]),
                    };
                };

                const DoubleVector top = Lerp4(corner(0u), corner(1u), tx);
                const DoubleVector bottom = Lerp4(corner(width), corner(width + 1u), tx);
                return Lerp4(top, bottom, ty);
            };

            std::array<double, k_Lanes> sines{};
            std::array<double, k_Lanes> cosines{};
            (sample(directions.Sin2) + ownSin).Store(sines.data());
            (sample(directions.Cos2) + ownCos).Store(cosines.data());

            // std:: per lane: the math:: forms give other bits
            for (size_t lane = 0u; lane < k_Lanes; ++lane)
            {
                const double angle = 0.5 * std::atan2(sines[lane], cosines[lane]);
                cosines[lane] = std::cos(angle);
                sines[lane] = std::sin(angle);
            }

            const DoubleVector axisX = DoubleVector::Load(cosines.data());
            const DoubleVector axisY = DoubleVector::Load(sines.data());
            const math::VectorMaskD isForward = axisX.MultiplyAdd(io_heading[0], axisY * io_heading[1]).CompareGreaterOrEqual(zero);
            io_heading[0] = math::Select(isForward, -axisX, axisX);
            io_heading[1] = math::Select(isForward, -axisY, axisY);
        };

        std::array<DoubleVector, 2> first{ DoubleVector::Replicate(terrane_axis[0]), DoubleVector::Replicate(terrane_axis[1]) };
        turnToFolds(start, first);
        out_paths[static_cast<size_t>(planet::patch::k_FoldPathSide)] = start;

        // the two sides of the paths are independent, so they step in turn and their libm calls overlap
        std::array<std::array<DoubleVector, 2>, 2> places{ start, start };
        std::array<std::array<DoubleVector, 2>, 2> headings{ { { -first[0], -first[1] }, first } };

        for (int32_t step = 1; step <= planet::patch::k_FoldPathSide; ++step)
        {
            for (size_t side = 0u; side < 2u; ++side)
            {
                std::array<DoubleVector, 2>& place = places[side];
                std::array<DoubleVector, 2>& heading = headings[side];
                turnToFolds(place, heading);
                place[0] = stepM.MultiplyAdd(heading[0], place[0]);
                place[1] = stepM.MultiplyAdd(heading[1], place[1]);
                const int32_t index = planet::patch::k_FoldPathSide + ((side == 0u) ? -step : step);
                out_paths[static_cast<size_t>(index)] = place;
            }
        }
    }

    DoubleVector Lerp4(DoubleVector a, DoubleVector b, DoubleVector t) noexcept
    {
        // the branches of the MSVC library's std::lerp, as selects
        const DoubleVector zero = DoubleVector::Zero();
        const DoubleVector one = DoubleVector::Replicate(1.0);
        const DoubleVector along = t.MultiplyAdd(b - a, a);
        const DoubleVector rising = math::Select(along.CompareGreater(b), along, b);
        const DoubleVector falling = math::Select(b.CompareGreater(along), along, b);
        DoubleVector result = math::Select(b.CompareGreater(a), falling, rising);
        result = math::Select(t.CompareGreaterOrEqual(one), result, b);

        const math::VectorMaskD signsDiffer = (zero.CompareGreaterOrEqual(a) & b.CompareGreaterOrEqual(zero)) |
                                              (a.CompareGreaterOrEqual(zero) & zero.CompareGreaterOrEqual(b));
        return math::Select(signsDiffer, result, t.MultiplyAdd(b, (one - t) * a));
    }

    DoubleVector AveragePath4(const PathNoise& noise, const PathLanes& paths) noexcept
    {
        const DoubleVector inverseWidth = DoubleVector::Replicate(1.0 / noise.WidthM);
        DoubleVector sum = DoubleVector::Zero();

        for (size_t i = 0u; i < paths.size(); ++i)
        {
            const DoubleVector value = geo::StrataNoise4(paths[i][0] * inverseWidth, paths[i][1] * inverseWidth, noise.Seed);
            // fused, one path per lane: each sum keeps the order of its points
            sum = value.MultiplyAdd(DoubleVector::Replicate(noise.Weights[i]), sum);
        }

        return sum * DoubleVector::Replicate(noise.InverseSpread);
    }

    PathNoise MakePathNoise(double width_m, double stretch, uint32_t seed, std::vector<double>& out_probes)
    {
        PathNoise noise{ .WidthM = width_m, .Seed = seed };
        const double alongM = std::min(0.5 * width_m * stretch, k_MostAlongM);
        double total = 0.0;

        for (size_t i = 0u; i < noise.Weights.size(); ++i)
        {
            const double away = k_StepM * (static_cast<double>(i) - static_cast<double>(planet::patch::k_FoldPathSide)) / alongM;
            noise.Weights[i] = std::exp(-0.5 * away * away);
            total += noise.Weights[i];
        }

        for (double& weight : noise.Weights)
        {
            weight /= total;
        }

        out_probes.resize(static_cast<size_t>(k_ProbeCount));
        double squares = 0.0;

        for (int32_t first = 0; first < k_ProbeCount; first += static_cast<int32_t>(k_Lanes))
        {
            std::array<double, k_Lanes> cosines{};
            std::array<double, k_Lanes> sines{};
            std::array<double, k_Lanes> centreX{};
            std::array<double, k_Lanes> centreY{};

            for (size_t lane = 0u; lane < k_Lanes; ++lane)
            {
                const int32_t probe = first + static_cast<int32_t>(lane);
                // even cover of a large square and of all directions (golden ratio steps)
                const double turn = static_cast<double>(probe) * 0.6180339887498949;
                const double angle = std::numbers::pi * (turn - std::floor(turn));
                cosines[lane] = std::cos(angle);
                sines[lane] = std::sin(angle);
                centreX[lane] = 1.37 * width_m * static_cast<double>(probe % 64);
                centreY[lane] = 1.61 * width_m * static_cast<double>(probe / 64);
            }

            PathLanes paths;

            for (size_t i = 0u; i < paths.size(); ++i)
            {
                const DoubleVector along = DoubleVector::Replicate(k_StepM * (static_cast<double>(i) - static_cast<double>(planet::patch::k_FoldPathSide)));
                paths[i][0] = DoubleVector::Load(cosines.data()).MultiplyAdd(along, DoubleVector::Load(centreX.data()));
                paths[i][1] = DoubleVector::Load(sines.data()).MultiplyAdd(along, DoubleVector::Load(centreY.data()));
            }

            AveragePath4(noise, paths).Store(&out_probes[static_cast<size_t>(first)]);

            for (size_t lane = 0u; lane < k_Lanes; ++lane)
            {
                const double value = out_probes[static_cast<size_t>(first) + lane];
                squares += value * value;
            }
        }

        noise.InverseSpread = 1.0 / std::sqrt(squares / static_cast<double>(k_ProbeCount));

        for (double& probe : out_probes)
        {
            probe *= noise.InverseSpread;
        }

        std::ranges::sort(out_probes);
        return noise;
    }

    double SmoothRange(double low, double high, double value) noexcept
    {
        const double t = std::clamp((value - low) / (high - low), 0.0, 1.0);
        return t * t * (3.0 - (2.0 * t));
    }
}
