#include "SpherePlateDrift.hpp"
#include "math/MathDouble.hpp"
#include <cmath>
#include <cstddef>
#include <gtest/gtest.h>
#include <numbers>
#include <vector>

namespace
{
    using continuum::sphere::PlateDriftGrid;
    using math::Double3;

    constexpr double k_TestRadiusKm = 6371.0;
    constexpr double k_TestReachKm = 3000.0;
    const Double3 k_East{ 1.0, 0.0, 0.0 };
    const Double3 k_West{ -1.0, 0.0, 0.0 };

    // Round continents of 35 degrees around the given places
    std::vector<double> SharesAround(const PlateDriftGrid& grid, const std::vector<Double3>& middles)
    {
        std::vector<double> shares(grid.Dirs.size(), 0.0);
        const double edge = std::cos(35.0 * std::numbers::pi / 180.0);

        for (size_t c = 0u; c < shares.size(); ++c)
        {
            for (const Double3& middle : middles)
            {
                shares[c] = (grid.Dirs[c].Dot(middle) > edge) ? 1.0 : shares[c];
            }
        }

        return shares;
    }

    Double3 TurnAt(const std::vector<float>& turns, size_t solve_cell)
    {
        const size_t first = (solve_cell << 4u) * 4u;
        return Double3{ turns[first], turns[first + 1u], turns[first + 2u] };
    }

    size_t CellNearest(const PlateDriftGrid& grid, const Double3& dir)
    {
        size_t best = 0u;

        for (size_t c = 1u; c < grid.Dirs.size(); ++c)
        {
            best = (grid.Dirs[c].Dot(dir) > grid.Dirs[best].Dot(dir)) ? c : best;
        }

        return best;
    }
}

TEST(PlateDriftTest, ACarriedContinentKeepsItsTurnAndTheSeaHasNone)
{
    const PlateDriftGrid grid = continuum::sphere::MakePlateDriftGrid(k_TestRadiusKm);
    const Double3 pole{ 10.0, -20.0, 30.0 };
    std::vector<Double3> push(grid.Dirs.size());

    for (size_t c = 0u; c < push.size(); ++c)
    {
        push[c] = pole.Cross(grid.Dirs[c]);
    }

    std::vector<float> turns;
    continuum::sphere::SolvePlateTurns(grid, SharesAround(grid, { k_East }), push, k_TestReachKm, turns);
    const size_t middle = CellNearest(grid, k_East);
    const Double3 r = grid.Dirs[middle];
    const Double3 miss = TurnAt(turns, middle).Cross(r) - pole.Cross(r);
    EXPECT_LT(miss.Length(), 0.02 * pole.Length());
    EXPECT_FLOAT_EQ(turns[(middle << 4u) * 4u + 3u], 1.0f);
    EXPECT_FLOAT_EQ(turns[(CellNearest(grid, k_West) << 4u) * 4u + 3u], 0.0f);
}

TEST(PlateDriftTest, APushFromBothSidesMovesNoPlate)
{
    const PlateDriftGrid grid = continuum::sphere::MakePlateDriftGrid(k_TestRadiusKm);
    std::vector<Double3> push(grid.Dirs.size());

    for (size_t c = 0u; c < push.size(); ++c)
    {
        const Double3 r = grid.Dirs[c];
        push[c] = (k_East - r * r.Dot(k_East)) * 40.0;
    }

    std::vector<float> turns;
    continuum::sphere::SolvePlateTurns(grid, SharesAround(grid, { k_East }), push, k_TestReachKm, turns);
    const size_t halfway = CellNearest(grid, Double3{ std::cos(0.3), std::sin(0.3), 0.0 });
    const double alone = push[halfway].Length();
    const double asPlate = TurnAt(turns, halfway).Cross(grid.Dirs[halfway]).Length();
    EXPECT_GT(alone, 11.0);
    EXPECT_LT(asPlate, 0.35 * alone);
}

TEST(PlateDriftTest, ASeaPartsTwoPlates)
{
    const PlateDriftGrid grid = continuum::sphere::MakePlateDriftGrid(k_TestRadiusKm);
    const Double3 north{ 0.0, 0.0, 30.0 };
    std::vector<Double3> push(grid.Dirs.size());

    for (size_t c = 0u; c < push.size(); ++c)
    {
        const double side = (grid.Dirs[c].x > 0.0) ? 1.0 : -1.0;
        push[c] = (north * side).Cross(grid.Dirs[c]);
    }

    std::vector<float> turns;
    continuum::sphere::SolvePlateTurns(grid, SharesAround(grid, { k_East, k_West }), push, k_TestReachKm, turns);
    EXPECT_NEAR(TurnAt(turns, CellNearest(grid, k_East)).z, 30.0, 0.6);
    EXPECT_NEAR(TurnAt(turns, CellNearest(grid, k_West)).z, -30.0, 0.6);
}
