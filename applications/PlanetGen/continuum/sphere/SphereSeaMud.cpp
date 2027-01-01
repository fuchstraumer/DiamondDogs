#include "SphereSeaMud.hpp"
#include "SphereConstants.hpp"
#include "SphereFlood.hpp"
#include "SphereTypes.hpp"
#include "math/Batch.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace continuum::sphere
{

namespace
{
    using FloatBatch = math::Batch<float, math::k_FloatLanes>;
    using IntBatch = math::Batch<int32_t, math::k_FloatLanes>;
    using FourSides = math::InterleavedInts4<math::k_FloatLanes>;

    // Fans are far wider than a cell, so they spread on a mesh of this order, 100 km on Earth.
    constexpr uint32_t k_FanOrder = 6u;
    // Share of the difference to each of four neighbours that one sweep evens out
    constexpr float k_FanMix = 0.2f;

    [[nodiscard]] uint32_t FanShift(const SphereMeshData& mesh) noexcept;
    void FindFanNeighbours(const SphereMeshData& mesh, std::vector<int32_t>& out_nbrs);
    // Walks over each sea floor, and keeps the large ones.
    void FindOceans(const SphereMeshData& mesh, const LandFlood& flood, SeaMudMap& io_map);
    // Brings the mud to the sea floor: SourceKmPerMy is what each cell of it gets in one step.
    void RouteToSea(const LandFlood& flood, std::span<const uint32_t> receiver, std::span<const float> shed_km, SeaMudMap& io_map);
    void SpreadFans(const SphereMeshData& mesh, SeaMudMap& io_map);
}

bool HasSeaMud(const RunOptions& options) noexcept
{
    return options.TrenchScrape > 0.0;
}

void SolveSeaMud(const SphereMeshData& mesh,
                 const LandFlood& flood,
                 std::span<const uint32_t> receiver,
                 std::span<const float> shed_km,
                 double step_my,
                 SeaMudMap& io_map)
{
    FindOceans(mesh, flood, io_map);
    RouteToSea(flood, receiver, shed_km, io_map);

    if (io_map.FanNbrs.empty())
    {
        FindFanNeighbours(mesh, io_map.FanNbrs);
    }

    const uint32_t shift = FanShift(mesh);
    const size_t nCells = shed_km.size();
    io_map.FanLoadKm.assign(nCells >> shift, 0.0f);
    io_map.FanSeaCells.assign(nCells >> shift, 0.0f);

    // scalar, SIMD exception (b): many cells add to one fan cell
    for (size_t cell = 0u; cell < nCells; ++cell)
    {
        io_map.FanLoadKm[cell >> shift] += (io_map.IsOpen[cell] != 0u) ? io_map.SourceKmPerMy[cell] : 0.0f;
    }

    const std::span<const uint32_t> atSea = std::span{ flood.DownstreamFirst }.first(flood.FirstLand);

    for (const uint32_t cell : atSea)
    {
        io_map.FanSeaCells[cell >> shift] += (io_map.IsOpen[cell] != 0u) ? 1.0f : 0.0f;
    }

    SpreadFans(mesh, io_map);
    std::ranges::fill(io_map.SourceKmPerMy, 0.0f);
    const float perMy = static_cast<float>(1.0 / step_my);

    for (const uint32_t cell : atSea)
    {
        const uint32_t fan = cell >> shift;

        if (io_map.IsOpen[cell] != 0u)
        {
            io_map.SourceKmPerMy[cell] = perMy * io_map.FanLoadKm[fan] / io_map.FanSeaCells[fan];
        }
        else if (flood.Receiver[cell] == cell)
        {
            io_map.SourceKmPerMy[cell] = k_ClosedSea;
        }
    }
}

namespace
{
    uint32_t FanShift(const SphereMeshData& mesh) noexcept
    {
        return 2u * (mesh.Order - std::min(mesh.Order, k_FanOrder));
    }

    void FindFanNeighbours(const SphereMeshData& mesh, std::vector<int32_t>& out_nbrs)
    {
        const uint32_t shift = FanShift(mesh);
        const size_t nFans = static_cast<size_t>(mesh.CellCount) >> shift;
        std::vector<size_t> found(nFans, 0u);
        out_nbrs.resize(nFans * 4u);

        // a fan cell without a fourth neighbour is its own
        for (size_t fan = 0u; fan < nFans; ++fan)
        {
            std::ranges::fill(std::span{ out_nbrs }.subspan(fan * 4u, 4u), static_cast<int32_t>(fan));
        }

        // scalar, SIMD exception (a): once in a run
        for (size_t side = 0u; side < mesh.CellNbrs.size(); ++side)
        {
            const size_t fan = (side / 4u) >> shift;
            const int32_t next = static_cast<int32_t>(mesh.CellNbrs[side] >> shift);
            const std::span<int32_t> known = std::span{ out_nbrs }.subspan(fan * 4u, 4u);

            if (next != static_cast<int32_t>(fan) && found[fan] < 4u && !std::ranges::contains(known, next))
            {
                known[found[fan]] = next;
                ++found[fan];
            }
        }
    }

    void FindOceans(const SphereMeshData& mesh, const LandFlood& flood, SeaMudMap& io_map)
    {
        constexpr uint8_t k_Closed = 0u;
        constexpr uint8_t k_Open = 1u;
        constexpr uint8_t k_NotSeen = 2u;
        const size_t leastCells = static_cast<size_t>(k_ClosedSeaShare * static_cast<double>(mesh.CellCount));
        io_map.IsOpen.assign(static_cast<size_t>(mesh.CellCount), k_Closed);
        const std::span<const uint32_t> atSea = std::span{ flood.DownstreamFirst }.first(flood.FirstLand);

        for (const uint32_t cell : atSea)
        {
            io_map.IsOpen[cell] = (flood.Receiver[cell] == cell) ? k_NotSeen : k_Closed;
        }

        // scalar, SIMD exception (b): a walk from cell to cell
        for (const uint32_t first : atSea)
        {
            if (io_map.IsOpen[first] != k_NotSeen)
            {
                continue;
            }

            io_map.Sea.assign(1u, first);
            io_map.IsOpen[first] = k_Open;

            for (size_t next = 0u; next < io_map.Sea.size(); ++next)
            {
                for (const uint32_t side : std::span{ mesh.CellNbrs }.subspan(size_t{ io_map.Sea[next] } * 4u, 4u))
                {
                    if (io_map.IsOpen[side] == k_NotSeen)
                    {
                        io_map.IsOpen[side] = k_Open;
                        io_map.Sea.push_back(side);
                    }
                }
            }

            if (io_map.Sea.size() < leastCells)
            {
                for (const uint32_t cell : io_map.Sea)
                {
                    io_map.IsOpen[cell] = k_Closed;
                }
            }
        }
    }

    void RouteToSea(const LandFlood& flood, std::span<const uint32_t> receiver, std::span<const float> shed_km, SeaMudMap& io_map)
    {
        io_map.LoadKm.assign(shed_km.size(), 0.0);
        io_map.SourceKmPerMy.assign(shed_km.size(), 0.0f);

        // scalar, SIMD exception (b): each cell waits for the cells above it. A cell of the shelf leads on to the sea floor, which
        // drains to itself.
        for (size_t place = flood.DownstreamFirst.size(); place-- > 0u;)
        {
            const uint32_t cell = flood.DownstreamFirst[place];
            const uint32_t next = (place < flood.FirstLand) ? flood.Receiver[cell] : receiver[cell];
            const double load = io_map.LoadKm[cell] + (k_DenudeTrenchShare * static_cast<double>(shed_km[cell]));

            if (next == cell)
            {
                io_map.SourceKmPerMy[cell] = static_cast<float>(load);
            }
            else
            {
                io_map.LoadKm[next] += load;
            }
        }
    }

    void SpreadFans(const SphereMeshData& mesh, SeaMudMap& io_map)
    {
        const size_t nFans = io_map.FanLoadKm.size();
        const double fanCellKm = mesh.DxKm * static_cast<double>(1u << (FanShift(mesh) / 2u));
        const double sweeps = (k_MudFanKm * k_MudFanKm) / (2.0 * static_cast<double>(k_FanMix) * fanCellKm * fanCellKm);
        const int32_t sweepCount = static_cast<int32_t>(std::lround(sweeps));
        constexpr size_t k_Lanes = static_cast<size_t>(math::k_FloatLanes);
        const FloatBatch none = FloatBatch::Zero();
        const FloatBatch one = FloatBatch::Replicate(1.0f);
        const FloatBatch mix = FloatBatch::Replicate(k_FanMix);
        std::vector<float>& thickKm = io_map.FanNextKm;
        thickKm.resize(nFans);

        for (int32_t sweep = 0; sweep < sweepCount; ++sweep)
        {
            for (size_t first = 0u; first < nFans; first += k_Lanes)
            {
                const FloatBatch cells = FloatBatch::Load(&io_map.FanSeaCells[first]);
                (FloatBatch::Load(&io_map.FanLoadKm[first]) / cells.Max(one)).Store(&thickKm[first]);
            }

            for (size_t first = 0u; first < nFans; first += k_Lanes)
            {
                const FloatBatch cells = FloatBatch::Load(&io_map.FanSeaCells[first]);
                const FloatBatch thick = FloatBatch::Load(&thickKm[first]);
                const FourSides across = math::LoadInterleaved4<math::k_FloatLanes>(&io_map.FanNbrs[first * 4u]);
                FloatBatch gained = none;

                for (const IntBatch next : { across.First, across.Second, across.Third, across.Fourth })
                {
                    // the same number on both sides of a border, so no mud is made
                    const FloatBatch open = cells.Min(FloatBatch::Gather(io_map.FanSeaCells.data(), next));
                    gained = open.MultiplyAdd(FloatBatch::Gather(thickKm.data(), next) - thick, gained);
                }

                mix.MultiplyAdd(gained, FloatBatch::Load(&io_map.FanLoadKm[first])).Store(&io_map.FanLoadKm[first]);
            }
        }
    }
}

}
