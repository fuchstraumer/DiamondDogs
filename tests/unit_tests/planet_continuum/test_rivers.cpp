#include "SphereConstants.hpp"
#include "SphereFlood.hpp"
#include "SphereMesh.hpp"
#include "SphereOptions.hpp"
#include "SphereRain.hpp"
#include "SphereRivers.hpp"
#include "SphereSurface.hpp"
#include "SphereTypes.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <numeric>
#include <random>
#include <vector>

namespace
{
    using continuum::sphere::BasinMap;
    using continuum::sphere::LandFlood;
    using continuum::sphere::MakeRiverLaw;
    using continuum::sphere::RainField;
    using continuum::sphere::RiverLaw;
    using continuum::sphere::RiverMap;
    using continuum::sphere::SphereMeshData;

    constexpr double k_PlateauKm = 3.0;
    constexpr double k_SeaLevelKm = -0.7;
    constexpr double k_AllBasinsClosed = 0.02;
    constexpr double k_NoBasinClosed = 0.0;
    constexpr double k_NoValleys = 0.0;
    constexpr double k_TestStepMy = 0.2;
    constexpr double k_TestBuoyancy = 0.15;
    constexpr double k_RimKm = 5.0;
    constexpr double k_BasinFloorKm = 4.2;
    constexpr double k_FloorEdge = 0.95;
    constexpr double k_RimCrest = 0.90;
    constexpr double k_Shore = 0.80;

    // A round plateau with a flat top and a pit in its middle, in one ocean
    struct Plateau
    {
        SphereMeshData Mesh;
        std::vector<float> Thickness;
        std::vector<float> Elevation;
        size_t LandCells;
    };

    struct Drainage
    {
        LandFlood Flood;
        BasinMap Basins;
        RiverMap Rivers;
    };

    // Ground between a cap of high floor and the sea: a ring of mountains, whole or with a gap to the sea
    struct RingWear
    {
        double FloorKmPerMy;
        double InnerSlopeKmPerMy;
        double OuterSlopeKmPerMy;
    };

    [[nodiscard]] RiverLaw MakeLaw(double river_wear, double least_closed_depth_km, double valleys);
    // Share of the river cells on a ramp worn for 20 My whose next three steps go the same way
    [[nodiscard]] double StraightShareOfValleys(double wander);
    // Four markers in each cell, each low or high by chance
    [[nodiscard]] std::vector<float> LowSharesOfMarkers(size_t cell_count);
    [[nodiscard]] Plateau MakePlateau();
    [[nodiscard]] Plateau MakeRing(bool has_gap);
    [[nodiscard]] Drainage Drain(const Plateau& plateau, const RiverLaw& law);
    [[nodiscard]] Drainage DrainWithRain(const Plateau& plateau, const RiverLaw& law, const RainField& rain);
    [[nodiscard]] RingWear WearOfRing(bool has_gap, double least_closed_depth_km);
}

TEST(SphereRiversTest, AllLandDrainsToTheSeaOrToABasin)
{
    const Plateau plateau = MakePlateau();
    const double landKm2 = static_cast<double>(plateau.LandCells) * plateau.Mesh.CellAreaKm2;

    for (const double leastClosedDepthKm : { k_AllBasinsClosed, k_NoBasinClosed })
    {
        const Drainage drainage = Drain(plateau, MakeLaw(1.0, leastClosedDepthKm, k_NoValleys));
        double seaKm2 = 0.0;
        double basinKm2 = 0.0;

        for (size_t cell = 0u; cell < plateau.Thickness.size(); ++cell)
        {
            const bool atSea = drainage.Flood.LevelKm[cell] == continuum::sphere::k_FloodAtSea;
            const bool inBasin = drainage.Basins.DepthKm[cell] > 0.0f;
            seaKm2 += atSea ? drainage.Rivers.AreaKm2[cell] : 0.0;
            basinKm2 += inBasin ? drainage.Rivers.AreaKm2[cell] : 0.0;
        }

        const bool isClosed = leastClosedDepthKm == k_AllBasinsClosed;
        EXPECT_GT(basinKm2, 0.0);
        EXPECT_NEAR((seaKm2 + (isClosed ? basinKm2 : 0.0)) / landKm2, 1.0, 1.0e-9);
    }
}

TEST(SphereRiversTest, ARiverCutsAsFastAsItsLandWears)
{
    const Plateau plateau = MakePlateau();
    const RiverLaw law = MakeLaw(1.0, k_NoBasinClosed, k_NoValleys);
    const Drainage drainage = Drain(plateau, law);
    const RiverMap& rivers = drainage.Rivers;
    size_t worn = 0u;

    for (const uint32_t cell : drainage.Flood.DownstreamFirst)
    {
        const uint32_t next = rivers.Receiver[cell];

        if (next == cell || rivers.WearKmPerMy[cell] <= 0.0f)
        {
            continue;
        }

        const uint32_t* sides = &plateau.Mesh.CellNbrs[size_t{ cell } * 4u];
        const bool isDiagonal = std::find(sides, sides + 4, next) == sides + 4;
        const double reachKm = (isDiagonal ? std::numbers::sqrt2 : 1.0) * plateau.Mesh.DxKm;
        const double slope = (rivers.RiverKm[cell] - rivers.RiverKm[next]) / reachKm;
        const double steepness = slope * std::sqrt(rivers.AreaKm2[cell]) / law.SteepnessKm;
        EXPECT_NEAR(steepness * steepness, static_cast<double>(rivers.WearKmPerMy[cell]), 1.0e-5);
        const double heightKm = static_cast<double>(plateau.Elevation[cell]) - k_SeaLevelKm;
        EXPECT_NEAR((heightKm - rivers.RiverKm[cell]) * law.WearPerReliefMy,
                    static_cast<double>(rivers.WearKmPerMy[cell]), 1.0e-5);
        ++worn;
    }

    EXPECT_EQ(worn, plateau.LandCells);
}

TEST(SphereRiversTest, OneRainAndTheSameRainEverywhereAgree)
{
    const Plateau plateau = MakePlateau();
    const RiverLaw law = MakeLaw(1.0, k_NoBasinClosed, 1.0);
    RainField one = continuum::sphere::MakeRainField(plateau.Mesh.Order, continuum::sphere::k_OneRain);
    RainField coarse = continuum::sphere::MakeRainField(plateau.Mesh.Order, static_cast<int32_t>(plateau.Mesh.Order) - 1);
    std::ranges::fill(one.Share, 0.25f);
    std::ranges::fill(coarse.Share, 0.25f);
    const std::vector<float> wearOfOne = DrainWithRain(plateau, law, one).Rivers.WearKmPerMy;
    EXPECT_EQ(wearOfOne, DrainWithRain(plateau, law, coarse).Rivers.WearKmPerMy);
    // a quarter of the rain wears less than half as much and more than nothing
    const std::vector<float> wet = Drain(plateau, law).Rivers.WearKmPerMy;
    const double dryTotal = std::accumulate(wearOfOne.begin(), wearOfOne.end(), 0.0);
    const double wetTotal = std::accumulate(wet.begin(), wet.end(), 0.0);
    EXPECT_LT(dryTotal, 0.5 * wetTotal);
    EXPECT_GT(dryTotal, 0.05 * wetTotal);
}

TEST(SphereRiversTest, LandWithoutRainKeepsItsHeight)
{
    // rain on a grid of one order less than the mesh, on one side of the plateau only
    const Plateau plateau = MakePlateau();
    RainField rain = continuum::sphere::MakeRainField(plateau.Mesh.Order, static_cast<int32_t>(plateau.Mesh.Order) - 1);

    for (uint32_t cell = 0u; cell < plateau.Mesh.CellDirs.size(); ++cell)
    {
        if (plateau.Mesh.CellDirs[cell].y < 0.0)
        {
            rain.Share[cell >> rain.Shift] = 0.0f;
        }
    }

    const RiverLaw law = MakeLaw(1.0, k_NoBasinClosed, 1.0);
    const RiverMap wet = Drain(plateau, law).Rivers;
    const RiverMap half = DrainWithRain(plateau, law, rain).Rivers;
    size_t dryCells = 0u;
    size_t rainyCells = 0u;

    for (uint32_t cell = 0u; cell < wet.WearKmPerMy.size(); ++cell)
    {
        ASSERT_TRUE(std::isfinite(half.WearKmPerMy[cell]));

        if (wet.WearKmPerMy[cell] <= 0.0f)
        {
            continue;
        }

        if (half.AreaKm2[cell] <= 0.0)
        {
            EXPECT_EQ(half.WearKmPerMy[cell], 0.0f);
            ++dryCells;
        }
        else if (rain.At(cell) > 0.0)
        {
            EXPECT_GT(half.WearKmPerMy[cell], 0.0f);
            ++rainyCells;
        }
    }

    EXPECT_GT(dryCells, plateau.LandCells / 4u);
    EXPECT_GT(rainyCells, plateau.LandCells / 4u);
}

TEST(SphereRiversTest, AFlatTopWearsFasterNearTheSea)
{
    const Plateau plateau = MakePlateau();
    const RiverMap rivers = Drain(plateau, MakeLaw(1.0, k_NoBasinClosed, k_NoValleys)).Rivers;
    float shore = 0.0f;
    float inland = 1.0e9f;

    for (const float wear : rivers.WearKmPerMy)
    {
        if (wear > 0.0f)
        {
            shore = std::max(shore, wear);
            inland = std::min(inland, wear);
        }
    }

    EXPECT_GT(shore, 1.05f * inland);
    EXPECT_GT(inland, 0.0f);
}

TEST(SphereRiversTest, ABasinBetweenRangesKeepsItsFloor)
{
    const RingWear closed = WearOfRing(false, k_AllBasinsClosed);
    const RingWear overflowing = WearOfRing(false, k_NoBasinClosed);
    const RingWear open = WearOfRing(true, k_AllBasinsClosed);
    EXPECT_EQ(closed.FloorKmPerMy, 0.0);
    EXPECT_GT(open.FloorKmPerMy, 0.1);
    EXPECT_GT(overflowing.FloorKmPerMy, 0.1);
    // the inner slope wears down to the floor of the basin only
    EXPECT_LT(closed.InnerSlopeKmPerMy, 0.5 * overflowing.InnerSlopeKmPerMy);
    EXPECT_GT(closed.InnerSlopeKmPerMy, 0.0);
    EXPECT_NEAR(closed.OuterSlopeKmPerMy, overflowing.OuterSlopeKmPerMy, 0.2 * overflowing.OuterSlopeKmPerMy);
}

TEST(SphereRiversTest, WaterFollowsTheSlopeAndNotTheGrid)
{
    const SphereMeshData mesh = continuum::sphere::BuildSphereMesh(6u, 6371.0);

    // an even slope round (1, 0, 0), turned in steps of 9 degrees
    for (int32_t turn = 0; turn < 10; ++turn)
    {
        const double angle = static_cast<double>(turn) * std::numbers::pi / 20.0;
        const math::Double3 downhill{ 0.0, std::cos(angle), std::sin(angle) };
        Plateau slope{ .Mesh = mesh, .Thickness = {}, .Elevation = {}, .LandCells = 0u };

        for (const math::Double3& dir : mesh.CellDirs)
        {
            const bool land = dir.x > 0.8;
            slope.Thickness.push_back(land ? 50.0f : 0.0f);
            slope.Elevation.push_back(land ? static_cast<float>(4.0 - (4.0 * dir.Dot(downhill))) : -4.0f);
        }

        const Drainage drainage = Drain(slope, MakeLaw(1.0, k_NoBasinClosed, k_NoValleys));
        double along = 0.0;
        double across = 0.0;

        for (size_t cell = 0u; cell < mesh.CellDirs.size(); ++cell)
        {
            if (mesh.CellDirs[cell].x < 0.96)
            {
                continue;
            }

            const math::Double3 step = mesh.CellDirs[drainage.Rivers.Receiver[cell]] - mesh.CellDirs[cell];
            along += (step.y * downhill.y) + (step.z * downhill.z);
            across += (step.z * downhill.y) - (step.y * downhill.z);
        }

        EXPECT_GT(along, 0.0);
        EXPECT_LT(std::abs(std::atan2(across, along)) * 180.0 / std::numbers::pi, 15.0) << "turn " << turn;
    }
}

TEST(SphereRiversTest, ValleysTurnOnAnEvenSlope)
{
    const double ruled = StraightShareOfValleys(0.0);
    const double wandering = StraightShareOfValleys(continuum::sphere::k_RiverWander);
    EXPECT_GT(ruled, 0.3);
    EXPECT_LT(wandering, 0.5 * ruled);
}

TEST(SphereRiversTest, OverflowingWaterCutsAWayOut)
{
    Plateau ring = MakeRing(false);
    const Drainage before = Drain(ring, MakeLaw(0.0, k_NoBasinClosed, 1.0));
    ASSERT_GT(*std::ranges::max_element(before.Basins.DepthKm), 0.5f);
    std::vector<uint32_t> cutCells;

    for (uint32_t cell = 0u; cell < ring.Elevation.size(); ++cell)
    {
        const double lowerKm = static_cast<double>(before.Rivers.WearKmPerMy[cell]) * k_TestStepMy * k_TestBuoyancy;
        const uint32_t next = before.Rivers.Receiver[cell];

        // no river cuts below the ground that it flows to
        if (lowerKm > 0.0)
        {
            EXPECT_GE(before.Rivers.GroundKm[cell], before.Rivers.GroundKm[next] - 1.0e-9);
        }
    }

    for (int32_t step = 0; step < 150; ++step)
    {
        const Drainage now = Drain(ring, MakeLaw(0.0, k_NoBasinClosed, 1.0));

        for (size_t cell = 0u; cell < ring.Elevation.size(); ++cell)
        {
            ring.Elevation[cell] -= static_cast<float>(static_cast<double>(now.Rivers.WearKmPerMy[cell]) * k_TestStepMy * k_TestBuoyancy);
        }
    }

    // the basin has lost its water, and the crest still stands beside the valley
    const Drainage after = Drain(ring, MakeLaw(0.0, k_NoBasinClosed, 1.0));
    float highest = -10.0f;

    for (size_t cell = 0u; cell < ring.Elevation.size(); ++cell)
    {
        highest = std::max(highest, ring.Elevation[cell]);
    }

    EXPECT_LT(*std::ranges::max_element(after.Basins.DepthKm), 0.2f);
    EXPECT_GT(static_cast<double>(highest) - k_SeaLevelKm, k_RimKm);
}

TEST(SphereRiversTest, ALargerRiverCutsAWiderValley)
{
    // one drop and one reach: ten times the land makes ten times the cut, in a valley sqrt(10) times as wide
    Plateau plateau = MakePlateau();
    const RiverLaw law = MakeLaw(0.0, k_NoBasinClosed, 1.0e-6);
    const Drainage drainage = Drain(plateau, law);
    size_t compared = 0u;

    for (size_t i = drainage.Flood.FirstLand; i < drainage.Flood.DownstreamFirst.size(); ++i)
    {
        const uint32_t cell = drainage.Flood.DownstreamFirst[i];
        const uint32_t next = drainage.Rivers.Receiver[cell];
        const double dropKm = static_cast<double>(plateau.Elevation[cell]) - k_SeaLevelKm;
        const uint32_t* sides = &plateau.Mesh.CellNbrs[size_t{ cell } * 4u];

        if (drainage.Flood.LevelKm[next] != continuum::sphere::k_FloodAtSea || std::find(sides, sides + 4, next) == sides + 4)
        {
            continue;
        }

        const double areaKm2 = drainage.Rivers.AreaKm2[cell];
        const double steepness = dropKm / plateau.Mesh.DxKm * std::sqrt(areaKm2) / law.SteepnessKm;
        const double widthKm = 1.0e-6 * continuum::sphere::k_ValleyWidthKm * std::sqrt(areaKm2 / continuum::sphere::k_ValleyAreaKm2);
        const double expected = steepness * steepness * widthKm / plateau.Mesh.DxKm;
        EXPECT_NEAR(static_cast<double>(drainage.Rivers.WearKmPerMy[cell]) / expected, 1.0, 0.01);
        ++compared;
    }

    EXPECT_GT(compared, 10u);
}

namespace
{
    RiverLaw MakeLaw(double river_wear, double least_closed_depth_km, double valleys)
    {
        continuum::sphere::RunOptions options = continuum::sphere::DefaultRunOptions();
        options.RiverWear = river_wear;
        options.RiverClosedDepthKm = least_closed_depth_km;
        options.RiverValleys = valleys;
        RiverLaw law = MakeRiverLaw(options, k_TestStepMy);
        law.KmLowerPerKmRock = k_TestBuoyancy;
        return law;
    }

    double StraightShareOfValleys(double wander)
    {
        Plateau ramp{ .Mesh = continuum::sphere::BuildSphereMesh(6u, 6371.0), .Thickness = {}, .Elevation = {}, .LandCells = 0u };

        for (const math::Double3& dir : ramp.Mesh.CellDirs)
        {
            const bool land = dir.x > 0.8;
            ramp.Thickness.push_back(land ? 50.0f : 0.0f);
            ramp.Elevation.push_back(land ? static_cast<float>(2.5 - (3.0 * dir.z)) : -4.0f);
        }

        RiverLaw law = MakeLaw(0.0, k_NoBasinClosed, 1.0);
        law.Wander = wander;
        Drainage drainage{};

        for (int32_t step = 0; step < 100; ++step)
        {
            drainage = Drain(ramp, law);

            for (size_t cell = 0u; cell < ramp.Elevation.size(); ++cell)
            {
                ramp.Elevation[cell] -= static_cast<float>(static_cast<double>(drainage.Rivers.WearKmPerMy[cell]) * k_TestStepMy * k_TestBuoyancy);
            }
        }

        const auto slotOf = [&](uint32_t cell)
        {
            const int32_t* ring = &ramp.Mesh.CellRing[size_t{ cell } * 8u];
            return std::find(ring, ring + 8, static_cast<int32_t>(drainage.Rivers.Receiver[cell])) - ring;
        };

        size_t rivers = 0u;
        size_t straight = 0u;

        for (size_t i = drainage.Flood.FirstLand; i < drainage.Flood.DownstreamFirst.size(); ++i)
        {
            const uint32_t cell = drainage.Flood.DownstreamFirst[i];

            if (ramp.Mesh.CellDirs[cell].x < 0.88 || drainage.Rivers.AreaKm2[cell] < 5.0 * ramp.Mesh.CellAreaKm2)
            {
                continue;
            }

            const uint32_t second = drainage.Rivers.Receiver[cell];
            const uint32_t third = drainage.Rivers.Receiver[second];
            const auto slot = slotOf(cell);
            ++rivers;
            straight += (slotOf(second) == slot && slotOf(third) == slot && slotOf(drainage.Rivers.Receiver[third]) == slot) ? 1u : 0u;
        }

        return static_cast<double>(straight) / static_cast<double>(rivers);
    }

    std::vector<float> LowSharesOfMarkers(size_t cell_count)
    {
        std::vector<float> shares(cell_count);
        std::mt19937 random(7u);

        for (float& share : shares)
        {
            share = 0.25f * static_cast<float>(std::popcount(random() & 15u));
        }

        return shares;
    }

    Plateau MakePlateau()
    {
        Plateau plateau{ .Mesh = continuum::sphere::BuildSphereMesh(4u, 6371.0), .Thickness = {}, .Elevation = {}, .LandCells = 0u };

        for (const math::Double3& dir : plateau.Mesh.CellDirs)
        {
            const bool land = dir.z > 0.8;
            const bool pit = dir.z > 0.995;
            plateau.Thickness.push_back(land ? 50.0f : 0.0f);
            plateau.Elevation.push_back(land ? static_cast<float>(k_SeaLevelKm + (pit ? 0.5 * k_PlateauKm : k_PlateauKm)) : -4.0f);
            plateau.LandCells += land ? 1u : 0u;
        }

        return plateau;
    }

    Drainage Drain(const Plateau& plateau, const RiverLaw& law)
    {
        return DrainWithRain(plateau, law, continuum::sphere::MakeRainField(plateau.Mesh.Order, continuum::sphere::k_OneRain));
    }

    Drainage DrainWithRain(const Plateau& plateau, const RiverLaw& law, const RainField& rain)
    {
        Drainage drainage{};
        FloodLand(plateau.Mesh, plateau.Thickness, plateau.Elevation, k_SeaLevelKm, continuum::sphere::FlowWays::SidesAndCorners, drainage.Flood);
        const continuum::sphere::DepressionStats stats = SolveDepressions(plateau.Mesh,
                                                                          plateau.Elevation,
                                                                          k_SeaLevelKm,
                                                                          continuum::sphere::k_DepressionMinDepthKm,
                                                                          0.5,
                                                                          drainage.Flood,
                                                                          drainage.Basins);
        EXPECT_GE(stats.Count, 0);
        SolveRivers(plateau.Mesh, plateau.Elevation, k_SeaLevelKm, drainage.Flood, drainage.Basins, LowSharesOfMarkers(plateau.Thickness.size()), rain, law, drainage.Rivers);
        return drainage;
    }

    Plateau MakeRing(bool has_gap)
    {
        Plateau ring{ .Mesh = continuum::sphere::BuildSphereMesh(5u, 6371.0), .Thickness = {}, .Elevation = {}, .LandCells = 0u };

        for (const math::Double3& dir : ring.Mesh.CellDirs)
        {
            const bool land = dir.z > k_Shore;
            const bool gap = has_gap && dir.x > 0.0 && std::abs(dir.y) < 0.1 && dir.z < k_FloorEdge;
            const double inward = std::clamp((dir.z - k_RimCrest) / (k_FloorEdge - k_RimCrest), 0.0, 1.0);
            const double outward = std::clamp((k_RimCrest - dir.z) / (k_RimCrest - k_Shore), 0.0, 1.0);
            // one side of the ring is higher, so its inner slope stands above the level at which the basin overflows
            const double rimKm = k_RimKm + (4.0 * std::max(-dir.x, 0.0));
            const double ringKm = rimKm + ((k_BasinFloorKm - rimKm) * inward) - ((rimKm - 0.5) * outward);
            const double heightKm = gap ? 0.2 : ringKm;
            ring.Thickness.push_back(land ? 60.0f : 0.0f);
            ring.Elevation.push_back(land ? static_cast<float>(k_SeaLevelKm + heightKm) : -4.0f);
            ring.LandCells += land ? 1u : 0u;
        }

        return ring;
    }

    RingWear WearOfRing(bool has_gap, double least_closed_depth_km)
    {
        const Plateau ring = MakeRing(has_gap);
        const Drainage drainage = Drain(ring, MakeLaw(1.0, least_closed_depth_km, k_NoValleys));
        RingWear wear{ .FloorKmPerMy = 0.0, .InnerSlopeKmPerMy = 0.0, .OuterSlopeKmPerMy = 0.0 };
        std::array<double, 3> cells{};

        for (size_t i = 0u; i < ring.Elevation.size(); ++i)
        {
            const math::Double3& dir = ring.Mesh.CellDirs[i];
            const double cellWear = static_cast<double>(drainage.Rivers.WearKmPerMy[i]);
            const bool farFromGap = dir.x < 0.0;

            if (dir.z > k_FloorEdge)
            {
                wear.FloorKmPerMy += cellWear;
                cells[0] += 1.0;
            }
            else if (farFromGap && dir.z > k_RimCrest && drainage.Basins.DepthKm[i] <= 0.0f)
            {
                wear.InnerSlopeKmPerMy += cellWear;
                cells[1] += 1.0;
            }
            else if (farFromGap && dir.z > k_Shore && dir.z < k_RimCrest)
            {
                wear.OuterSlopeKmPerMy += cellWear;
                cells[2] += 1.0;
            }
        }

        wear.FloorKmPerMy /= cells[0];
        wear.InnerSlopeKmPerMy /= std::max(cells[1], 1.0);
        wear.OuterSlopeKmPerMy /= cells[2];
        return wear;
    }
}
