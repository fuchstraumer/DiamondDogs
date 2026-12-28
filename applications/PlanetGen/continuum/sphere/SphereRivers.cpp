#include "SphereRivers.hpp"
#include "SphereConstants.hpp"
#include "SphereFlood.hpp"
#include "SphereSurface.hpp"
#include "SphereTypes.hpp"
#include "math/MathWide.hpp"
#include "PlanetConstants.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

namespace continuum::sphere
{

namespace
{
    // Relief R above the river solves drop = R + sqrt(R) * rise_per_root_km: the river climbs more to cut faster.
    [[nodiscard]] double ReliefAboveRiver(double drop_km, double rise_per_root_km) noexcept;
    // Way down over eight neighbours. On a flat, or in a filled basin, the way that the flood came.
    void FindReceivers(const SphereMeshData& mesh, double sea_level_km, const LandFlood& flood, std::vector<uint32_t>& out_receiver);
    // Between the steepest way and the way next to it, so that many cells together follow the slope. With only the
    // steepest way, every cell of an even slope picks the same one, and valleys run straight along the grid.
    [[nodiscard]] size_t PickWay(const SphereMeshData& mesh, const math::Float32x8& drops_km, size_t steepest_slot, uint32_t cell) noexcept;
    // A fixed number in [0, 1) for each cell, so that a river does not move from one update to the next
    [[nodiscard]] float NumberOfCell(uint32_t cell) noexcept;
    // Rock per My that the river takes from its own cell: its cut, times the share of the cell that is valley.
    [[nodiscard]] double ValleyCutKmPerMy(double drop_km, double reach_km, double area_km2, double cell_km, const RiverLaw& law) noexcept;
}

bool HasRivers(const RunOptions& options) noexcept
{
    return options.RiverWear > 0.0 || options.RiverValleys > 0.0;
}

RiverLaw MakeRiverLaw(const RunOptions& options, double step_my) noexcept
{
    const double gravityInEarths = planet::GravityInEarths(options.World);
    return RiverLaw
    {
        .WearPerReliefMy = options.RiverWear * k_WearPerReliefMy * gravityInEarths,
        .SteepnessKm = k_RiverSteepnessKm / gravityInEarths,
        .LeastClosedDepthKm = options.RiverClosedDepthKm,
        .ValleyWidthKm = options.RiverValleys * k_ValleyWidthKm,
        .KmLowerPerKmRock = options.World.CrustBuoyancy,
        .StepMy = step_my,
    };
}

void SolveRivers(const SphereMeshData& mesh,
                 std::span<const float> elev_km,
                 double sea_level_km,
                 const LandFlood& flood,
                 const BasinMap& basins,
                 const RiverLaw& law,
                 RiverMap& out_map)
{
    const size_t nCells = elev_km.size();
    FindReceivers(mesh, sea_level_km, flood, out_map.Receiver);
    out_map.AreaKm2.assign(nCells, 0.0);
    out_map.GroundKm.assign(nCells, 0.0);
    out_map.RiverKm.assign(nCells, 0.0);
    out_map.WearKmPerMy.assign(nCells, 0.0f);

    const auto isClosed = [&](uint32_t cell)
    {
        const double deepest = static_cast<double>(basins.DeepestKm[cell]);
        return law.LeastClosedDepthKm > 0.0 && deepest >= law.LeastClosedDepthKm;
    };

    // scalar, SIMD exception (b): each cell needs the result of the cell it drains to, or of all cells that drain to it
    for (size_t i = flood.DownstreamFirst.size(); i-- > flood.FirstLand;)
    {
        const uint32_t cell = flood.DownstreamFirst[i];

        if (static_cast<double>(elev_km[cell]) > sea_level_km)
        {
            out_map.AreaKm2[cell] += mesh.CellAreaKm2;
        }

        if (!isClosed(cell))
        {
            out_map.AreaKm2[out_map.Receiver[cell]] += out_map.AreaKm2[cell];
        }
    }

    const double risePerSteepness = law.SteepnessKm * std::sqrt(law.WearPerReliefMy);
    const double lowerPerRate = law.KmLowerPerKmRock * law.StepMy;

    for (size_t i = flood.FirstLand; i < flood.DownstreamFirst.size(); ++i)
    {
        const uint32_t cell = flood.DownstreamFirst[i];

        if (isClosed(cell))
        {
            const double floorKm = static_cast<double>(flood.LevelKm[cell]) - static_cast<double>(basins.DeepestKm[cell]);
            out_map.RiverKm[cell] = floorKm - sea_level_km;
            out_map.GroundKm[cell] = floorKm - sea_level_km;
            continue;
        }

        const double heightKm = static_cast<double>(elev_km[cell]) - sea_level_km;
        const bool isUnderWater = basins.DepthKm[cell] > 0.0f;
        out_map.GroundKm[cell] = isUnderWater ? static_cast<double>(flood.LevelKm[cell]) - sea_level_km : heightKm;

        if (heightKm <= 0.0)
        {
            continue;
        }

        const uint32_t next = out_map.Receiver[cell];
        const std::span<const uint32_t> sides = std::span{ mesh.CellNbrs }.subspan(size_t{ cell } * 4u, 4u);
        const double reachKm = std::ranges::contains(sides, next) ? mesh.DxKm : std::numbers::sqrt2 * mesh.DxKm;
        const double base = out_map.RiverKm[next];
        const double drop = std::max(heightKm - base, 0.0);
        const double relief = ReliefAboveRiver(drop, risePerSteepness * reachKm / std::sqrt(out_map.AreaKm2[cell]));
        out_map.RiverKm[cell] = base + drop - relief;
        double wear = law.WearPerReliefMy * relief;

        // nothing wears in a basin (Ocean.slang, WearStepCS)
        if (!isUnderWater)
        {
            const double valleyDropKm = heightKm - (lowerPerRate * wear) - out_map.GroundKm[next];
            wear += ValleyCutKmPerMy(valleyDropKm, reachKm, out_map.AreaKm2[cell], mesh.DxKm, law);
            out_map.GroundKm[cell] = heightKm - (lowerPerRate * wear);
        }

        out_map.WearKmPerMy[cell] = static_cast<float>(wear);
    }
}

namespace
{
    double ReliefAboveRiver(double drop_km, double rise_per_root_km) noexcept
    {
        const double root = 0.5 * (std::sqrt((rise_per_root_km * rise_per_root_km) + (4.0 * drop_km)) - rise_per_root_km);
        return root * root;
    }

    void FindReceivers(const SphereMeshData& mesh, double sea_level_km, const LandFlood& flood, std::vector<uint32_t>& out_receiver)
    {
        const math::FloatVector8 seaLevel = math::FloatVector8::Replicate(static_cast<float>(sea_level_km));
        constexpr float k_Diagonal = static_cast<float>(1.0 / std::numbers::sqrt2);
        const math::Float32x8 stored{ { 1.0f, k_Diagonal, 1.0f, k_Diagonal, 1.0f, k_Diagonal, 1.0f, k_Diagonal } };
        const math::FloatVector8 perReach = math::FloatVector8::Load(stored);
        out_receiver = flood.Receiver;

        for (size_t i = flood.FirstLand; i < flood.DownstreamFirst.size(); ++i)
        {
            const uint32_t cell = flood.DownstreamFirst[i];
            const math::IntVector8 ring = math::IntVector8::Load(&mesh.CellRing[size_t{ cell } * 8u]);
            const math::FloatVector8 around = math::FloatVector8::Gather(flood.LevelKm.data(), ring).Max(seaLevel);
            const math::FloatVector8 drop = math::FloatVector8::Replicate(flood.LevelKm[cell]) - around;
            const math::FloatVector8 slope = drop * perReach;
            const float steepest = slope.HorizontalMax();

            if (steepest > 0.0f)
            {
                const uint32_t lanes = slope.CompareEqual(math::FloatVector8::Replicate(steepest)).LaneBits();
                math::Float32x8 dropsKm{};
                drop.Store(dropsKm);
                const size_t slot = PickWay(mesh, dropsKm, static_cast<size_t>(std::countr_zero(lanes)), cell);
                out_receiver[cell] = static_cast<uint32_t>(mesh.CellRing[(size_t{ cell } * 8u) + slot]);
            }
        }
    }

    size_t PickWay(const SphereMeshData& mesh, const math::Float32x8& drops_km, size_t steepest_slot, uint32_t cell) noexcept
    {
        const auto stepTo = [&](size_t slot)
        {
            const size_t around = static_cast<size_t>(mesh.CellRing[(size_t{ cell } * 8u) + slot]);
            return mesh.CellDirs[around] - mesh.CellDirs[cell];
        };

        const math::Double3 steepestStep = stepTo(steepest_slot);
        const double steepestDrop = static_cast<double>(drops_km[steepest_slot]);

        for (const size_t turn : { size_t{ 1u }, size_t{ 7u } })
        {
            const size_t beside = (steepest_slot + turn) % 8u;
            const double besideDrop = static_cast<double>(drops_km[beside]);
            const math::Double3 besideStep = stepTo(beside);
            // The slope as a sum of both steps, whose shares are the odds. The cells are skewed, so the steps are too.
            const double both = steepestStep.Dot(besideStep);
            const double steepestPart = (besideStep.Dot(besideStep) * steepestDrop) - (both * besideDrop);
            const double besidePart = (steepestStep.Dot(steepestStep) * besideDrop) - (both * steepestDrop);

            if (besideDrop > 0.0 && besidePart > 0.0)
            {
                const double odds = besidePart / (besidePart + std::max(steepestPart, 0.0));
                return (static_cast<double>(NumberOfCell(cell)) < odds) ? beside : steepest_slot;
            }
        }

        return steepest_slot;
    }

    float NumberOfCell(uint32_t cell) noexcept
    {
        uint32_t bits = (cell ^ (cell >> 16u)) * 0x45d9f3bu;
        bits = (bits ^ (bits >> 16u)) * 0x45d9f3bu;
        bits ^= bits >> 16u;
        return static_cast<float>(bits >> 8u) * 0x1.0p-24f;
    }

    double ValleyCutKmPerMy(double drop_km, double reach_km, double area_km2, double cell_km, const RiverLaw& law) noexcept
    {
        if (drop_km <= 0.0 || law.ValleyWidthKm <= 0.0)
        {
            return 0.0;
        }

        const double widthKm = law.ValleyWidthKm * std::sqrt(area_km2 / k_ValleyAreaKm2);
        const double valleyShare = std::min(widthKm / cell_km, 1.0);
        const double reachSteepness = law.SteepnessKm * reach_km;
        const double cutPerDropSq = valleyShare * area_km2 / (reachSteepness * reachSteepness);
        // implicit in the drop, so that a river never cuts below the cell it flows to
        const double lowerPerDropSq = law.KmLowerPerKmRock * law.StepMy * cutPerDropSq;
        const double newDropKm = 2.0 * drop_km / (1.0 + std::sqrt(1.0 + (4.0 * lowerPerDropSq * drop_km)));
        return cutPerDropSq * newDropKm * newDropKm;
    }
}

}
