#include "SphereLava.hpp"
#include "SphereMesh.hpp"
#include "SphereTypes.hpp"
#include "geo/Healpix.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

namespace
{
    using continuum::sphere::BuildSphereMesh;
    using continuum::sphere::FloodLavaVolumeKm3;
    using continuum::sphere::LavaGround;
    using continuum::sphere::LayFloodLava;
    using continuum::sphere::SphereMeshData;
    using math::Double3;

    constexpr double k_VolumeKm3 = 1.0e6;
    const Double3 k_Vent{ 1.0, 0.0, 0.0 };

    struct FlatPlanet
    {
        SphereMeshData Mesh;
        std::vector<float> Height;
        std::vector<float> Thickness;
        std::vector<float> Trait;
    };

    [[nodiscard]] FlatPlanet MakeFlatPlanet(uint32_t order);
    [[nodiscard]] std::vector<float> Erupt(const FlatPlanet& planet, const Double3& vent);
    [[nodiscard]] double AreaKm2(const FlatPlanet& planet, const std::vector<float>& lava);
}

TEST(FloodLavaTest, KeepsItsVolume)
{
    const FlatPlanet planet = MakeFlatPlanet(6u);
    const std::vector<float> lava = Erupt(planet, k_Vent);
    double volumeKm3 = 0.0;

    for (const float km : lava)
    {
        EXPECT_GE(km, 0.0f);
        volumeKm3 += static_cast<double>(km) * planet.Mesh.CellAreaKm2;
    }

    EXPECT_NEAR(volumeKm3 / k_VolumeKm3, 1.0, 1.0e-6);
}

TEST(FloodLavaTest, StopsAtMountains)
{
    FlatPlanet planet = MakeFlatPlanet(6u);

    // a wall round the vent, 700 to 1100 km away: the lava inside is less than 1 km deep
    for (size_t i = 0u; i < planet.Height.size(); ++i)
    {
        const double awayKm = std::acos(std::clamp(planet.Mesh.CellDirs[i].x, -1.0, 1.0)) * planet.Mesh.RadiusKm;
        planet.Height[i] = (awayKm > 700.0 && awayKm < 1100.0) ? 6.0f : 0.0f;
    }

    LavaGround ground{ .HeightKm = planet.Height, .ThicknessKm = planet.Thickness, .TraitMass = planet.Trait };
    std::vector<float> lava;
    LayFloodLava(planet.Mesh, ground, k_Vent, 0.05 * k_VolumeKm3, lava);

    for (size_t i = 0u; i < lava.size(); ++i)
    {
        EXPECT_TRUE(lava[i] == 0.0f || planet.Mesh.CellDirs[i].x > std::cos(700.0 / planet.Mesh.RadiusKm)) << i;
    }
}

TEST(FloodLavaTest, IsNoDiscOnFlatGround)
{
    const FlatPlanet planet = MakeFlatPlanet(7u);
    double sum = 0.0;

    for (const Double3& vent : { k_Vent, Double3{ 0.0, 1.0, 0.0 }, Double3{ 0.0, -0.6, 0.8 }, Double3{ -0.6, 0.0, -0.8 } })
    {
        const std::vector<float> lava = Erupt(planet, vent);
        double sides = 0.0;

        for (uint32_t cell = 0u; cell < static_cast<uint32_t>(lava.size()); ++cell)
        {
            const auto neighbors = geo::HealpixNeighbors8(cell, planet.Mesh.Order);

            for (size_t k = 0u; k < neighbors.size(); k += 2u)
            {
                sides += (lava[cell] > 0.0f && neighbors[k] >= 0 && lava[static_cast<size_t>(neighbors[k])] <= 0.0f) ? 1.0 : 0.0;
            }
        }

        // the steps of the cells make an outline 4 / pi longer
        const double outlineKm = sides * std::sqrt(planet.Mesh.CellAreaKm2) * std::numbers::pi / 4.0;
        sum += 4.0 * std::numbers::pi * AreaKm2(planet, lava) / (outlineKm * outlineKm);
    }

    EXPECT_LT(sum / 4.0, 0.6) << "a disc has 1";
}

TEST(FloodLavaTest, IsTheSameAtTheNextOrder)
{
    const FlatPlanet coarse = MakeFlatPlanet(6u);
    const FlatPlanet fine = MakeFlatPlanet(7u);
    const double coarseKm2 = AreaKm2(coarse, Erupt(coarse, k_Vent));
    const double fineKm2 = AreaKm2(fine, Erupt(fine, k_Vent));
    EXPECT_NEAR(coarseKm2 / fineKm2, 1.0, 0.15);
}

TEST(FloodLavaTest, HasManySizes)
{
    std::vector<double> volumes;

    for (int32_t i = 0; i < 200; ++i)
    {
        const double angle = 0.05 * static_cast<double>(i);
        volumes.push_back(FloodLavaVolumeKm3(Double3{ std::cos(angle), std::sin(angle), 0.1 * std::sin(3.0 * angle) }, k_VolumeKm3));
    }

    std::ranges::sort(volumes);
    EXPECT_GE(volumes.front(), 0.05 * k_VolumeKm3);
    EXPECT_LE(volumes.back(), k_VolumeKm3);
    EXPECT_GT(volumes[180] / volumes[20], 5.0);
}

namespace
{
    FlatPlanet MakeFlatPlanet(uint32_t order)
    {
        FlatPlanet planet{ .Mesh = BuildSphereMesh(order, 6371.0), .Height = {}, .Thickness = {}, .Trait = {} };
        planet.Height.assign(planet.Mesh.CellDirs.size(), 0.0f);
        planet.Thickness.assign(planet.Mesh.CellDirs.size(), 36.0f);
        planet.Trait.assign(planet.Mesh.CellDirs.size(), 0.0f);
        return planet;
    }

    std::vector<float> Erupt(const FlatPlanet& planet, const Double3& vent)
    {
        const LavaGround ground{ .HeightKm = planet.Height, .ThicknessKm = planet.Thickness, .TraitMass = planet.Trait };
        std::vector<float> lava;
        LayFloodLava(planet.Mesh, ground, vent, k_VolumeKm3, lava);
        return lava;
    }

    double AreaKm2(const FlatPlanet& planet, const std::vector<float>& lava)
    {
        const auto isCovered = [](float km) { return km > 0.0f; };
        return static_cast<double>(std::ranges::count_if(lava, isCovered)) * planet.Mesh.CellAreaKm2;
    }
}
