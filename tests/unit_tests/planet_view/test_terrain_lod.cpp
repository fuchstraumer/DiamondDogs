#include "CaptureImport.hpp"
#include "TerrainLod.hpp"
#include "geo/Healpix.hpp"
#include <gtest/gtest.h>
#include <cmath>
#include <unordered_set>

namespace
{
    constexpr double k_Radius = 6'371'000.0;
    constexpr uint32_t k_Order = 6u;

    [[nodiscard]] planet_view::HeightField MakeField()
    {
        planet_view::HeightField field{ .Order = k_Order, .Elevation_m = {}, .FloodBasalt_km = {} };
        field.Elevation_m.resize(geo::HealpixPixelCount(k_Order));

        for (size_t index = 0u; index < field.Elevation_m.size(); ++index)
        {
            field.Elevation_m[index] = static_cast<float>(3000.0 * std::sin(static_cast<double>(index) * 0.37));
        }

        return field;
    }

    // planes that keep every point inside
    [[nodiscard]] planet_view::LodView MakeView(const math::Double3& eye)
    {
        planet_view::LodView view{};
        view.EyePlanet = eye;

        for (planet_view::LodPlane& plane : view.Frustum)
        {
            plane = planet_view::LodPlane{ .Normal = math::Double3{ 0.0, 0.0, 0.0 }, .Offset = 1.0 };
        }

        view.ProjectionScale = 900.0 / (2.0 * std::tan(0.45));
        view.PixelThreshold = 2.0;
        view.HeightScale = 1.0;
        return view;
    }

    [[nodiscard]] uint64_t KeyOf(uint32_t level, uint64_t nested)
    {
        return (uint64_t{ level } << 48u) | nested;
    }

    [[nodiscard]] uint64_t NestedOf(const planet_view::LodPatch& patch)
    {
        return geo::HealpixFromFacePixel(geo::HealpixFacePixel{ .Face = patch.Face, .X = patch.X, .Y = patch.Y }, patch.Level);
    }

    // Checks that the leaves tile the sphere, that edge neighbours differ by at most one level, and the crack masks
    void ExpectRestrictedCover(const std::vector<planet_view::LodPatch>& leaves)
    {
        double area = 0.0;
        std::unordered_set<uint64_t> keys;

        for (const planet_view::LodPatch& leaf : leaves)
        {
            area += std::ldexp(1.0, -2 * static_cast<int>(leaf.Level));
            EXPECT_TRUE(keys.insert(KeyOf(leaf.Level, NestedOf(leaf))).second);
        }

        EXPECT_DOUBLE_EQ(area, 12.0);

        // W, E, S, N in HealpixNeighbors8, in CoarserEdges bit order
        constexpr std::array<size_t, 4> slots{ 0u, 4u, 6u, 2u };

        for (const planet_view::LodPatch& leaf : leaves)
        {
            const std::array<int64_t, 8> neighbours = geo::HealpixNeighbors8(NestedOf(leaf), leaf.Level);

            for (size_t bit = 0u; bit < 4u; ++bit)
            {
                const uint64_t neighbour = static_cast<uint64_t>(neighbours[slots[bit]]);
                const bool coarser = (leaf.CoarserEdges >> bit) & 1u;

                // the leaf that covers the neighbour pixel: the pixel itself or an ancestor; none means the
                // neighbour is split finer, which the check from the finer side covers
                int64_t coveringLevel = -1;

                for (uint32_t up = 0u; up <= leaf.Level; ++up)
                {
                    if (keys.contains(KeyOf(leaf.Level - up, neighbour >> (2u * up))))
                    {
                        coveringLevel = static_cast<int64_t>(leaf.Level - up);
                        break;
                    }
                }

                // across an edge the levels differ by at most one, and the crack bit names the coarser side
                if (coveringLevel >= 0)
                {
                    EXPECT_GE(coveringLevel + 1, static_cast<int64_t>(leaf.Level)) << "two levels coarser beside level " << leaf.Level;
                }

                // -1 (no covering leaf) must not read as "one level up" beside a level-0 leaf
                const bool coveredCoarser = (coveringLevel >= 0) && (coveringLevel + 1 == static_cast<int64_t>(leaf.Level));
                EXPECT_EQ(coarser, coveredCoarser) << "crack bit " << bit << " at level " << leaf.Level;
            }
        }
    }
}

TEST(TerrainLod, NearEyeReachesMaxLevelAndStaysRestricted)
{
    const planet_view::HeightField field = MakeField();
    planet_view::TerrainLod lod{ field, k_Radius };
    const math::Double3 up = math::Double3{ 0.3, 0.5, 0.8 }.Normalized();
    std::vector<planet_view::LodPatch> leaves;

    const planet_view::LodStats stats = lod.Select(MakeView(up * (k_Radius + 3500.0)), leaves);
    EXPECT_EQ(lod.MaxLevel(), k_Order - 2u);
    EXPECT_EQ(stats.DeepestLevel, lod.MaxLevel());
    EXPECT_EQ(stats.Leaves, leaves.size());
    EXPECT_EQ(stats.Drawn + stats.HorizonCulled, stats.Leaves);
    ExpectRestrictedCover(leaves);
}

TEST(TerrainLod, FarEyeStaysCoarse)
{
    const planet_view::HeightField field = MakeField();
    planet_view::TerrainLod lod{ field, k_Radius };
    std::vector<planet_view::LodPatch> leaves;

    const planet_view::LodStats stats = lod.Select(MakeView(math::Double3{ 0.0, 0.0, 200.0 * k_Radius }), leaves);
    EXPECT_LE(stats.DeepestLevel, 1u);
    ExpectRestrictedCover(leaves);
}

TEST(TerrainLod, HorizonHidesTheFarSide)
{
    const planet_view::HeightField field = MakeField();
    planet_view::TerrainLod lod{ field, k_Radius };
    const math::Double3 eyeDirection{ 0.0, 0.0, 1.0 };
    std::vector<planet_view::LodPatch> leaves;

    const planet_view::LodStats stats = lod.Select(MakeView(eyeDirection * (2.0 * k_Radius)), leaves);
    EXPECT_GT(stats.HorizonCulled, 0u);
    ExpectRestrictedCover(leaves);

    for (const planet_view::LodPatch& leaf : leaves)
    {
        const double cosine = leaf.CentrePlanet.Dot(eyeDirection) / k_Radius;

        // from 2 R the eye sees to 60 degrees; a patch centred past 120 degrees cannot reach back into view
        if (cosine < -0.5)
        {
            EXPECT_TRUE(leaf.Hidden) << "level " << leaf.Level;
        }

        // the point below the eye is always drawn
        if (cosine > 0.99)
        {
            EXPECT_FALSE(leaf.Hidden);
        }
    }
}

TEST(TerrainLod, OffscreenNodesDoNotSplit)
{
    const planet_view::HeightField field = MakeField();
    planet_view::TerrainLod lod{ field, k_Radius };
    const math::Double3 up{ 0.0, 0.0, 1.0 };
    planet_view::LodView view = MakeView(up * (k_Radius + 3500.0));
    std::vector<planet_view::LodPatch> all;
    std::vector<planet_view::LodPatch> culled;

    (void)lod.Select(view, all);

    // keep only the half space x > 1000 km, which leaves the ground below the eye off screen
    view.Frustum[0] = planet_view::LodPlane{ .Normal = math::Double3{ 1.0, 0.0, 0.0 }, .Offset = -1.0e6 };
    (void)lod.Select(view, culled);

    EXPECT_LT(culled.size(), all.size());
    ExpectRestrictedCover(culled);
}

// TerrainLod walks children as nested = 4 * parent + k, at pixel (2x + (k & 1), 2y + (k >> 1))
TEST(TerrainLod, NestedChildMatchesFacePixel)
{
    for (uint32_t level = 0u; level < 6u; ++level)
    {
        const uint32_t side = 1u << level;

        for (uint32_t face = 0u; face < 12u; ++face)
        {
            for (uint32_t y = 0u; y < side; y += (side > 4u) ? 3u : 1u)
            {
                for (uint32_t x = 0u; x < side; x += (side > 4u) ? 3u : 1u)
                {
                    const uint64_t parent = geo::HealpixFromFacePixel(geo::HealpixFacePixel{ .Face = face, .X = x, .Y = y }, level);

                    for (uint32_t child = 0u; child < 4u; ++child)
                    {
                        const geo::HealpixFacePixel pixel{ .Face = face, .X = 2u * x + (child & 1u), .Y = 2u * y + (child >> 1u) };
                        EXPECT_EQ(geo::HealpixFromFacePixel(pixel, level + 1u), 4u * parent + child);
                    }
                }
            }
        }
    }
}
