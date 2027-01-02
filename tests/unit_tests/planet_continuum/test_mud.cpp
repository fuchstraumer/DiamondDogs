#include "SphereConstants.hpp"
#include "SphereMesh.hpp"
#include "SphereMud.hpp"
#include "SphereTypes.hpp"
#include <cmath>
#include <cstddef>
#include <gtest/gtest.h>
#include <numbers>
#include <vector>

namespace
{
    using continuum::sphere::MudLaw;
    using continuum::sphere::MudMap;
    using continuum::sphere::MudSurface;
    using continuum::sphere::SphereMeshData;

    constexpr double k_TestRadiusKm = 6371.0;
    constexpr MudLaw k_Law{ .StepMy = 0.2, .SlopeWearPerMy = 0.0, .CrustBuoyancy = 0.15 };
    constexpr float k_RiverKmPerMy = 0.02f;

    // A continent at the north pole with a drowned edge, and a drowned plateau at the south pole
    struct TwoPieces
    {
        SphereMeshData Mesh;
        std::vector<float> ThicknessKm;
        std::vector<float> AboveSeaKm;
        std::vector<float> OceanState;
        std::vector<float> BasinTargetKm;
        std::vector<float> RiverWearKmPerMy;
        std::vector<double> FromPoleKm;
    };

    [[nodiscard]] TwoPieces MakeTwoPieces();
    [[nodiscard]] MudMap Solve(const TwoPieces& planet);
}

TEST(Mud, StaysOnThePieceThatShedsIt)
{
    const TwoPieces planet = MakeTwoPieces();
    const MudMap mud = Solve(planet);

    for (size_t cell = 0u; cell < planet.FromPoleKm.size(); ++cell)
    {
        // the sea floor beside the coast belongs to it too
        const double pastCoastKm = planet.FromPoleKm[cell] - 2500.0;

        if (pastCoastKm < 0.0 || pastCoastKm > 2.0 * planet.Mesh.DxKm)
        {
            EXPECT_EQ(mud.RoomShare[cell] > 0.0f, pastCoastKm < 0.0) << planet.FromPoleKm[cell] << " km from the pole";
        }

        EXPECT_LE(mud.RoomShare[cell], continuum::sphere::k_MostMudShare);
    }

    ASSERT_EQ(mud.RoomKm.size(), 2u);
    const double placedKm = static_cast<double>(mud.ShareOf[0]) * mud.RoomKm[0];
    EXPECT_GT(mud.RoomKm[1], 0.0);
    EXPECT_NEAR(placedKm / (continuum::sphere::k_DenudeMarginShare * mud.ShedKm[0]), 1.0, 1.0e-5);
    EXPECT_EQ(mud.LargestShare, mud.ShareOf[0]);
}

TEST(Mud, AFullCoastGivesToOtherLand)
{
    TwoPieces planet = MakeTwoPieces();

    for (size_t cell = 0u; cell < planet.FromPoleKm.size(); ++cell)
    {
        const double fromSouthKm = (k_TestRadiusKm * std::numbers::pi) - planet.FromPoleKm[cell];
        const bool isIsland = fromSouthKm < 500.0;
        planet.AboveSeaKm[cell] = (planet.FromPoleKm[cell] < 2500.0 || isIsland) ? 0.5f : planet.AboveSeaKm[cell];
        planet.RiverWearKmPerMy[cell] = isIsland ? k_RiverKmPerMy : planet.RiverWearKmPerMy[cell];
    }

    const MudMap mud = Solve(planet);
    // the continent has no edge under the sea
    ASSERT_EQ(mud.RoomKm.size(), 2u);
    EXPECT_EQ(mud.RoomKm[0], 0.0);
    EXPECT_GT(static_cast<double>(mud.ShareOf[1]) * mud.RoomKm[1], 10.0 * continuum::sphere::k_DenudeMarginShare * mud.ShedKm[1]);
}

TEST(Mud, NoLandNoMud)
{
    TwoPieces planet = MakeTwoPieces();
    planet.RiverWearKmPerMy.assign(planet.FromPoleKm.size(), 0.0f);
    const MudMap mud = Solve(planet);

    for (const float share : mud.RoomShare)
    {
        EXPECT_EQ(share, 0.0f);
    }
}

namespace
{
    TwoPieces MakeTwoPieces()
    {
        TwoPieces planet{ .Mesh = continuum::sphere::BuildSphereMesh(5u, k_TestRadiusKm) };

        for (const math::Double3& dir : planet.Mesh.CellDirs)
        {
            const double fromPoleKm = k_TestRadiusKm * std::acos(dir.z);
            const double fromSouthKm = (k_TestRadiusKm * std::numbers::pi) - fromPoleKm;
            const bool isLand = fromPoleKm < 2000.0;
            const bool isDrowned = (fromPoleKm >= 2000.0 && fromPoleKm < 2500.0) || fromSouthKm < 1000.0;
            planet.FromPoleKm.push_back(fromPoleKm);
            planet.ThicknessKm.push_back(isLand ? 36.0f : (isDrowned ? 25.0f : 0.0f));
            planet.AboveSeaKm.push_back(isLand ? 0.8f : (isDrowned ? -1.0f : -4.0f));
            planet.OceanState.insert(planet.OceanState.end(), { 0.0f, 0.0f });
            planet.BasinTargetKm.push_back(continuum::sphere::k_NoBasinTargetKm);
            planet.RiverWearKmPerMy.push_back(isLand ? k_RiverKmPerMy : 0.0f);
        }

        return planet;
    }

    MudMap Solve(const TwoPieces& planet)
    {
        const MudSurface surface
        {
            .ThicknessKm = planet.ThicknessKm,
            .AboveSeaKm = planet.AboveSeaKm,
            .OceanState = planet.OceanState,
            .BasinTargetKm = planet.BasinTargetKm,
            .RiverWearKmPerMy = planet.RiverWearKmPerMy,
            .WaveWearKmPerMy = {},
        };
        MudMap mud{};
        SolveMud(planet.Mesh, surface, k_Law, mud);
        return mud;
    }
}
