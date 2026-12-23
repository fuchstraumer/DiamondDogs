#include "FoldFields.hpp"
#include "geo/Strata.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace
{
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

    [[nodiscard]] double AveragePath(const PathNoise& noise, const FoldPath& path) noexcept;
    // Sets the weights, and the spread from probes of straight paths. out_probes: the sorted values of those probes.
    [[nodiscard]] PathNoise MakePathNoise(double width_m, double stretch, uint32_t seed, std::vector<double>& out_probes);
    [[nodiscard]] double SmoothRange(double low, double high, double value) noexcept;
}

namespace planet::patch
{
    FoldPath FollowFolds(const FoldDirections& directions, const std::array<double, 2>& terrane_axis, std::array<double, 2> start) noexcept
    {
        const double ownCos = k_OwnAxisWeight * ((terrane_axis[0] * terrane_axis[0]) - (terrane_axis[1] * terrane_axis[1]));
        const double ownSin = k_OwnAxisWeight * 2.0 * terrane_axis[0] * terrane_axis[1];
        const double inverseDx = 1.0 / directions.DxM;

        const auto directionAt = [&](const std::array<double, 2>& place, const std::array<double, 2>& heading) -> std::array<double, 2>
        {
            const double gx = std::clamp((place[0] - directions.OriginM[0]) * inverseDx, 0.0, static_cast<double>(directions.Width - 1));
            const double gy = std::clamp((place[1] - directions.OriginM[1]) * inverseDx, 0.0, static_cast<double>(directions.Height - 1));
            const int32_t x0 = std::min(static_cast<int32_t>(gx), directions.Width - 2);
            const int32_t y0 = std::min(static_cast<int32_t>(gy), directions.Height - 2);
            const double tx = gx - static_cast<double>(x0);
            const double ty = gy - static_cast<double>(y0);
            const size_t i = (static_cast<size_t>(y0) * static_cast<size_t>(directions.Width)) + static_cast<size_t>(x0);
            const size_t j = i + static_cast<size_t>(directions.Width);

            const auto sample = [&](const std::vector<float>& field) -> double
            {
                const double top = std::lerp(static_cast<double>(field[i]), static_cast<double>(field[i + 1u]), tx);
                const double bottom = std::lerp(static_cast<double>(field[j]), static_cast<double>(field[j + 1u]), tx);
                return std::lerp(top, bottom, ty);
            };

            const double angle = 0.5 * std::atan2(sample(directions.Sin2) + ownSin, sample(directions.Cos2) + ownCos);
            const std::array<double, 2> axis{ std::cos(angle), std::sin(angle) };
            const bool isForward = ((axis[0] * heading[0]) + (axis[1] * heading[1])) >= 0.0;
            return isForward ? axis : std::array<double, 2>{ -axis[0], -axis[1] };
        };

        FoldPath path{};
        path[static_cast<size_t>(k_FoldPathSide)] = start;
        const std::array<double, 2> first = directionAt(start, terrane_axis);

        for (const int32_t side : { -1, 1 })
        {
            std::array<double, 2> place = start;
            std::array<double, 2> heading{ first[0] * static_cast<double>(side), first[1] * static_cast<double>(side) };

            for (int32_t step = 1; step <= k_FoldPathSide; ++step)
            {
                heading = directionAt(place, heading);
                place[0] += k_StepM * heading[0];
                place[1] += k_StepM * heading[1];
                path[static_cast<size_t>(k_FoldPathSide + (side * step))] = place;
            }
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

        for (size_t i = 0u; i < cellCount; ++i)
        {
            const auto byId = [](const TerraneStack& stack) -> int32_t { return stack.Facts.Id; };
            const size_t slot = static_cast<size_t>(std::ranges::lower_bound(io_stacks, static_cast<int32_t>(terrane_id[i]), {}, byId) - io_stacks.begin());
            slotOf[i] = static_cast<uint32_t>(slot);
            const TerraneStack& stack = io_stacks[slot];
            const TerraneStructure& structure = stack.Structure;
            const std::array<double, 2> place
            {
                directions.OriginM[0] + (static_cast<double>(i % static_cast<size_t>(directions.Width)) * directions.DxM),
                directions.OriginM[1] + (static_cast<double>(i / static_cast<size_t>(directions.Width)) * directions.DxM),
            };
            const std::array<double, 2> rough = geo::BendStrataEdge(place, k_RoughestWaveM, k_BendCells * directions.DxM);
            const FoldPath path = FollowFolds(directions, stack.Facts.FoldAxis, rough);
            const TerraneNoise& noise = noises[slot];
            fields.Band[i] = static_cast<float>(AveragePath(noise.Band, path));
            fault[i] = static_cast<float>(AveragePath(noise.Fault, path));

            // the folds are as steep as the planet's own shortening here
            const double shortening = fold_shortening.empty() ? 1.0 : static_cast<double>(fold_shortening[i]);
            const double dipDeg = std::lerp(structure.QuietDipDeg, structure.SteepDipDeg, 1.0 - SmoothRange(0.35, 0.85, shortening));
            // a sine wave of this steepest dip and wavelength has this spread
            const double spreadM = std::min(std::tan(dipDeg * k_DegToRad) * structure.FoldWavelengthM / (2.0 * std::numbers::pi * std::numbers::sqrt2), k_MostFoldSpreadM);
            const double liftM = spreadM * AveragePath(noise.Fold, path);
            fields.LiftM[i] = static_cast<float>(liftM);
            const double squeezePerYr = squeeze_per_my.empty() ? 0.0 : (1.0e-6 * static_cast<double>(squeeze_per_my[i]));
            fields.GrowthMPerYr[i] = static_cast<float>(k_FoldGain * squeezePerYr * liftM);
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
    double AveragePath(const PathNoise& noise, const FoldPath& path) noexcept
    {
        const double inverseWidth = 1.0 / noise.WidthM;
        double sum = 0.0;

        for (size_t i = 0u; i < path.size(); ++i)
        {
            sum += noise.Weights[i] * geo::StrataNoise(path[i][0] * inverseWidth, path[i][1] * inverseWidth, noise.Seed);
        }

        return sum * noise.InverseSpread;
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

        for (int32_t probe = 0; probe < k_ProbeCount; ++probe)
        {
            // even cover of a large square and of all directions (golden ratio steps)
            const double turn = static_cast<double>(probe) * 0.6180339887498949;
            const double angle = std::numbers::pi * (turn - std::floor(turn));
            const std::array<double, 2> centre{ 1.37 * width_m * static_cast<double>(probe % 64), 1.61 * width_m * static_cast<double>(probe / 64) };
            FoldPath path{};

            for (size_t i = 0u; i < path.size(); ++i)
            {
                const double along = k_StepM * (static_cast<double>(i) - static_cast<double>(planet::patch::k_FoldPathSide));
                path[i] = { centre[0] + (along * std::cos(angle)), centre[1] + (along * std::sin(angle)) };
            }

            const double value = AveragePath(noise, path);
            out_probes[static_cast<size_t>(probe)] = value;
            squares += value * value;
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
