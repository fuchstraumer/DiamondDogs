#include "SphereMesh.hpp"
#include "SphereTypes.hpp"
#include "SphereWaves.hpp"
#include "math/MathDouble.hpp"
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <numbers>
#include <vector>

namespace
{
    using continuum::sphere::SphereMeshData;
    using continuum::sphere::WaveLaw;
    using continuum::sphere::WaveMap;

    constexpr double k_TestRadiusKm = 6371.0;
    constexpr WaveLaw k_Law{ .RetreatKmPerMy = 10.0, .BaseKm = 0.15, .ShelterKm = 40.0 };

    // Land round the north pole, then a shelf, then deep sea. The heights are above the sea.
    struct Cap
    {
        SphereMeshData Mesh;
        std::vector<float> AboveSeaKm;
        std::vector<uint8_t> Ocean;
        std::vector<double> FromPoleKm;
    };

    [[nodiscard]] Cap MakeCap(double land_km, double shelf_km, bool is_open);
    [[nodiscard]] double Sum(const std::vector<float>& values);
}

TEST(Waves, TakeTheCrossSectionThatTheCoastLoses)
{
    const Cap cap = MakeCap(1500.0, 0.0, true);
    WaveMap waves{};
    SolveWaves(cap.Mesh, cap.AboveSeaKm, cap.Ocean, k_Law, waves);
    const double perMyKm3 = Sum(waves.WearKmPerMy) * cap.Mesh.CellAreaKm2;
    const double coastKm = 2.0 * std::numbers::pi * k_TestRadiusKm * std::sin(1500.0 / k_TestRadiusKm);
    // 10 km per My of a coast 0.5 km above the sea and 0.15 km below it. The stair of cells gives a quarter more or less by direction.
    const double exact = coastKm * 10.0 * 0.65;
    EXPECT_NEAR(perMyKm3 / exact, 1.0, 0.25);
}

TEST(Waves, OnlyCoastsWear)
{
    const Cap cap = MakeCap(1500.0, 0.0, true);
    WaveMap waves{};
    SolveWaves(cap.Mesh, cap.AboveSeaKm, cap.Ocean, k_Law, waves);

    for (size_t cell = 0u; cell < cap.FromPoleKm.size(); ++cell)
    {
        const bool isNearCoast = std::abs(cap.FromPoleKm[cell] - 1500.0) < 1.5 * cap.Mesh.DxKm;
        EXPECT_TRUE(isNearCoast || waves.WearKmPerMy[cell] == 0.0f);
    }
}

TEST(Waves, AShallowShelfSheltersTheCoast)
{
    const Cap open = MakeCap(1500.0, 0.0, true);
    const Cap sheltered = MakeCap(1500.0, 100.0, true);
    WaveMap waves{};
    SolveWaves(open.Mesh, open.AboveSeaKm, open.Ocean, k_Law, waves);
    const double openSum = Sum(waves.WearKmPerMy);
    SolveWaves(sheltered.Mesh, sheltered.AboveSeaKm, sheltered.Ocean, k_Law, waves);
    // The way over the shelf is 100 km, give or take one cell.
    const double share = Sum(waves.WearKmPerMy) / openSum;
    EXPECT_GT(share, std::exp(-(100.0 + sheltered.Mesh.DxKm) / 40.0));
    EXPECT_LT(share, std::exp(-(100.0 - (2.0 * sheltered.Mesh.DxKm)) / 40.0));
}

TEST(Waves, LakesHaveNone)
{
    const Cap cap = MakeCap(1500.0, 0.0, false);
    WaveMap waves{};
    SolveWaves(cap.Mesh, cap.AboveSeaKm, cap.Ocean, k_Law, waves);
    EXPECT_EQ(Sum(waves.WearKmPerMy), 0.0);
}

namespace
{
    Cap MakeCap(double land_km, double shelf_km, bool is_open)
    {
        Cap cap{ .Mesh = continuum::sphere::BuildSphereMesh(7u, k_TestRadiusKm), .AboveSeaKm = {}, .Ocean = {}, .FromPoleKm = {} };

        for (const math::Double3& dir : cap.Mesh.CellDirs)
        {
            const double fromPoleKm = k_TestRadiusKm * std::acos(dir.z);
            const bool isLand = fromPoleKm < land_km;
            const bool isShelf = !isLand && fromPoleKm < land_km + shelf_km;
            cap.FromPoleKm.push_back(fromPoleKm);
            // the shelf lies at the wave base, so it does not wear itself
            cap.AboveSeaKm.push_back(isLand ? 0.5f : (isShelf ? -0.15f : -4.0f));
            cap.Ocean.push_back((!isLand && is_open) ? uint8_t{ 1u } : uint8_t{ 0u });
        }

        return cap;
    }

    double Sum(const std::vector<float>& values)
    {
        double sum = 0.0;

        for (const float value : values)
        {
            sum += static_cast<double>(value);
        }

        return sum;
    }
}
