#include "SpherePlateDrift.hpp"
#include "SphereConstants.hpp"
#include "SphereMesh.hpp"
#include "SphereTypes.hpp"
#include "geo/Healpix.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

namespace continuum::sphere
{

using math::Double3;
using math::Double4;
using math::DoubleVector;
using math::DoubleVector3x4;

namespace
{
    // Crust thinner than this counts as sea floor, as in Ocean.slang
    constexpr float k_ContinentKm = 20.0f;
    constexpr double k_SpreadPerSweep = 0.2;
    // Keeps the turn of a small continent about its own middle from growing without a limit
    constexpr double k_SpinFloor = 1.0e-3;

    // The least squares fit of one turn, summed over crust. Push: sum of r x v, then the share of continent.
    // Diagonal and Sides: the matrix sum of (1 - r r^T), as xx yy zz and yz xz xy.
    struct TurnFit
    {
        Double4 Push;
        Double4 Diagonal;
        Double4 Sides;
    };

    std::vector<TurnFit> StartFits(const PlateDriftGrid& grid,
                                   std::span<const double> continent_shares,
                                   std::span<const Double3> push_km_per_my);
    void SpreadFits(const PlateDriftGrid& grid,
                    std::span<const double> continent_shares,
                    int32_t sweeps,
                    std::vector<TurnFit>& io_fits);
    std::vector<Double4> SolveFits(std::span<const double> continent_shares, std::span<const TurnFit> fits);
    DoubleVector Dot(const DoubleVector3x4& a, const DoubleVector3x4& b) noexcept;
}

bool HasPlateDrift(const RunOptions& options) noexcept
{
    return options.PlateDrift > 0.0 && options.Order >= k_PlateSolveOrder && options.Scene == SphereSceneKind::NoiseEarth;
}

PlateDriftGrid MakePlateDriftGrid(double planet_radius_km)
{
    const size_t cells = geo::HealpixPixelCount(k_PlateSolveOrder);
    const double cellWidthRad = std::sqrt(4.0 * std::numbers::pi / static_cast<double>(cells));
    PlateDriftGrid grid{};
    grid.CellWidthKm = cellWidthRad * planet_radius_km;
    grid.Dirs.resize(cells);
    grid.Sides.resize(cells);
    grid.Near.resize(k_PlateTurnCells);
    grid.NearWeights.resize(k_PlateTurnCells);

    for (size_t c = 0u; c < cells; ++c)
    {
        grid.Dirs[c] = geo::HealpixPixelCenter(c, k_PlateSolveOrder);
        const std::array<int64_t, 8> around = geo::HealpixNeighbors8(c, k_PlateSolveOrder);

        for (size_t side = 0u; side < 4u; ++side)
        {
            grid.Sides[c][side] = static_cast<uint32_t>(around[side * 2u]);
        }
    }

    constexpr uint32_t k_TableShift = 2u * (k_PlateTurnOrder - k_PlateSolveOrder);

    for (size_t t = 0u; t < k_PlateTurnCells; ++t)
    {
        const size_t home = t >> k_TableShift;
        const Double3 dir = geo::HealpixPixelCenter(t, k_PlateTurnOrder);
        const std::array<int64_t, 8> around = geo::HealpixNeighbors8(home, k_PlateSolveOrder);

        for (size_t k = 0u; k < PlateDriftGrid::k_NearCount; ++k)
        {
            const bool exists = k == 0u || around[k - 1u] != geo::k_HealpixNoNeighbor;
            const size_t cell = (k == 0u || !exists) ? home : static_cast<size_t>(around[k - 1u]);
            const double distance = (dir - grid.Dirs[cell]).Length() / (1.5 * cellWidthRad);
            const double nearness = std::max(1.0 - distance, 0.0);
            grid.Near[t][k] = static_cast<uint32_t>(cell);
            grid.NearWeights[t][k] = exists ? nearness * nearness : 0.0;
        }
    }

    return grid;
}

std::vector<double> ContinentShares(const SphereMeshData& mesh, std::span<const float> thickness_km)
{
    const uint32_t shift = 2u * (mesh.Order - k_PlateSolveOrder);
    const size_t children = size_t{ 1u } << shift;
    std::vector<double> shares(geo::HealpixPixelCount(k_PlateSolveOrder));

    for (size_t c = 0u; c < shares.size(); ++c)
    {
        const std::span<const float> own = thickness_km.subspan(c << shift, children);
        const auto isContinent = [](float km) { return km > k_ContinentKm; };
        shares[c] = static_cast<double>(std::ranges::count_if(own, isContinent)) / static_cast<double>(children);
    }

    return shares;
}

void SolvePlateTurns(const PlateDriftGrid& grid,
                     std::span<const double> continent_shares,
                     std::span<const Double3> push_km_per_my,
                     double reach_km,
                     std::vector<float>& out_turns)
{
    // Sweeps of diffusion that reach as far as a push that fades by 1/e over reach_km
    const double cellsReached = reach_km / grid.CellWidthKm;
    const int32_t sweeps = static_cast<int32_t>(std::lround(cellsReached * cellsReached / k_SpreadPerSweep));
    std::vector<TurnFit> fits = StartFits(grid, continent_shares, push_km_per_my);
    SpreadFits(grid, continent_shares, sweeps, fits);
    const std::vector<Double4> turns = SolveFits(continent_shares, fits);
    out_turns.resize(k_PlateTurnCells * 4u);

    for (size_t t = 0u; t < k_PlateTurnCells; ++t)
    {
        DoubleVector sum = DoubleVector::Zero();

        for (size_t k = 0u; k < PlateDriftGrid::k_NearCount; ++k)
        {
            sum = math::ToDoubleVector(turns[grid.Near[t][k]]).MultiplyAdd(DoubleVector{ grid.NearWeights[t][k] }, sum);
        }

        Double4 turn{};
        sum.Store(turn);
        const double scale = (turn[3] > 0.0) ? 1.0 / turn[3] : 0.0;

        for (size_t axis = 0u; axis < 4u; ++axis)
        {
            out_turns[(t * 4u) + axis] = static_cast<float>(turn[axis] * scale);
        }
    }
}

namespace
{
    std::vector<TurnFit> StartFits(const PlateDriftGrid& grid,
                                   std::span<const double> continent_shares,
                                   std::span<const Double3> push_km_per_my)
    {
        std::vector<TurnFit> fits(grid.Dirs.size());

        for (size_t c = 0u; c < fits.size(); ++c)
        {
            const Double3 r = grid.Dirs[c];
            const double share = continent_shares[c];
            const Double3 push = r.Cross(push_km_per_my[c]) * share;
            fits[c].Push = Double4{ push.x, push.y, push.z, share };
            fits[c].Diagonal = Double4{ share * (1.0 - (r.x * r.x)), share * (1.0 - (r.y * r.y)), share * (1.0 - (r.z * r.z)), 0.0 };
            fits[c].Sides = Double4{ -share * r.y * r.z, -share * r.x * r.z, -share * r.x * r.y, 0.0 };
        }

        return fits;
    }

    // Diffusion through crust only, so that a sea parts two plates and a shared border joins them
    void SpreadFits(const PlateDriftGrid& grid,
                    std::span<const double> continent_shares,
                    int32_t sweeps,
                    std::vector<TurnFit>& io_fits)
    {
        std::vector<uint32_t> land;

        for (size_t c = 0u; c < continent_shares.size(); ++c)
        {
            if (continent_shares[c] > 0.0)
            {
                land.push_back(static_cast<uint32_t>(c));
            }
        }

        std::vector<TurnFit> next = io_fits;

        for (int32_t sweep = 0; sweep < sweeps; ++sweep)
        {
            for (const uint32_t c : land)
            {
                const TurnFit& own = io_fits[c];
                const DoubleVector push = math::ToDoubleVector(own.Push);
                const DoubleVector diagonal = math::ToDoubleVector(own.Diagonal);
                const DoubleVector sides = math::ToDoubleVector(own.Sides);
                DoubleVector newPush = push;
                DoubleVector newDiagonal = diagonal;
                DoubleVector newSides = sides;

                for (const uint32_t neighbor : grid.Sides[c])
                {
                    const DoubleVector flow{ k_SpreadPerSweep * continent_shares[c] * continent_shares[neighbor] };
                    const TurnFit& other = io_fits[neighbor];
                    newPush = (math::ToDoubleVector(other.Push) - push).MultiplyAdd(flow, newPush);
                    newDiagonal = (math::ToDoubleVector(other.Diagonal) - diagonal).MultiplyAdd(flow, newDiagonal);
                    newSides = (math::ToDoubleVector(other.Sides) - sides).MultiplyAdd(flow, newSides);
                }

                newPush.Store(next[c].Push);
                newDiagonal.Store(next[c].Diagonal);
                newSides.Store(next[c].Sides);
            }

            std::swap(io_fits, next);
        }
    }

    // Cramer's rule, four cells at a time. Each result is the turn times the share of continent, then the share.
    std::vector<Double4> SolveFits(std::span<const double> continent_shares, std::span<const TurnFit> fits)
    {
        std::vector<Double4> turns(fits.size());

        for (size_t first = 0u; first < fits.size(); first += 4u)
        {
            std::array<Double4, 3> push{};
            std::array<Double4, 3> diagonal{};
            std::array<Double4, 3> sides{};
            Double4 share{};

            for (size_t lane = 0u; lane < 4u; ++lane)
            {
                const TurnFit& fit = fits[first + lane];
                const double floor = k_SpinFloor * (fit.Diagonal[0] + fit.Diagonal[1] + fit.Diagonal[2]);
                share[lane] = continent_shares[first + lane];

                for (size_t axis = 0u; axis < 3u; ++axis)
                {
                    push[axis][lane] = fit.Push[axis];
                    diagonal[axis][lane] = fit.Diagonal[axis] + floor;
                    sides[axis][lane] = fit.Sides[axis];
                }
            }

            const auto load = [](const Double4& values) { return math::ToDoubleVector(values); };
            const DoubleVector3x4 columnX{ load(diagonal[0]), load(sides[2]), load(sides[1]) };
            const DoubleVector3x4 columnY{ load(sides[2]), load(diagonal[1]), load(sides[0]) };
            const DoubleVector3x4 columnZ{ load(sides[1]), load(sides[0]), load(diagonal[2]) };
            const DoubleVector3x4 wanted{ load(push[0]), load(push[1]), load(push[2]) };
            const DoubleVector3x4 yz = columnY.Cross(columnZ);
            // the sea has a determinant and a push of zero
            const DoubleVector scale = load(share) / (Dot(columnX, yz) + DoubleVector{ 1.0e-60 });
            std::array<Double4, 3> turn{};
            (Dot(wanted, yz) * scale).Store(turn[0]);
            (Dot(wanted, columnZ.Cross(columnX)) * scale).Store(turn[1]);
            (Dot(wanted, columnX.Cross(columnY)) * scale).Store(turn[2]);

            for (size_t lane = 0u; lane < 4u; ++lane)
            {
                turns[first + lane] = Double4{ turn[0][lane], turn[1][lane], turn[2][lane], share[lane] };
            }
        }

        return turns;
    }

    DoubleVector Dot(const DoubleVector3x4& a, const DoubleVector3x4& b) noexcept
    {
        return a.z.MultiplyAdd(b.z, a.x.MultiplyAdd(b.x, a.y * b.y));
    }
}

}
