#include "SphereRivers.hpp"
#include "SphereConstants.hpp"
#include "SphereFlood.hpp"
#include "SphereSurface.hpp"
#include "SphereTypes.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace continuum::sphere
{

namespace
{
    // Relief R above the river solves drop = R + sqrt(R) * rise_per_root_km: the river climbs more to cut faster.
    [[nodiscard]] double ReliefAboveRiver(double drop_km, double rise_per_root_km) noexcept;
}

RiverLaw MakeRiverLaw(double river_wear, double least_closed_depth_km, double gravity_in_earths) noexcept
{
    return RiverLaw
    {
        .WearPerReliefMy = river_wear * k_WearPerReliefMy * gravity_in_earths,
        .SteepnessKm = k_RiverSteepnessKm / gravity_in_earths,
        .LeastClosedDepthKm = least_closed_depth_km,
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
    out_map.AreaKm2.assign(nCells, 0.0);
    out_map.RiverKm.assign(nCells, 0.0);
    out_map.WearKmPerMy.assign(nCells, 0.0f);

    const auto isClosed = [&](uint32_t cell)
    {
        const double deepest = static_cast<double>(basins.DeepestKm[cell]);
        return deepest > 0.0 && deepest >= law.LeastClosedDepthKm;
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
            out_map.AreaKm2[flood.Receiver[cell]] += out_map.AreaKm2[cell];
        }
    }

    const double risePerSteepness = law.SteepnessKm * mesh.DxKm * std::sqrt(law.WearPerReliefMy);

    for (size_t i = flood.FirstLand; i < flood.DownstreamFirst.size(); ++i)
    {
        const uint32_t cell = flood.DownstreamFirst[i];

        if (isClosed(cell))
        {
            const double floorKm = static_cast<double>(flood.LevelKm[cell]) - static_cast<double>(basins.DeepestKm[cell]);
            out_map.RiverKm[cell] = floorKm - sea_level_km;
            continue;
        }

        const double heightKm = static_cast<double>(elev_km[cell]) - sea_level_km;

        if (heightKm <= 0.0)
        {
            continue;
        }

        const double base = out_map.RiverKm[flood.Receiver[cell]];
        const double drop = std::max(heightKm - base, 0.0);
        const double relief = ReliefAboveRiver(drop, risePerSteepness / std::sqrt(out_map.AreaKm2[cell]));
        out_map.RiverKm[cell] = base + drop - relief;
        out_map.WearKmPerMy[cell] = static_cast<float>(law.WearPerReliefMy * relief);
    }
}

namespace
{
    double ReliefAboveRiver(double drop_km, double rise_per_root_km) noexcept
    {
        const double root = 0.5 * (std::sqrt((rise_per_root_km * rise_per_root_km) + (4.0 * drop_km)) - rise_per_root_km);
        return root * root;
    }
}

}
