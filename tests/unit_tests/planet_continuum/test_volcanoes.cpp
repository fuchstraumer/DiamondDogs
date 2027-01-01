#include "SphereConstants.hpp"
#include "SphereMesh.hpp"
#include "SphereOptions.hpp"
#include "SphereTypes.hpp"
#include "SphereVolcanoes.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <numbers>
#include <span>
#include <vector>

namespace
{
    using continuum::sphere::MantleSourceSpec;
    using continuum::sphere::SphereMeshData;
    using continuum::sphere::Volcano;
    using continuum::sphere::VolcanoFields;
    using continuum::sphere::VolcanoLava;
    using continuum::sphere::VolcanoLaw;
    using continuum::sphere::VolcanoState;

    constexpr double k_TestRadiusKm = 6371.0;
    constexpr double k_TestPeakKm = 150.0;
    constexpr double k_TestStepMy = 0.2;

    // Land south of the equator, 38 km thick, with a trench along the equator. The even band lies 150 km from the coast.
    struct Coast
    {
        SphereMeshData Mesh;
        std::vector<float> Thickness;
        std::vector<float> Arc;
        std::vector<float> Ocean;
        std::vector<float> Velocity;
    };

    // Whole crust turns about the pole at this speed at the equator.
    [[nodiscard]] Coast MakeCoast(uint32_t order, double east_km_per_my);
    [[nodiscard]] VolcanoFields FieldsOf(const Coast& coast);
    [[nodiscard]] VolcanoLaw MakeLaw(double arc_groups, double hotspot_groups);
    [[nodiscard]] double EvenArcKmPerMy(const Coast& coast, const VolcanoLaw& law);
    [[nodiscard]] double ArcSum(const VolcanoLava& lava);
    [[nodiscard]] MantleSourceSpec MakePlume();
}

TEST(Volcanoes, ArcsKeepTheLavaOfTheEvenBand)
{
    const Coast coast = MakeCoast(7u, 0.0);
    const VolcanoLaw law = MakeLaw(1.0, 0.0);
    VolcanoState state{ .Volcanoes = {}, .LastMy = -1.0 };
    VolcanoLava lava{};
    UpdateVolcanoes(coast.Mesh, {}, law, FieldsOf(coast), 10.0, state, lava);
    const double even = EvenArcKmPerMy(coast, law);
    ASSERT_GT(even, 1.0);
    EXPECT_NEAR(ArcSum(lava) / even, 1.0, 1.0e-4);
    EXPECT_NEAR(lava.ArcKmPerMy / even, 1.0, 1.0e-5);
}

TEST(Volcanoes, ArcVolcanoesStandApartLikeRealOnes)
{
    const Coast coast = MakeCoast(8u, 0.0);
    VolcanoState state{ .Volcanoes = {}, .LastMy = -1.0 };
    VolcanoLava lava{};
    UpdateVolcanoes(coast.Mesh, {}, MakeLaw(1.0, 0.0), FieldsOf(coast), 10.0, state, lava);
    ASSERT_GT(state.Volcanoes.size(), 200u);
    double nearestSum = 0.0;

    for (const Volcano& volcano : state.Volcanoes)
    {
        double nearestKm = 1.0e9;

        for (const Volcano& other : state.Volcanoes)
        {
            const math::Double3 apart = volcano.Direction - other.Direction;
            const double distKm = k_TestRadiusKm * std::sqrt(apart.LengthSquared());
            nearestKm = (distKm > 0.0) ? std::min(nearestKm, distKm) : nearestKm;
        }

        // a volcano stands up to 0.4 cells from the middle of its cell
        EXPECT_GT(nearestKm, continuum::sphere::k_ArcVolcanoApartKm - (0.4 * coast.Mesh.DxKm));
        nearestSum += nearestKm;
    }

    EXPECT_LT(nearestSum / static_cast<double>(state.Volcanoes.size()), 70.0);
    const double perVolcanoKm = 2.0 * std::numbers::pi * k_TestRadiusKm / static_cast<double>(state.Volcanoes.size());
    // groups in the Aleutians and north-east Japan: 45 to 67 km
    EXPECT_GT(perVolcanoKm, 42.0);
    EXPECT_LT(perVolcanoKm, 70.0);
}

TEST(Volcanoes, ArcIsSharpInFrontAndLongBehind)
{
    const Coast coast = MakeCoast(8u, 0.0);
    VolcanoState state{ .Volcanoes = {}, .LastMy = -1.0 };
    VolcanoLava lava{};
    UpdateVolcanoes(coast.Mesh, {}, MakeLaw(1.0, 0.0), FieldsOf(coast), 10.0, state, lava);
    double ahead = 0.0;
    double behind = 0.0;

    for (size_t cell = 0u; cell < coast.Thickness.size(); ++cell)
    {
        const double fromPeakKm = static_cast<double>(coast.Arc[(cell * 4u) + 1u]) - k_TestPeakKm;
        const double growth = static_cast<double>(lava.PerCell[cell * 4u]);
        ahead += (fromPeakKm < -40.0) ? growth : 0.0;
        behind += (fromPeakKm > 40.0) ? growth : 0.0;
    }

    // the even band has the same on both sides
    EXPECT_GT(behind, 3.0 * ahead);
}

TEST(Volcanoes, RideWithTheCrust)
{
    constexpr double k_EastKmPerMy = 50.0;
    const Coast coast = MakeCoast(7u, k_EastKmPerMy);
    const math::Double3 start{ 1.0, 0.0, 0.0 };
    VolcanoState state
    {
        .Volcanoes = { Volcano{ .Direction = start, .BornMy = 0.0, .LifeMy = 100.0, .Size = 1.0, .Hotspot = continuum::sphere::k_ArcVolcano, .Shape = 0u } },
        .LastMy = 0.0,
    };
    VolcanoLava lava{};

    for (int32_t step = 1; step <= 50; ++step)
    {
        UpdateVolcanoes(coast.Mesh, {}, MakeLaw(1.0, 0.0), FieldsOf(coast), k_TestStepMy * step, state, lava);
    }

    const math::Double3 end = state.Volcanoes.front().Direction;
    const double movedKm = k_TestRadiusKm * std::atan2(end.y, end.x);
    EXPECT_NEAR(movedKm / (k_EastKmPerMy * 10.0), 1.0, 0.01);
}

TEST(Volcanoes, HotspotMakesARowWithTheLavaOfItsPulses)
{
    constexpr double k_EastKmPerMy = 40.0;
    constexpr double k_SpanMy = 300.0;
    const Coast coast = MakeCoast(6u, k_EastKmPerMy);
    const std::vector<MantleSourceSpec> plumes{ MakePlume() };
    const VolcanoLaw law = MakeLaw(0.0, 1.0);
    VolcanoState state{ .Volcanoes = {}, .LastMy = -1.0 };
    VolcanoLava lava{};
    double sumKm3 = 0.0;
    std::vector<double> bornMy;

    for (double now = 0.0; now < k_SpanMy; now += k_TestStepMy)
    {
        UpdateVolcanoes(coast.Mesh, plumes, law, FieldsOf(coast), now, state, lava);
        double laidKm = 0.0;

        for (size_t cell = 0u; cell < coast.Thickness.size(); ++cell)
        {
            laidKm += static_cast<double>(lava.PerCell[(cell * 4u) + 1u]);
        }

        sumKm3 += laidKm * coast.Mesh.CellAreaKm2 * k_TestStepMy;

        if (!state.Volcanoes.empty() && (bornMy.empty() || state.Volcanoes.back().BornMy > bornMy.back()))
        {
            bornMy.push_back(state.Volcanoes.back().BornMy);
        }
    }

    // The plume stands on crust thicker than 34 km, where 30 % of the pulses are large.
    const double pulsesKm3PerMy = plumes[0].DepositKm3PerYr * 1.0e6 * continuum::sphere::k_HotspotPulseMean * (1.0 + (0.3 * 2.75));
    EXPECT_NEAR(sumKm3 / (pulsesKm3PerMy * k_SpanMy), 1.0, 0.01);
    // the plume stands still at 37 degrees south, where the crust goes 0.8 times as fast as at the equator
    const double apartKm = 0.8 * k_EastKmPerMy * k_SpanMy / static_cast<double>(bornMy.size());
    EXPECT_NEAR(apartKm / continuum::sphere::k_HotspotApartKm, 1.0, 0.12);
}

TEST(Volcanoes, SameInputGivesTheSameVolcanoes)
{
    const Coast coast = MakeCoast(6u, 30.0);
    const std::vector<MantleSourceSpec> plumes{ MakePlume() };
    std::vector<std::vector<float>> results;

    for (int32_t run = 0; run < 2; ++run)
    {
        VolcanoState state{ .Volcanoes = {}, .LastMy = -1.0 };
        VolcanoLava lava{};

        for (int32_t step = 0; step < 40; ++step)
        {
            UpdateVolcanoes(coast.Mesh, plumes, MakeLaw(1.0, 1.0), FieldsOf(coast), k_TestStepMy * step, state, lava);
        }

        results.push_back(lava.PerCell);
    }

    EXPECT_EQ(results[0], results[1]);
}

namespace
{
    Coast MakeCoast(uint32_t order, double east_km_per_my)
    {
        Coast coast{ .Mesh = continuum::sphere::BuildSphereMesh(order, k_TestRadiusKm), .Thickness = {}, .Arc = {}, .Ocean = {}, .Velocity = {} };

        for (const math::Double3& dir : coast.Mesh.CellDirs)
        {
            const double inlandKm = -k_TestRadiusKm * std::asin(dir.z);
            const bool isLand = inlandKm > 0.0;
            const bool hasArc = isLand && inlandKm < 600.0;
            coast.Thickness.push_back(isLand ? 38.0f : 0.0f);
            coast.Arc.insert(coast.Arc.end(), { hasArc ? 0.8f : 0.0f, hasArc ? static_cast<float>(inlandKm) : 1.0e9f, hasArc ? static_cast<float>(k_TestPeakKm) : 0.0f, 0.0f });
            coast.Ocean.insert(coast.Ocean.end(), { 0.0f, (isLand && inlandKm < 60.0) ? -1.0f : 0.0f });
            coast.Velocity.insert(coast.Velocity.end(), { static_cast<float>(-east_km_per_my * dir.y), static_cast<float>(east_km_per_my * dir.x), 0.0f, 0.0f });
        }

        return coast;
    }

    VolcanoFields FieldsOf(const Coast& coast)
    {
        return VolcanoFields{ .ThicknessKm = coast.Thickness, .ArcState = coast.Arc, .OceanState = coast.Ocean, .VelKmPerMy = coast.Velocity };
    }

    VolcanoLaw MakeLaw(double arc_groups, double hotspot_groups)
    {
        continuum::sphere::RunOptions options = continuum::sphere::DefaultRunOptions();
        options.ArcGroups = arc_groups;
        options.HotspotGroups = hotspot_groups;
        return MakeVolcanoLaw(options);
    }

    double EvenArcKmPerMy(const Coast& coast, const VolcanoLaw& law)
    {
        double sum = 0.0;

        for (size_t cell = 0u; cell < coast.Thickness.size(); ++cell)
        {
            const double delta = (static_cast<double>(coast.Arc[(cell * 4u) + 1u]) - k_TestPeakKm) / law.ArcBandWidthKm;
            const bool erupts = coast.Arc[cell * 4u] > 0.0f && coast.Ocean[(cell * 2u) + 1u] >= 0.0f;
            const double taper = std::min((78.0 - static_cast<double>(coast.Thickness[cell])) / 42.0, 1.0);
            sum += erupts ? std::min(law.ArcDepositRate * 0.5 * static_cast<double>(coast.Arc[cell * 4u]) * std::exp(-0.5 * delta * delta) * taper, 0.35) : 0.0;
        }

        return sum;
    }

    double ArcSum(const VolcanoLava& lava)
    {
        double sum = 0.0;

        for (size_t i = 0u; i < lava.PerCell.size(); i += 4u)
        {
            sum += static_cast<double>(lava.PerCell[i]);
        }

        return sum;
    }

    MantleSourceSpec MakePlume()
    {
        MantleSourceSpec plume{};
        plume.Start = math::Double3{ 0.8, 0.0, -0.6 };
        plume.End = plume.Start;
        plume.RadiusKm = continuum::sphere::k_HotspotRadiusKm;
        plume.DriftAxis = math::Double3{ 0.0, 1.0, 0.0 };
        plume.DepositKm3PerYr = continuum::sphere::k_HotspotKm3PerYr;
        plume.PulsePeriodMy = 25.0;
        return plume;
    }
}
