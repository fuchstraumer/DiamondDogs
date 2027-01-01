#include "SphereConstants.hpp"
#include "SphereFlood.hpp"
#include "SphereMesh.hpp"
#include "SphereSeaMud.hpp"
#include "SphereTypes.hpp"
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <numbers>
#include <numeric>
#include <vector>

namespace
{
    using continuum::sphere::LandFlood;
    using continuum::sphere::SeaMudMap;
    using continuum::sphere::SphereMeshData;

    constexpr double k_TestRadiusKm = 6371.0;
    constexpr double k_LandKm = 2500.0;
    constexpr double k_ShelfKm = 300.0;
    constexpr double k_NoShelfKm = 0.0;
    constexpr double k_LakeKm = 400.0;
    constexpr double k_NoLakeKm = 0.0;
    constexpr double k_TestStepMy = 0.2;
    constexpr float k_TestShedKm = 0.01f;

    // A round continent at the north pole with a drowned shelf round it, highest in its middle, so that all its rivers run straight to the coast
    struct Cone
    {
        SphereMeshData Mesh;
        std::vector<double> FromPoleKm;
        std::vector<float> ThicknessKm;
        LandFlood Flood;
    };

    // lake_km: radius of a closed sea in the middle of the land
    [[nodiscard]] Cone MakeCone(double shelf_km, double lake_km);
    // Only land on the meridian of x sheds mud, or all land.
    [[nodiscard]] std::vector<float> MakeShedding(const Cone& cone, double half_angle);
    [[nodiscard]] SeaMudMap Solve(const Cone& cone, const std::vector<float>& shed_km);
}

TEST(SeaMud, AllOfItReachesTheSea)
{
    const Cone cone = MakeCone(k_ShelfKm, k_NoLakeKm);
    const std::vector<float> shed = MakeShedding(cone, std::numbers::pi);
    const SeaMudMap mud = Solve(cone, shed);
    const double brought = std::accumulate(mud.SourceKmPerMy.begin(), mud.SourceKmPerMy.end(), 0.0) * k_TestStepMy;
    const double left = continuum::sphere::k_DenudeTrenchShare * std::accumulate(shed.begin(), shed.end(), 0.0);
    EXPECT_GT(left, 0.0);
    EXPECT_NEAR(brought / left, 1.0, 1.0e-4);

    for (size_t cell = 0u; cell < shed.size(); ++cell)
    {
        EXPECT_TRUE(mud.SourceKmPerMy[cell] == 0.0f || cone.FromPoleKm[cell] >= k_LandKm + k_ShelfKm);
    }
}

TEST(SeaMud, LiesOffTheMouthOfItsRiver)
{
    // paths over a shelf would widen the fan
    const Cone cone = MakeCone(k_NoShelfKm, k_NoLakeKm);
    const SeaMudMap mud = Solve(cone, MakeShedding(cone, 0.02));
    double sum = 0.0;
    double alongKm = 0.0;
    double squares = 0.0;

    for (size_t cell = 0u; cell < mud.SourceKmPerMy.size(); ++cell)
    {
        const math::Double3& dir = cone.Mesh.CellDirs[cell];
        const double weight = static_cast<double>(mud.SourceKmPerMy[cell]);
        const double coastKm = std::atan2(dir.y, dir.x) * k_TestRadiusKm * std::sin(k_LandKm / k_TestRadiusKm);
        sum += weight;
        alongKm += weight * coastKm;
        squares += weight * coastKm * coastKm;
    }

    ASSERT_GT(sum, 0.0);
    EXPECT_NEAR(alongKm / sum, 0.0, 0.3 * continuum::sphere::k_MudFanKm);
    EXPECT_NEAR(std::sqrt(squares / sum), continuum::sphere::k_MudFanKm, 0.25 * continuum::sphere::k_MudFanKm);
}

TEST(SeaMud, NoneRidesInAClosedSea)
{
    const Cone cone = MakeCone(k_NoShelfKm, k_LakeKm);
    const SeaMudMap mud = Solve(cone, MakeShedding(cone, std::numbers::pi));
    double inTheOcean = 0.0;

    for (size_t cell = 0u; cell < mud.SourceKmPerMy.size(); ++cell)
    {
        if (cone.FromPoleKm[cell] < k_LakeKm)
        {
            EXPECT_EQ(mud.SourceKmPerMy[cell], continuum::sphere::k_ClosedSea);
        }
        else
        {
            EXPECT_GE(mud.SourceKmPerMy[cell], 0.0f);
            inTheOcean += static_cast<double>(mud.SourceKmPerMy[cell]);
        }
    }

    EXPECT_GT(inTheOcean, 0.0);
}

namespace
{
    Cone MakeCone(double shelf_km, double lake_km)
    {
        Cone cone{ .Mesh = continuum::sphere::BuildSphereMesh(7u, k_TestRadiusKm) };
        std::vector<float> elevation;

        for (const math::Double3& dir : cone.Mesh.CellDirs)
        {
            const double fromPoleKm = k_TestRadiusKm * std::acos(dir.z);
            const bool isLand = fromPoleKm < k_LandKm && fromPoleKm >= lake_km;
            cone.FromPoleKm.push_back(fromPoleKm);
            const bool isShelf = fromPoleKm >= k_LandKm && fromPoleKm < k_LandKm + shelf_km;
            cone.ThicknessKm.push_back(isLand ? 36.0f : (isShelf ? 28.0f : 0.0f));
            elevation.push_back(isLand ? static_cast<float>(1.0 + ((k_LandKm - fromPoleKm) * 1.0e-3)) : (isShelf ? -0.5f : -4.0f));
        }

        FloodLand(cone.Mesh, cone.ThicknessKm, elevation, 0.0, continuum::sphere::FlowWays::SidesAndCorners, cone.Flood);
        return cone;
    }

    std::vector<float> MakeShedding(const Cone& cone, double half_angle)
    {
        std::vector<float> shed(cone.FromPoleKm.size(), 0.0f);

        for (size_t cell = 0u; cell < shed.size(); ++cell)
        {
            const math::Double3& dir = cone.Mesh.CellDirs[cell];
            // the last 100 km before the coast, where a river has no room to wander
            const bool isNearCoast = half_angle >= std::numbers::pi || cone.FromPoleKm[cell] > k_LandKm - 100.0;
            const bool isInSector = std::abs(std::atan2(dir.y, dir.x)) <= half_angle;
            shed[cell] = (cone.FromPoleKm[cell] < k_LandKm && isNearCoast && isInSector) ? k_TestShedKm : 0.0f;
        }

        return shed;
    }

    SeaMudMap Solve(const Cone& cone, const std::vector<float>& shed_km)
    {
        SeaMudMap mud{};
        SolveSeaMud(cone.Mesh, cone.Flood, cone.Flood.Receiver, shed_km, k_TestStepMy, mud);
        return mud;
    }
}
