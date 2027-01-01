#include "SphereRivers.hpp"
#include "SphereConstants.hpp"
#include "SphereFlood.hpp"
#include "SphereRain.hpp"
#include "SphereSurface.hpp"
#include "SphereTypes.hpp"
#include "math/Batch.hpp"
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
    // CellRing always holds 8 neighbours per cell.
    using RingFloatBatch = math::Batch<float, 8>;
    using RingIntBatch = math::Batch<int32_t, 8>;
    using RingFloatStored = math::StoredBatch<float, 8>;

    // Relief R above the river solves drop = R + sqrt(R) * rise_per_root_km: the river climbs more to cut faster.
    [[nodiscard]] double ReliefAboveRiver(double drop_km, double rise_per_root_km) noexcept;
    // Steepest way down over eight neighbours, as a river sees them. On a flat, or in a filled basin, the way that the flood came.
    void FindReceivers(const SphereMeshData& mesh,
                       double sea_level_km,
                       std::span<const float> low_share,
                       double wander,
                       const LandFlood& flood,
                       std::vector<uint32_t>& out_receiver);
    // From 1 - wander for high ground to 1 + wander for low ground. All neighbours of a cell see the same number, so
    // that their water meets there.
    [[nodiscard]] RingFloatBatch SeenSteepness(std::span<const float> low_share, RingIntBatch cells, double wander) noexcept;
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
        .Wander = k_RiverWander,
        .KmLowerPerKmRock = options.World.CrustBuoyancy,
        .StepMy = step_my,
    };
}

void SolveRivers(const SphereMeshData& mesh,
                 std::span<const float> elev_km,
                 double sea_level_km,
                 const LandFlood& flood,
                 const BasinMap& basins,
                 std::span<const float> low_share,
                 const RainField& rain,
                 const RiverLaw& law,
                 RiverMap& out_map)
{
    const size_t nCells = elev_km.size();
    FindReceivers(mesh, sea_level_km, low_share, law.Wander, flood, out_map.Receiver);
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
            out_map.AreaKm2[cell] += mesh.CellAreaKm2 * rain.At(cell);
        }

        if (!isClosed(cell))
        {
            out_map.AreaKm2[out_map.Receiver[cell]] += out_map.AreaKm2[cell];
        }
    }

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

        // no rain falls on the land that drains here, so there is no river
        if (out_map.AreaKm2[cell] <= 0.0)
        {
            out_map.RiverKm[cell] = heightKm;
            continue;
        }

        const uint32_t next = out_map.Receiver[cell];
        const std::span<const uint32_t> sides = std::span{ mesh.CellNbrs }.subspan(size_t{ cell } * 4u, 4u);
        const double reachKm = std::ranges::contains(sides, next) ? mesh.DxKm : std::numbers::sqrt2 * mesh.DxKm;
        const double base = out_map.RiverKm[next];
        const double drop = std::max(heightKm - base, 0.0);
        const double wearPerRelief = law.WearPerReliefMy * rain.At(cell);
        const double risePerSteepness = law.SteepnessKm * std::sqrt(wearPerRelief);
        const double relief = ReliefAboveRiver(drop, risePerSteepness * reachKm / std::sqrt(out_map.AreaKm2[cell]));
        out_map.RiverKm[cell] = base + drop - relief;
        double wear = wearPerRelief * relief;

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

    void FindReceivers(const SphereMeshData& mesh,
                       double sea_level_km,
                       std::span<const float> low_share,
                       double wander,
                       const LandFlood& flood,
                       std::vector<uint32_t>& out_receiver)
    {
        const RingFloatBatch seaLevel = RingFloatBatch::Replicate(static_cast<float>(sea_level_km));
        constexpr float k_Diagonal = static_cast<float>(1.0 / std::numbers::sqrt2);
        const RingFloatStored stored{ { 1.0f, k_Diagonal, 1.0f, k_Diagonal, 1.0f, k_Diagonal, 1.0f, k_Diagonal } };
        const RingFloatBatch perReach = RingFloatBatch::Load(stored);
        out_receiver = flood.Receiver;

        // in the order of the mesh, because neighbours are then close in memory
        for (uint32_t cell = 0u; cell < static_cast<uint32_t>(out_receiver.size()); ++cell)
        {
            if (flood.LevelKm[cell] == k_FloodAtSea || flood.LevelKm[cell] == k_FloodNotReached)
            {
                continue;
            }

            const RingIntBatch ring = RingIntBatch::Load(&mesh.CellRing[size_t{ cell } * 8u]);
            const RingFloatBatch around = RingFloatBatch::Gather(flood.LevelKm.data(), ring).Max(seaLevel);
            const RingFloatBatch drop = RingFloatBatch::Replicate(flood.LevelKm[cell]) - around;
            const RingFloatBatch slope = drop * perReach * SeenSteepness(low_share, ring, wander);
            const float steepest = slope.HorizontalMax();

            if (steepest > 0.0f)
            {
                const uint32_t lanes = slope.CompareEqual(RingFloatBatch::Replicate(steepest)).LaneBits();
                const size_t slot = static_cast<size_t>(std::countr_zero(lanes));
                out_receiver[cell] = static_cast<uint32_t>(mesh.CellRing[(size_t{ cell } * 8u) + slot]);
            }
        }
    }

    RingFloatBatch SeenSteepness(std::span<const float> low_share, RingIntBatch cells, double wander) noexcept
    {
        const RingFloatBatch low = RingFloatBatch::Gather(low_share.data(), cells);
        const RingFloatBatch one = RingFloatBatch::Replicate(1.0f);
        return one + ((low + low - one) * RingFloatBatch::Replicate(static_cast<float>(wander)));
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
