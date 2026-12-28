#include "SphereConstants.hpp"
#include "SphereFlood.hpp"
#include "SphereMesh.hpp"
#include "SphereRivers.hpp"
#include "SphereSurface.hpp"
#include "SphereTypes.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace
{
    using continuum::sphere::BasinMap;
    using continuum::sphere::LandFlood;
    using continuum::sphere::MakeRiverLaw;
    using continuum::sphere::RiverLaw;
    using continuum::sphere::RiverMap;
    using continuum::sphere::SphereMeshData;

    constexpr double k_PlateauKm = 3.0;
    constexpr double k_SeaLevelKm = -0.7;
    constexpr double k_AllBasinsClosed = 0.0;
    constexpr double k_NoBasinClosed = 100.0;
    constexpr double k_RimKm = 5.0;
    constexpr double k_BasinFloorKm = 4.2;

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

    [[nodiscard]] Plateau MakePlateau();
    [[nodiscard]] Drainage Drain(const Plateau& plateau, const RiverLaw& law);
    [[nodiscard]] RingWear WearOfRing(bool has_gap, double least_closed_depth_km);
}

TEST(SphereRiversTest, AllLandDrainsToTheSeaOrToABasin)
{
    const Plateau plateau = MakePlateau();
    const double landKm2 = static_cast<double>(plateau.LandCells) * plateau.Mesh.CellAreaKm2;

    for (const double leastClosedDepthKm : { k_AllBasinsClosed, k_NoBasinClosed })
    {
        const Drainage drainage = Drain(plateau, MakeRiverLaw(1.0, leastClosedDepthKm, 1.0));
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
    const RiverLaw law = MakeRiverLaw(1.0, k_NoBasinClosed, 1.0);
    const Drainage drainage = Drain(plateau, law);
    const RiverMap& rivers = drainage.Rivers;
    size_t worn = 0u;

    for (const uint32_t cell : drainage.Flood.DownstreamFirst)
    {
        const uint32_t next = drainage.Flood.Receiver[cell];

        if (next == cell || rivers.WearKmPerMy[cell] <= 0.0f)
        {
            continue;
        }

        const double slope = (rivers.RiverKm[cell] - rivers.RiverKm[next]) / plateau.Mesh.DxKm;
        const double steepness = slope * std::sqrt(rivers.AreaKm2[cell]) / law.SteepnessKm;
        EXPECT_NEAR(steepness * steepness, static_cast<double>(rivers.WearKmPerMy[cell]), 1.0e-5);
        const double heightKm = static_cast<double>(plateau.Elevation[cell]) - k_SeaLevelKm;
        EXPECT_NEAR((heightKm - rivers.RiverKm[cell]) * law.WearPerReliefMy,
                    static_cast<double>(rivers.WearKmPerMy[cell]), 1.0e-5);
        ++worn;
    }

    EXPECT_EQ(worn, plateau.LandCells);
}

TEST(SphereRiversTest, AFlatTopWearsFasterNearTheSea)
{
    const Plateau plateau = MakePlateau();
    const RiverMap rivers = Drain(plateau, MakeRiverLaw(1.0, k_NoBasinClosed, 1.0)).Rivers;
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

namespace
{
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
        Drainage drainage{};
        FloodLand(plateau.Mesh, plateau.Thickness, plateau.Elevation, k_SeaLevelKm, drainage.Flood);
        const continuum::sphere::DepressionStats stats = SolveDepressions(plateau.Mesh,
                                                                          plateau.Elevation,
                                                                          k_SeaLevelKm,
                                                                          continuum::sphere::k_DepressionMinDepthKm,
                                                                          0.5,
                                                                          drainage.Flood,
                                                                          drainage.Basins);
        EXPECT_GE(stats.Count, 0);
        SolveRivers(plateau.Mesh, plateau.Elevation, k_SeaLevelKm, drainage.Flood, drainage.Basins, law, drainage.Rivers);
        return drainage;
    }

    RingWear WearOfRing(bool has_gap, double least_closed_depth_km)
    {
        constexpr double k_FloorEdge = 0.95;
        constexpr double k_RimCrest = 0.90;
        constexpr double k_Shore = 0.80;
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
        }

        const Drainage drainage = Drain(ring, MakeRiverLaw(1.0, least_closed_depth_km, 1.0));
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
