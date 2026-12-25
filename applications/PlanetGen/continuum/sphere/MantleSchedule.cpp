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

namespace continuum::sphere
{

using math::Double3;

namespace
{
    constexpr size_t k_CellCount = 6u;
    constexpr size_t k_BisectorSamples = 128u;
    constexpr size_t k_MaxBeltsPerWave = 7u;
    constexpr double k_WaveMy = 210.0;
    constexpr double k_FadeMy = 45.0;
    constexpr double k_SwitchJitterMy = 35.0;
    constexpr double k_CenterJitterRad = 15.0 * std::numbers::pi / 180.0;
    constexpr double k_MinBeltRad = 26.0 * std::numbers::pi / 180.0;
    constexpr double k_MaxPolarZ = 0.82; // ~55 deg latitude cap to avoid polar continent crowding
    constexpr double k_GoldenAngle = 2.39996322972865332;
    constexpr double k_BisectorStepRad = 2.0 * std::numbers::pi / static_cast<double>(k_BisectorSamples);

    using CellCenters = std::array<Double3, k_CellCount>;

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
    CellCenters PlaceCellCenters(uint64_t& state) noexcept;
    std::optional<Belt> FindBelt(const CellCenters& centers,
                                 const BisectorAngles& angles,
                                 size_t first,
                                 size_t second) noexcept;
    SourceWindow DrawWindow(uint64_t& state, double wave_start) noexcept;
    MantleSourceSpec MakeHotspot(uint64_t& state, double after_end, double planet_radius_km) noexcept;
    MantleSourceSpec MakeLipTrap(const Double3& center, double start_my) noexcept;
    void SetWindow(MantleSourceSpec& source, const SourceWindow& window, double after_end) noexcept;
}

std::vector<MantleSourceSpec> BuildConvectionCells(uint32_t seed, double span_my, double planet_radius_km)
{
    uint64_t state = MixSeed64(static_cast<uint64_t>(seed) ^ 0x63656c6c7331ull);
    const double afterEnd = span_my + k_SourceSwitchRampMy;
    const BisectorAngles angles = MakeBisectorAngles();
    std::vector<MantleSourceSpec> sources;

    for (int32_t wave = 0; static_cast<double>(wave) * k_WaveMy < span_my; ++wave)
    {
        const double waveStart = static_cast<double>(wave) * k_WaveMy;
        const CellCenters centers = PlaceCellCenters(state);

        // Spreading ridges across the cell interiors, with about the speed of the downwelling belts
        for (const Double3& center : centers)
        {
            const Double3 along = NormalizedOrPole(center.Cross(SeedDirection(state)));
            const double halfArc = (22.0 + (8.0 * SeedUniform(state))) * std::numbers::pi / 180.0;
            MantleSourceSpec ridge{};
            ridge.Start = PointOnArc(center, along, -halfArc);
            ridge.End = PointOnArc(center, along, halfArc);
            ridge.RadiusKm = 550.0;
            ridge.UpwellingKmPerMy = 22.0 + (6.0 * SeedUniform(state));
            ridge.SwellKm = 0.75;
            SetWindow(ridge, DrawWindow(state, waveStart), afterEnd);
            sources.push_back(ridge);
        }

        std::vector<Belt> belts;

        for (size_t i = 0; i < k_CellCount; ++i)
        {
            for (size_t j = i + 1u; j < k_CellCount; ++j)
            {
                std::optional<Belt> belt = FindBelt(centers, angles, i, j);

                if (belt.has_value())
                {
                    belt->Key = SeedUniform(state);
                    belts.push_back(*belt);
                }
            }
        }

        std::ranges::sort(belts, {}, &Belt::Key);
        belts.resize(std::min(belts.size(), k_MaxBeltsPerWave));

        for (const Belt& belt : belts)
        {
            MantleSourceSpec source{};
            source.Start = belt.Start;
            source.End = belt.End;
            source.RadiusKm = 420.0;
            source.UpwellingKmPerMy = -(22.0 + (6.0 * SeedUniform(state)));
            const double swirlSign = (SeedUniform(state) < 0.5) ? -1.0 : 1.0;
            source.SwirlKmPerMy = swirlSign * (5.0 + (5.0 * SeedUniform(state)));
            source.SwellKm = -0.85;
            SetWindow(source, DrawWindow(state, waveStart), afterEnd);
            sources.push_back(source);
        }

        // Two staggered flood basalt traps per wave
        for (int32_t trap = 0; trap < 2; ++trap)
        {
            const size_t cell =
                static_cast<size_t>(SeedUniform(state) * static_cast<double>(k_CellCount)) % k_CellCount;
            const double trapMy = waveStart + ((0.25 + (0.55 * static_cast<double>(trap))) * k_WaveMy);

            if (trapMy < span_my)
            {
                sources.push_back(MakeLipTrap(centers[cell], trapMy));
            }
        }
    }

    for (int32_t h = 0; h < k_HotspotCount; ++h)
    {
        sources.push_back(MakeHotspot(state, afterEnd, planet_radius_km));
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
    CellCenters PlaceCellCenters(uint64_t& state) noexcept
    {
        const Double3 rotZ = SeedDirection(state);
        const Double3 rotX = NormalizedOrPole(rotZ.Cross(SeedDirection(state)));
        const Double3 rotY = rotZ.Cross(rotX);
        CellCenters centers{};

        for (size_t i = 0; i < k_CellCount; ++i)
        {
            const double z = 1.0 - (2.0 * (static_cast<double>(i) + 0.5) / static_cast<double>(k_CellCount));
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
    std::optional<Belt> FindBelt(const CellCenters& centers,
                                 const BisectorAngles& angles,
                                 size_t first,
                                 size_t second) noexcept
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

        for (size_t s = 0; s < k_BisectorSamples; ++s)
        {
            const Double3 point = u * angles[s].Cos + v * angles[s].Sin;
            const double pairDot = point.Dot(centers[first]);
            onEdge[s] = true;

            for (size_t k = 0; k < k_CellCount; ++k)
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
        if (start == k_BisectorSamples || edgeRad < k_MinBeltRad)
        {
            return std::nullopt;
        }

        const double trim = 0.10 * edgeSamples;
        const double startRad = k_BisectorStepRad * (static_cast<double>(start) + trim);
        const double endRad = k_BisectorStepRad * (static_cast<double>(start) + edgeSamples - trim);

        if (std::abs(PointOnArc(u, v, 0.5 * (startRad + endRad)).z) > k_MaxPolarZ)
        {
            return std::nullopt;
        }

        return Belt{ .Start = PointOnArc(u, v, startRad), .End = PointOnArc(u, v, endRad), .Key = 0.0 };
    }

    // The sources of the first wave are on from the start
    SourceWindow DrawWindow(uint64_t& state, double wave_start) noexcept
    {
        SourceWindow window{ .OnMy = 0.0, .OffMy = 0.0 };

        if (wave_start > 0.0)
        {
            window.OnMy = std::max(0.0, wave_start + (((2.0 * SeedUniform(state)) - 1.0) * k_SwitchJitterMy));
        }

        const double waveEnd = wave_start + k_WaveMy;
        window.OffMy = waveEnd + (((2.0 * SeedUniform(state)) - 1.0) * k_SwitchJitterMy);
        return window;
    }

    MantleSourceSpec MakeHotspot(uint64_t& state, double after_end, double planet_radius_km) noexcept
    {
        MantleSourceSpec hotspot{};
        hotspot.Start = SeedDirection(state);
        hotspot.End = hotspot.Start;
        hotspot.RadiusKm = k_HotspotRadiusKm;
        hotspot.SwellKm = 0.95;
        hotspot.DriftAxis = NormalizedOrPole(hotspot.Start.Cross(SeedDirection(state)));
        const double driftKmPerMy = 5.0 + (5.0 * SeedUniform(state));
        hotspot.DriftRadPerMy = driftKmPerMy / planet_radius_km;
        hotspot.PulsePeriodMy = 22.0 + (10.0 * SeedUniform(state));
        hotspot.PulsePhaseMy = hotspot.PulsePeriodMy * SeedUniform(state);
        hotspot.DepositKm3PerYr = k_HotspotKm3PerYr * (0.75 + (0.50 * SeedUniform(state)));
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

    // The fades are centred on the switch times. A source that is on from the start, or on at the end of the
    // run, has its ramp outside the run.
    void SetWindow(MantleSourceSpec& source, const SourceWindow& window, double after_end) noexcept
    {
        const double fadeEnd = window.OffMy + (0.5 * k_FadeMy);
        const bool fromStart = window.OnMy <= 0.0;
        source.StartMy = fromStart ? -k_SourceSwitchRampMy : window.OnMy - (0.5 * k_FadeMy);
        source.RampInMy = fromStart ? k_SourceSwitchRampMy : k_FadeMy;
        source.EndMy = std::min(fadeEnd, after_end);
        source.RampOutMy = (fadeEnd < after_end) ? k_FadeMy : k_SourceSwitchRampMy;
    }
}

}
