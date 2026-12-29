#include "MantleSchedule.hpp"
#include "SphereConstants.hpp"
#include "SphereMesh.hpp"
#include "SphereNoise.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <optional>
#include <span>
#include <vector>

namespace continuum::sphere
{

using math::Double3;

namespace
{
    constexpr size_t k_DefaultCellCount = 6u;
    constexpr size_t k_BisectorSamples = 128u;
    constexpr size_t k_DefaultMaxBeltsPerWave = 7u;
    constexpr double k_DefaultWaveMy = 210.0;
    constexpr double k_SwitchJitterMy = 35.0;
    constexpr double k_CenterJitterRad = 15.0 * std::numbers::pi / 180.0;
    constexpr double k_MinBeltRad = 26.0 * std::numbers::pi / 180.0;
    constexpr double k_PolarSoftStartZ = 0.82;     // ~55 deg latitude: lightly disfavor polar belts above this
    constexpr double k_PolarBeltKeyPenalty = 0.25; // light preference against polar belts without banning them
    constexpr double k_GoldenAngle = 2.39996322972865332;
    constexpr double k_BisectorStepRad = 2.0 * std::numbers::pi / static_cast<double>(k_BisectorSamples);

    struct Belt
    {
        Double3 Start;
        Double3 End;
        double Key{ 0.0 };
    };

    struct SourceWindow
    {
        double OnMy;
        double OffMy;
    };

    struct SampleAngle
    {
        double Cos;
        double Sin;
    };

    using BisectorAngles = std::array<SampleAngle, k_BisectorSamples>;

    BisectorAngles MakeBisectorAngles() noexcept;
    std::vector<Double3> PlaceCellCenters(uint64_t& state, size_t cell_count);
    std::optional<Belt> FindBelt(std::span<const Double3> centers,
                                 const BisectorAngles& angles,
                                 size_t first,
                                 size_t second,
                                 double min_belt_rad) noexcept;
    SourceWindow DrawWindow(uint64_t& state,
                            double wave_start,
                            double wave_my,
                            double switch_jitter_my) noexcept;
    MantleSourceSpec MakeHotspot(uint64_t& state,
                                 double after_end,
                                 double planet_radius_km,
                                 double frequency) noexcept;
    MantleSourceSpec MakeLipTrap(const Double3& center, double start_my) noexcept;
    double PolarWeight(double abs_z) noexcept;
    void SetWindow(MantleSourceSpec& source, const SourceWindow& window, double fade_my) noexcept;
}

std::vector<MantleSourceSpec> BuildConvectionCells(uint32_t seed,
                                                   double span_my,
                                                   double planet_radius_km,
                                                   const DriveShapeSpec& drive_shape)
{
    const size_t cellCount = static_cast<size_t>(std::clamp(drive_shape.CellCount, 4, 16));
    const double cellScale = (cellCount == k_DefaultCellCount)
        ? 1.0
        : std::sqrt(static_cast<double>(k_DefaultCellCount) / static_cast<double>(cellCount));
    const size_t maxBelts = (cellCount == k_DefaultCellCount)
        ? k_DefaultMaxBeltsPerWave
        : static_cast<size_t>(std::lround(static_cast<double>(cellCount)
                                          * (static_cast<double>(k_DefaultMaxBeltsPerWave)
                                             / static_cast<double>(k_DefaultCellCount))));
    const double waveMy = std::max(drive_shape.WaveMy, 30.0);
    const double fadeMy = std::max(10.0, std::clamp(drive_shape.WaveBlend, 0.0, 1.0) * waveMy);
    const double speedScale = std::clamp(drive_shape.SpeedScale, 0.1, 2.0);
    const double switchJitterMy = k_SwitchJitterMy * (waveMy / k_DefaultWaveMy);
    const double minBeltRad = k_MinBeltRad * cellScale;
    const int32_t lipPerWave = std::clamp(drive_shape.LipPerWave, 0, 8);
    const int32_t hotspotCount = std::clamp(drive_shape.HotspotCount, 0, 24);

    // The plumes have their own numbers, so that the number of waves does not change them
    uint64_t state = MixSeed64(static_cast<uint64_t>(seed) ^ 0x63656c6c7331ull);
    uint64_t hotspotState = MixSeed64(static_cast<uint64_t>(seed) ^ 0x706c756d6573ull);
    const double afterEnd = span_my + k_SourceSwitchRampMy;
    const BisectorAngles angles = MakeBisectorAngles();
    std::vector<MantleSourceSpec> sources;

    // A wave comes in before its start time, by half its fade and its jitter at most
    const double earliestStartMy = switchJitterMy + ((0.5 + drive_shape.TimeJitter) * fadeMy);

    for (int32_t wave = 0; (static_cast<double>(wave) * waveMy) - earliestStartMy < span_my; ++wave)
    {
        const double waveStart = static_cast<double>(wave) * waveMy;
        const std::vector<Double3> centers = PlaceCellCenters(state, cellCount);

        // Spreading ridges across the cell interiors, with about the speed of the downwelling belts
        for (const Double3& center : centers)
        {
            const Double3 along = NormalizedOrPole(center.Cross(SeedDirection(state)));
            const double halfArc = (22.0 + (8.0 * SeedUniform(state))) * cellScale * std::numbers::pi / 180.0;
            MantleSourceSpec ridge{};
            ridge.Start = PointOnArc(center, along, -halfArc);
            ridge.End = PointOnArc(center, along, halfArc);
            ridge.RadiusKm = 550.0 * cellScale;
            ridge.UpwellingKmPerMy = (22.0 + (6.0 * SeedUniform(state))) * speedScale;
            ridge.SwellKm = 0.75;
            SetWindow(ridge, DrawWindow(state, waveStart, waveMy, switchJitterMy), fadeMy);
            sources.push_back(ridge);
        }

        std::vector<Belt> belts;

        for (size_t i = 0; i < cellCount; ++i)
        {
            for (size_t j = i + 1u; j < cellCount; ++j)
            {
                std::optional<Belt> belt = FindBelt(centers, angles, i, j, minBeltRad);

                if (belt.has_value())
                {
                    const Double3 mid = NormalizedOrPole(belt->Start + belt->End);
                    belt->Key = SeedUniform(state) + (k_PolarBeltKeyPenalty * PolarWeight(std::abs(mid.z)));
                    belts.push_back(*belt);
                }
            }
        }

        std::ranges::sort(belts, {}, &Belt::Key);
        belts.resize(std::min(belts.size(), maxBelts));

        for (const Belt& belt : belts)
        {
            MantleSourceSpec source{};
            source.Start = belt.Start;
            source.End = belt.End;
            source.RadiusKm = 420.0 * cellScale;
            source.UpwellingKmPerMy = -(22.0 + (6.0 * SeedUniform(state))) * speedScale;
            const double swirlSign = (SeedUniform(state) < 0.5) ? -1.0 : 1.0;
            source.SwirlKmPerMy = swirlSign * (5.0 + (5.0 * SeedUniform(state))) * speedScale;
            source.SwellKm = -0.85;
            SetWindow(source, DrawWindow(state, waveStart, waveMy, switchJitterMy), fadeMy);
            sources.push_back(source);
        }

        // Staggered flood basalt traps per wave
        for (int32_t trap = 0; trap < lipPerWave; ++trap)
        {
            const size_t cell =
                static_cast<size_t>(SeedUniform(state) * static_cast<double>(cellCount)) % cellCount;
            const double frac = (lipPerWave <= 1)
                ? 0.45
                : (0.25 + (0.55 * static_cast<double>(trap) / static_cast<double>(lipPerWave - 1)));
            const double trapMy = waveStart + (frac * waveMy);

            if (trapMy < span_my)
            {
                sources.push_back(MakeLipTrap(centers[cell], trapMy));
            }
        }
    }

    for (int32_t h = 0; h < hotspotCount; ++h)
    {
        sources.push_back(MakeHotspot(hotspotState, afterEnd, planet_radius_km, drive_shape.HotspotFrequency));
    }

    return sources;
}

namespace
{
    BisectorAngles MakeBisectorAngles() noexcept
    {
        BisectorAngles angles{};

        for (size_t s = 0; s < k_BisectorSamples; ++s)
        {
            const double theta =
                2.0 * std::numbers::pi * static_cast<double>(s) / static_cast<double>(k_BisectorSamples);
            angles[s] = SampleAngle{ .Cos = std::cos(theta), .Sin = std::sin(theta) };
        }

        return angles;
    }

    // A Fibonacci lattice in a random orientation, each centre moved by up to 15 degrees
    std::vector<Double3> PlaceCellCenters(uint64_t& state, size_t cell_count)
    {
        const Double3 rotZ = SeedDirection(state);
        const Double3 rotX = NormalizedOrPole(rotZ.Cross(SeedDirection(state)));
        const Double3 rotY = rotZ.Cross(rotX);
        std::vector<Double3> centers(cell_count);

        for (size_t i = 0; i < cell_count; ++i)
        {
            const double z = 1.0 - (2.0 * (static_cast<double>(i) + 0.5) / static_cast<double>(cell_count));
            const double radius = std::sqrt(std::max(0.0, 1.0 - (z * z)));
            const double phi = k_GoldenAngle * static_cast<double>(i);
            const Double3 base = NormalizedOrPole(rotX * (radius * std::cos(phi))
                                                  + rotY * (radius * std::sin(phi))
                                                  + rotZ * z);
            const Double3 jitterDir = NormalizedOrPole(base.Cross(SeedDirection(state)));
            const double jitterRad = k_CenterJitterRad * SeedUniform(state);
            centers[i] = NormalizedOrPole(PointOnArc(base, jitterDir, jitterRad));
        }

        return centers;
    }

    // The Voronoi edge between two cells: the part of their bisector circle on which no other centre is
    // closer
    std::optional<Belt> FindBelt(std::span<const Double3> centers,
                                 const BisectorAngles& angles,
                                 size_t first,
                                 size_t second,
                                 double min_belt_rad) noexcept
    {
        const Double3 between = centers[second] - centers[first];
        const double distance = between.Length();

        if (distance < 1e-6)
        {
            return std::nullopt;
        }

        const Double3 normal = between * (1.0 / distance);
        const Double3 reference =
            (std::abs(normal.z) < 0.8) ? Double3{ 0.0, 0.0, 1.0 } : Double3{ 1.0, 0.0, 0.0 };
        const Double3 u = NormalizedOrPole(normal.Cross(reference));
        const Double3 v = normal.Cross(u);
        std::array<bool, k_BisectorSamples> onEdge{};
        const size_t cellCount = centers.size();

        for (size_t s = 0; s < k_BisectorSamples; ++s)
        {
            const Double3 point = u * angles[s].Cos + v * angles[s].Sin;
            const double pairDot = point.Dot(centers[first]);
            onEdge[s] = true;

            for (size_t k = 0; k < cellCount; ++k)
            {
                const bool closer = point.Dot(centers[k]) > pairDot + 1e-9;
                onEdge[s] = onEdge[s] && (k == first || k == second || !closer);
            }
        }

        const double edgeSamples = static_cast<double>(std::ranges::count(onEdge, true));
        const auto isEdgeStart = [&onEdge](size_t s) noexcept
        {
            return onEdge[s] && !onEdge[(s + k_BisectorSamples - 1u) % k_BisectorSamples];
        };
        size_t start = 0;

        while (start < k_BisectorSamples && !isEdgeStart(start))
        {
            ++start;
        }

        const double edgeRad = 2.0 * std::numbers::pi * edgeSamples / static_cast<double>(k_BisectorSamples);

        // No start: the edge is empty or a full circle
        if (start == k_BisectorSamples || edgeRad < min_belt_rad)
        {
            return std::nullopt;
        }

        const double trim = 0.10 * edgeSamples;
        const double startRad = k_BisectorStepRad * (static_cast<double>(start) + trim);
        const double endRad = k_BisectorStepRad * (static_cast<double>(start) + edgeSamples - trim);
        return Belt{ .Start = PointOnArc(u, v, startRad), .End = PointOnArc(u, v, endRad), .Key = 0.0 };
    }

    // The sources of the first wave are on from the start
    SourceWindow DrawWindow(uint64_t& state,
                            double wave_start,
                            double wave_my,
                            double switch_jitter_my) noexcept
    {
        SourceWindow window{ .OnMy = 0.0, .OffMy = 0.0 };

        if (wave_start > 0.0)
        {
            window.OnMy = std::max(0.0, wave_start + (((2.0 * SeedUniform(state)) - 1.0) * switch_jitter_my));
        }

        const double waveEnd = wave_start + wave_my;
        window.OffMy = waveEnd + (((2.0 * SeedUniform(state)) - 1.0) * switch_jitter_my);
        return window;
    }

    MantleSourceSpec MakeHotspot(uint64_t& state,
                                 double after_end,
                                 double planet_radius_km,
                                 double frequency) noexcept
    {
        MantleSourceSpec hotspot{};
        hotspot.Start = SeedDirection(state);
        hotspot.End = hotspot.Start;
        hotspot.RadiusKm = k_HotspotRadiusKm;
        hotspot.SwellKm = 0.95;
        hotspot.DriftAxis = NormalizedOrPole(hotspot.Start.Cross(SeedDirection(state)));
        const double driftKmPerMy = 5.0 + (5.0 * SeedUniform(state));
        hotspot.DriftRadPerMy = driftKmPerMy / planet_radius_km;
        hotspot.PulsePeriodMy = (k_HotspotPulseMinMy + (k_HotspotPulseSpreadMy * SeedUniform(state))) / frequency;
        hotspot.PulsePhaseMy = hotspot.PulsePeriodMy * SeedUniform(state);
        // A pulse keeps its lava: a shorter pulse erupts faster.
        hotspot.DepositKm3PerYr = k_HotspotKm3PerYr * (0.75 + (0.50 * SeedUniform(state))) * frequency;
        hotspot.StartMy = -k_SourceSwitchRampMy;
        hotspot.RampInMy = k_SourceSwitchRampMy;
        hotspot.EndMy = after_end;
        hotspot.RampOutMy = k_SourceSwitchRampMy;
        return hotspot;
    }

    MantleSourceSpec MakeLipTrap(const Double3& center, double start_my) noexcept
    {
        const double areaKm2 =
            std::numbers::pi * std::sqrt(std::numbers::pi) * k_LipTrapRadiusKm * k_LipTrapRadiusKm;
        MantleSourceSpec trap{};
        trap.Start = center;
        trap.End = center;
        trap.RadiusKm = k_LipTrapRadiusKm;
        trap.DepositKm3PerYr = (k_LipTrapThickKm / k_LipTrapDurationMy) * areaKm2 / k_YearsPerMy;
        trap.DepositTrait = k_LipTrapTrait;
        trap.LipFactor = 1.0;
        trap.SwellKm = 1.30;
        trap.StartMy = start_my;
        trap.RampInMy = k_LipTrapRampMy;
        trap.EndMy = start_my + k_LipTrapDurationMy + k_LipTrapRampMy;
        trap.RampOutMy = k_LipTrapRampMy;
        return trap;
    }

    double PolarWeight(double abs_z) noexcept
    {
        const double t = std::clamp((abs_z - k_PolarSoftStartZ) / (1.0 - k_PolarSoftStartZ), 0.0, 1.0);
        return t * t * (3.0 - (2.0 * t));
    }

    // The fades are centred on the switch times. A source that is on from the start has its ramp before the run.
    // A fade can pass the end of the run: a source that stayed on instead would add to the wave that replaces it.
    void SetWindow(MantleSourceSpec& source, const SourceWindow& window, double fade_my) noexcept
    {
        const bool fromStart = window.OnMy <= 0.0;
        source.StartMy = fromStart ? -k_SourceSwitchRampMy : window.OnMy - (0.5 * fade_my);
        source.RampInMy = fromStart ? k_SourceSwitchRampMy : fade_my;
        source.EndMy = window.OffMy + (0.5 * fade_my);
        source.RampOutMy = fade_my;
    }
}

}
