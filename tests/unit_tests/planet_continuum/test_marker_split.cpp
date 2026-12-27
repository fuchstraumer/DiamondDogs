#include <gtest/gtest.h>

#include "MarkerSplit.hpp"
#include "SphereConstants.hpp"
#include "SphereMesh.hpp"
#include "SphereTypes.hpp"
#include "geo/Healpix.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <set>
#include <vector>

namespace
{
    using continuum::sphere::k_MarkerAllocHeaderInts;
    using continuum::sphere::k_MarkerTileCapacity;
    using continuum::sphere::MarkerRecordHost;
    using continuum::sphere::MarkerSplitStats;
    using continuum::sphere::MarkerTiles;
    using continuum::sphere::MarkerTilesOut;
    using continuum::sphere::SphereMeshData;
    using continuum::sphere::SplitMeshes;

    constexpr uint32_t k_CoarseOrder = 4u;
    constexpr uint32_t k_NoTile = 0xFFFFFFFFu;
    constexpr uint32_t k_Alive = 0x10u;

    struct Tiles
    {
        std::vector<MarkerRecordHost> Pool;
        std::vector<uint32_t> PageTable;
        std::vector<uint32_t> TileCount;
        std::vector<int32_t> Allocator;
    };

    [[nodiscard]] Tiles EmptyTiles(const SphereMeshData& mesh)
    {
        const size_t tiles = mesh.CellDirs.size() / 64u;
        return Tiles
        {
            .Pool = std::vector<MarkerRecordHost>(tiles * k_MarkerTileCapacity),
            .PageTable = std::vector<uint32_t>(tiles, k_NoTile),
            .TileCount = std::vector<uint32_t>(tiles, 0u),
            .Allocator = std::vector<int32_t>(k_MarkerAllocHeaderInts + tiles, 0),
        };
    }

    [[nodiscard]] math::Double3 PlaceOf(const MarkerRecordHost& marker)
    {
        const double x = marker.OctPos[0];
        const double y = marker.OctPos[1];
        const double z = 1.0 - std::abs(x) - std::abs(y);
        const math::Double3 dir = (z >= 0.0)
            ? math::Double3{ x, y, z }
            : math::Double3{ std::copysign(1.0 - std::abs(y), x), std::copysign(1.0 - std::abs(x), y), z };
        return dir * (1.0 / dir.Length());
    }

    // The strain ellipse, which does not depend on the axes of the marker: how long the ground direction
    // becomes
    [[nodiscard]] double StretchAlong(const MarkerRecordHost& marker, const math::Double3& ground)
    {
        const math::Double3 dir = PlaceOf(marker);
        const bool alongY = std::abs(dir.y) >= std::abs(dir.x) && std::abs(dir.y) >= std::abs(dir.z);
        const math::Double3 across =
            (alongY ? math::Double3{ 0.0, 0.0, 1.0 } : math::Double3{ 0.0, 1.0, 0.0 }).Cross(dir);
        const math::Double3 first = across * (1.0 / across.Length());
        const math::Double3 second = dir.Cross(first);
        const math::Double3 e1 = first * marker.Deformation[0] + second * marker.Deformation[2];
        const math::Double3 e2 = first * marker.Deformation[1] + second * marker.Deformation[3];
        return std::hypot(e1.Dot(ground), e2.Dot(ground));
    }

    class MarkerSplit : public ::testing::Test
    {
    protected:
        MarkerSplit() :
            coarse{ continuum::sphere::BuildSphereMesh(k_CoarseOrder, 6371.0) },
            fine{ continuum::sphere::BuildSphereMesh(k_CoarseOrder + 1u, 6371.0) },
            before{ EmptyTiles(coarse) },
            after{ EmptyTiles(fine) },
            thickness(fine.CellDirs.size(), 0.0f)
        {
        }

        // Crust on the northern half, with 3 to 5 markers per cell. LipHalf is the name of the marker,
        // TerraneVolc the name of its parent cell.
        void SeedNorth()
        {
            uint32_t used = 0u;

            for (size_t tile = 0u; tile < before.PageTable.size(); ++tile)
            {
                uint32_t count = 0u;

                for (size_t cell = tile * 64u; cell < (tile + 1u) * 64u; ++cell)
                {
                    if (coarse.CellDirs[cell].z <= 0.1)
                    {
                        continue;
                    }

                    std::fill_n(thickness.begin() + static_cast<ptrdiff_t>(cell * 4u), 4, 36.0f);

                    for (uint32_t k = 0u; k < 3u + (cell % 3u); ++k)
                    {
                        const uint64_t place = (((cell * 16u) + ((k * 7u + cell) % 16u)) * 4u) + 1u;
                        const math::Double3 dir = geo::HealpixPixelCenter(place, k_CoarseOrder + 3u);
                        before.Pool[(used * k_MarkerTileCapacity) + count] =
                            MakeMarker(dir, static_cast<uint32_t>(cell));
                        ++count;
                    }
                }

                before.TileCount[tile] = count;
                before.PageTable[tile] = (count > 0u) ? used : k_NoTile;
                used += (count > 0u) ? 1u : 0u;
            }
        }

        [[nodiscard]] MarkerRecordHost MakeMarker(const math::Double3& dir, uint32_t parent)
        {
            const double scale = 1.0 / (std::abs(dir.x) + std::abs(dir.y) + std::abs(dir.z));
            ++markerCount;
            return MarkerRecordHost
            {
                .Deformation = { 1.7f, 0.3f, -0.2f, 0.6f },
                .OctPos = { static_cast<float>(dir.x * scale), static_cast<float>(dir.y * scale) },
                .LipHalf = markerCount,
                .Meta = k_Alive | 2u,
                .TerraneVolc = parent,
                .VolcHalfs = 5u,
                .CoverHalfs = 6u,
                .TectHalfs = 7u,
            };
        }

        [[nodiscard]] MarkerSplitStats Split()
        {
            const MarkerTiles source{ before.Pool, before.PageTable, before.TileCount, before.Allocator };
            const MarkerTilesOut target{ after.Pool, after.PageTable, after.TileCount, after.Allocator };
            return continuum::sphere::SplitMarkers(SplitMeshes{ coarse, fine }, thickness, source, target);
        }

        SphereMeshData coarse;
        SphereMeshData fine;
        Tiles before;
        Tiles after;
        std::vector<float> thickness;
        uint32_t markerCount = 0u;
    };
}

TEST_F(MarkerSplit, KeepsEveryMarkerAndFillsEveryChildFromItsParent)
{
    SeedNorth();
    const MarkerSplitStats stats = Split();
    EXPECT_EQ(stats.Kept, static_cast<int64_t>(markerCount));
    EXPECT_EQ(stats.Lost, 0);
    std::vector<int32_t> perCell(fine.CellDirs.size(), 0);
    std::set<uint32_t> unchanged;
    std::vector<const MarkerRecordHost*> byName(markerCount + 1u, nullptr);

    for (const MarkerRecordHost& marker : before.Pool)
    {
        if (marker.Meta != 0u)
        {
            byName[marker.LipHalf] = &marker;
        }
    }

    for (size_t tile = 0u; tile < after.PageTable.size(); ++tile)
    {
        for (uint32_t k = 0u; k < after.TileCount[tile]; ++k)
        {
            const MarkerRecordHost& marker = after.Pool[(after.PageTable[tile] * k_MarkerTileCapacity) + k];
            const uint64_t cell = geo::HealpixNestedIndex(PlaceOf(marker), fine.Order);
            ASSERT_NE(marker.Meta & k_Alive, 0u);
            ASSERT_EQ(cell / 64u, tile);
            ASSERT_EQ(marker.TerraneVolc, cell / 4u);
            ASSERT_EQ(marker.VolcHalfs, 5u);
            ++perCell[cell];

            if (std::memcmp(&marker, byName[marker.LipHalf], sizeof(marker)) == 0)
            {
                unchanged.insert(marker.LipHalf);
            }
        }
    }

    EXPECT_EQ(unchanged.size(), size_t{ markerCount });

    for (size_t cell = 0u; cell < perCell.size(); ++cell)
    {
        ASSERT_TRUE((thickness[cell] > 0.0f) ? perCell[cell] >= 3 : perCell[cell] == 0) << "cell " << cell;
    }
}

TEST_F(MarkerSplit, EveryPoolTileIsUsedOnceOrFreeOnce)
{
    SeedNorth();
    (void)Split();
    std::vector<int32_t> seen(after.PageTable.size(), 0);

    for (const uint32_t poolTile : after.PageTable)
    {
        if (poolTile != k_NoTile)
        {
            ++seen[poolTile];
        }
    }

    const int32_t freeTiles = after.Allocator[0];
    ASSERT_GT(freeTiles, 0);

    for (int32_t i = 0; i < freeTiles; ++i)
    {
        ++seen[static_cast<size_t>(after.Allocator[static_cast<size_t>(k_MarkerAllocHeaderInts + i)])];
    }

    EXPECT_TRUE(std::ranges::all_of(seen, [](int32_t count) { return count == 1; }));
}

// The axes of a marker jump where |y| becomes the largest part of the direction. The fold direction must not.
TEST_F(MarkerSplit, CopiesKeepTheirFoldDirectionInSpace)
{
    SeedNorth();
    (void)Split();
    std::vector<const MarkerRecordHost*> byName(markerCount + 1u, nullptr);
    int32_t copies = 0;
    int32_t acrossTheJump = 0;

    for (const MarkerRecordHost& marker : before.Pool)
    {
        if (marker.Meta != 0u)
        {
            byName[marker.LipHalf] = &marker;
        }
    }

    for (const MarkerRecordHost& marker : after.Pool)
    {
        if (marker.Meta == 0u)
        {
            continue;
        }

        const MarkerRecordHost& source = *byName[marker.LipHalf];
        const math::Double3 place = PlaceOf(marker);
        const math::Double3 sourcePlace = PlaceOf(source);

        if ((place - sourcePlace).Length() < 1.0e-9)
        {
            continue;
        }

        const auto alongY = [](const math::Double3& dir)
        {
            return std::abs(dir.y) >= std::abs(dir.x) && std::abs(dir.y) >= std::abs(dir.z);
        };
        ++copies;
        acrossTheJump += (alongY(place) != alongY(sourcePlace)) ? 1 : 0;

        for (const math::Double3& direction :
             { math::Double3{ 0.6, 0.0, 0.8 }, math::Double3{ 0.0, 1.0, 0.0 } })
        {
            const math::Double3 ground = sourcePlace.Cross(direction);
            const math::Double3 unit = ground * (1.0 / ground.Length());
            ASSERT_NEAR(StretchAlong(marker, unit), StretchAlong(source, unit), 0.05);
        }
    }

    EXPECT_GT(copies, 1000);
    EXPECT_GT(acrossTheJump, 0);
}
