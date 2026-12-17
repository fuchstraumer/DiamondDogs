#include "geo/Drainage.hpp"
#include "geo/Healpix.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace
{
    constexpr uint32_t k_Order = 3u;
    constexpr double k_RadiusM = 6'371'000.0;

    // one elevation per nested cell at k_Order (m above sea level)
    struct Field
    {
        std::vector<float> Elevation_m;
    };

    // land rises with z (1 km per unit z); the cells below z = -0.3 are ocean at -1 km
    [[nodiscard]] Field TiltedPlanet()
    {
        const uint64_t cells = geo::HealpixPixelCount(k_Order);
        Field field{ .Elevation_m = std::vector<float>(cells) };

        for (uint64_t cell = 0u; cell < cells; ++cell)
        {
            const double z = geo::HealpixPixelCenter(cell, k_Order).z;
            field.Elevation_m[cell] = (z < -0.3) ? -1000.0f : static_cast<float>(1000.0 * (z + 0.31));
        }

        return field;
    }

    // Follows the receivers from cell; returns the number of steps to the ocean or the terminal cell, or -1 if the
    // path does not end within the cell count (a cycle)
    [[nodiscard]] int64_t PathLength(const Field& field, const geo::DrainageField& drainage,
                                     uint64_t cell)
    {
        int64_t steps = 0;

        while (field.Elevation_m[cell] >= 0.0f && drainage.Receiver[cell] >= 0)
        {
            cell = static_cast<uint64_t>(drainage.Receiver[cell]);
            steps += 1;

            if (steps > static_cast<int64_t>(field.Elevation_m.size()))
            {
                return -1;
            }
        }

        return steps;
    }

    // The area that reaches the ocean (or the terminal cell) must equal the land area
    void ExpectAreaConserved(const Field& field, const geo::DrainageField& drainage)
    {
        double landArea = 0.0;
        double outletArea = 0.0;

        for (uint64_t cell = 0u; cell < field.Elevation_m.size(); ++cell)
        {
            if (field.Elevation_m[cell] < 0.0f)
            {
                continue;
            }

            landArea += drainage.CellArea_km2;

            if (drainage.Outlet[cell] == static_cast<int64_t>(cell))
            {
                outletArea += static_cast<double>(drainage.Area_km2[cell]);
            }
        }

        EXPECT_NEAR(outletArea, landArea, 1e-4 * landArea);
    }
}

TEST(Drainage, EveryLandCellReachesTheOcean)
{
    const Field field = TiltedPlanet();
    const geo::DrainageField drainage = geo::ClassifyDrainage(k_Order, field.Elevation_m, k_RadiusM);

    for (uint64_t cell = 0u; cell < field.Elevation_m.size(); ++cell)
    {
        if (field.Elevation_m[cell] < 0.0f)
        {
            EXPECT_EQ(drainage.Receiver[cell], -1);
            EXPECT_EQ(drainage.Outlet[cell], -1);
            continue;
        }

        const int64_t receiver = drainage.Receiver[cell];
        ASSERT_GE(receiver, 0) << cell;
        ASSERT_GE(PathLength(field, drainage, cell), 1) << cell;
        // the outlet is a land cell next to the ocean
        const uint64_t outlet = static_cast<uint64_t>(drainage.Outlet[cell]);
        EXPECT_GE(field.Elevation_m[outlet], 0.0f);
        EXPECT_LT(field.Elevation_m[static_cast<uint64_t>(drainage.Receiver[outlet])], 0.0f);
    }

    ExpectAreaConserved(field, drainage);
    EXPECT_TRUE(drainage.Sinks.empty());
}

TEST(Drainage, RecordsAPitAndItsSpill)
{
    Field field = TiltedPlanet();
    const uint64_t pit = geo::HealpixNestedIndex(math::Double3{ 0.6, 0.0, 0.8 }, k_Order);
    const float before = field.Elevation_m[pit];
    field.Elevation_m[pit] = 10.0f;

    const geo::DrainageField drainage = geo::ClassifyDrainage(k_Order, field.Elevation_m, k_RadiusM);

    ASSERT_EQ(drainage.Sinks.size(), 1u);
    const geo::SinkBasin& sink = drainage.Sinks.front();
    EXPECT_EQ(sink.CellCount, 1u);
    EXPECT_EQ(drainage.Sink[pit], 0);
    // it fills to its lowest neighbour, which is the spill cell
    EXPECT_GT(sink.SpillElevation_m, 10.0f);
    EXPECT_LT(sink.SpillElevation_m, before);
    EXPECT_FLOAT_EQ(drainage.PondDepth_m[pit], sink.SpillElevation_m - 10.0f);
    EXPECT_FLOAT_EQ(field.Elevation_m[sink.SpillCell], sink.SpillElevation_m);
    EXPECT_GE(PathLength(field, drainage, pit), 1);
    ExpectAreaConserved(field, drainage);
}

TEST(Drainage, APlanetWithNoOceanDrainsToItsLowestCell)
{
    Field field = TiltedPlanet();

    for (float& elevation : field.Elevation_m)
    {
        elevation = (elevation < 0.0f) ? 0.0f : elevation;
    }

    const geo::DrainageField drainage = geo::ClassifyDrainage(k_Order, field.Elevation_m, k_RadiusM);
    uint64_t terminals = 0u;

    for (uint64_t cell = 0u; cell < field.Elevation_m.size(); ++cell)
    {
        terminals += (drainage.Receiver[cell] < 0) ? 1u : 0u;
        ASSERT_GE(PathLength(field, drainage, cell), 0) << cell;
    }

    EXPECT_EQ(terminals, 1u);
    ExpectAreaConserved(field, drainage);
}

namespace
{
    // the great-circle distance between two cell centres at k_Order (km)
    [[nodiscard]] double CentreDistanceKm(uint64_t from, uint64_t to)
    {
        const math::Double3 a = geo::HealpixPixelCenter(from, k_Order);
        const math::Double3 b = geo::HealpixPixelCenter(to, k_Order);
        const double cosine = std::clamp((a.x * b.x) + (a.y * b.y) + (a.z * b.z), -1.0, 1.0);
        return (k_RadiusM / 1000.0) * std::acos(cosine);
    }

    [[nodiscard]] bool IsLand(const Field& field, int64_t cell)
    {
        return cell >= 0 && field.Elevation_m[static_cast<uint64_t>(cell)] >= 0.0f;
    }
}

TEST(Drainage, DistanceToOutletGrowsUpstream)
{
    const Field field = TiltedPlanet();
    const geo::DrainageField drainage = geo::ClassifyDrainage(k_Order, field.Elevation_m, k_RadiusM);

    for (uint64_t cell = 0u; cell < field.Elevation_m.size(); ++cell)
    {
        const int64_t receiver = drainage.Receiver[cell];

        if (!IsLand(field, static_cast<int64_t>(cell)) || !IsLand(field, receiver))
        {
            EXPECT_EQ(drainage.DistanceToOutlet_km[cell], 0.0f) << cell;
            continue;
        }

        const uint64_t next = static_cast<uint64_t>(receiver);
        const double expected = static_cast<double>(drainage.DistanceToOutlet_km[next]) + CentreDistanceKm(cell, next);
        EXPECT_NEAR(drainage.DistanceToOutlet_km[cell], expected, 1e-4 * expected) << cell;
        EXPECT_GT(drainage.DistanceToOutlet_km[cell], drainage.DistanceToOutlet_km[next]) << cell;
    }
}

TEST(Drainage, MeanTransportMatchesEveryPathWalked)
{
    Field field = TiltedPlanet();
    // a pit, so that one path crosses a filled depression
    field.Elevation_m[geo::HealpixNestedIndex(math::Double3{ 0.6, 0.0, 0.8 }, k_Order)] = 10.0f;
    const geo::DrainageField drainage = geo::ClassifyDrainage(k_Order, field.Elevation_m, k_RadiusM);

    // brute force: walk the path from every land cell, and add the distance so far to each cell on it
    const uint64_t cells = field.Elevation_m.size();
    std::vector<double> count(cells, 0.0);
    std::vector<double> sum(cells, 0.0);

    for (uint64_t start = 0u; start < cells; ++start)
    {
        if (!IsLand(field, static_cast<int64_t>(start)))
        {
            continue;
        }

        uint64_t cell = start;
        double travelled = 0.0;
        count[cell] += 1.0;

        while (IsLand(field, drainage.Receiver[cell]))
        {
            const uint64_t next = static_cast<uint64_t>(drainage.Receiver[cell]);
            travelled += CentreDistanceKm(cell, next);
            cell = next;
            count[cell] += 1.0;
            sum[cell] += travelled;
        }
    }

    double largest = 0.0;

    for (uint64_t cell = 0u; cell < cells; ++cell)
    {
        if (!IsLand(field, static_cast<int64_t>(cell)))
        {
            EXPECT_EQ(drainage.MeanTransport_km[cell], 0.0f) << cell;
            continue;
        }

        const double expected = sum[cell] / count[cell];
        EXPECT_NEAR(drainage.MeanTransport_km[cell], expected, 1e-3 + (1e-4 * expected)) << cell;
        largest = std::max(largest, expected);
    }

    // the outlets of the tilted planet gather paths of thousands of km
    EXPECT_GT(largest, 1000.0);
}
