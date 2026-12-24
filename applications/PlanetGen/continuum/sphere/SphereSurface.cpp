#include "SphereSurface.hpp"
#include "SphereConstants.hpp"
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <queue>
#include <utility>

namespace continuum::sphere
{

namespace
{
    double UnifiedElevationKm(float thickness_km,
                              float ocean_elev_km,
                              float ocean_state_y,
                              float flexure_km,
                              float dynamic_topo_km) noexcept;
}

void ComputeElevationField(std::span<const float> thickness,
                           std::span<const float> ocean_elev_km,
                           std::span<const float> ocean_state,
                           std::span<const float> flexure_km,
                           std::span<const float> dynamic_topo_km,
                           std::vector<float>& out_elev_km)
{
    const size_t nCells = thickness.size();
    out_elev_km.resize(nCells);

    for (size_t i = 0u; i < nCells; ++i)
    {
        const float oe = (i < ocean_elev_km.size()) ? ocean_elev_km[i] : static_cast<float>(k_OceanFloorKm);
        const float osY = (((i * 2u) + 1u) < ocean_state.size()) ? ocean_state[(i * 2u) + 1u] : 0.0f;
        const float fl = (i < flexure_km.size()) ? flexure_km[i] : 0.0f;
        const float dt = (i < dynamic_topo_km.size()) ? dynamic_topo_km[i] : 0.0f;
        out_elev_km[i] = static_cast<float>(UnifiedElevationKm(thickness[i], oe, osY, fl, dt));
    }
}

ShelfStats MeasureShelf(std::span<const float> thickness,
                        std::span<const float> elev_km,
                        std::span<const uint8_t> connected_ocean,
                        const SphereMeshData& mesh,
                        double sea_level_km,
                        double time_my,
                        double max_cfl)
{
    std::vector<uint8_t> isLand(thickness.size(), 0u);
    int64_t landCells = 0;
    int64_t crustCells = 0;
    int64_t shelfCells = 0;
    int64_t filmCells = 0;
    int32_t enclosedBasinCells = 0;
    double landThickSum = 0.0;
    const float ruptureKm = static_cast<float>(k_T0Km / k_RuptureStretchFactor);

    for (size_t i = 0; i < thickness.size(); ++i)
    {
        const float tVal = thickness[i];
        const double elev = static_cast<double>(elev_km[i]);
        const bool crust = tVal > static_cast<float>(k_EpsKm);
        const bool oceanCell = (i < connected_ocean.size())
            ? (connected_ocean[i] != 0u)
            : (elev < sea_level_km);

        if (!oceanCell)
        {
            isLand[i] = 1u;
            ++landCells;
            landThickSum += static_cast<double>(tVal);

            if (elev < sea_level_km)
            {
                ++enclosedBasinCells;
            }
        }
        else if (crust && elev > k_OceanFloorKm)
        {
            ++shelfCells;
        }

        if (crust)
        {
            ++crustCells;

            if (tVal < ruptureKm)
            {
                ++filmCells;
            }
        }
    }

    double coastKm = 0.0;

    for (int32_t e = 0; e < mesh.EdgeCount; ++e)
    {
        const size_t eBase = static_cast<size_t>(e);
        const uint32_t a = mesh.EdgeCells[(eBase * 2u) + 0u];
        const uint32_t b = mesh.EdgeCells[(eBase * 2u) + 1u];

        if (isLand[a] != isLand[b])
        {
            coastKm += static_cast<double>(mesh.EdgeNormalLen[(eBase * 4u) + 3u]);
        }
    }

    const double cellCount = static_cast<double>(thickness.size());
    const double shelfAreaKm2 = static_cast<double>(shelfCells) * mesh.CellAreaKm2;

    ShelfStats stats{};
    stats.TimeMy = time_my;
    stats.LandFrac = static_cast<double>(landCells) / cellCount;
    stats.CrustFrac = static_cast<double>(crustCells) / cellCount;
    stats.ShelfFrac = static_cast<double>(shelfCells) / cellCount;
    stats.ShelfOfCrustFrac =
        (crustCells > 0) ? static_cast<double>(shelfCells) / static_cast<double>(crustCells) : 0.0;
    stats.CoastKm = coastKm;
    stats.MeanShelfWidthKm = (coastKm > 0.0) ? shelfAreaKm2 / coastKm : 0.0;
    stats.MeanLandThickKm = (landCells > 0) ? (landThickSum / static_cast<double>(landCells)) : 0.0;
    stats.FilmFrac = static_cast<double>(filmCells) / cellCount;
    stats.MaxCfl = max_cfl;
    stats.EnclosedBasinCells = enclosedBasinCells;
    return stats;
}

double ComputeWaterVolumeForSeaLevel(std::span<const float> elev_km,
                                     double cell_area_km2,
                                     double sea_level_km) noexcept
{
    double vol = 0.0;

    for (const float elevVal : elev_km)
    {
        const double elev = static_cast<double>(elevVal);

        if (sea_level_km > elev)
        {
            vol += (sea_level_km - elev);
        }
    }

    return vol * cell_area_km2;
}

int64_t CountBasinCells(std::span<const float> thickness) noexcept
{
    int64_t count = 0;

    for (const float tVal : thickness)
    {
        if (static_cast<double>(tVal) <= k_SeaBasinThickKm)
        {
            ++count;
        }
    }

    return count;
}

double SolveSeaLevelForWaterVolume(std::span<const float> elev_km,
                                   double cell_area_km2,
                                   double target_water_vol) noexcept
{
    double lo = -10.0;
    double hi = 10.0;

    for (int32_t it = 0; it < 40; ++it)
    {
        const double mid = 0.5 * (lo + hi);
        const double vol = ComputeWaterVolumeForSeaLevel(elev_km, cell_area_km2, mid);

        if (vol < target_water_vol)
        {
            lo = mid;
        }
        else
        {
            hi = mid;
        }
    }

    return 0.5 * (lo + hi);
}

DepressionStats SolveDepressions(const SphereMeshData& mesh,
                     std::span<const float> thickness,
                     std::span<const float> elev_km,
                     double sea_level_km,
                     double min_depth_km,
                     double fill_fraction,
                     std::vector<float>& out_depth_km,
                     std::vector<float>& out_basin_target)
{
    const size_t nCells = thickness.size();
    std::vector<double> elev(nCells, 0.0);

    for (size_t i = 0u; i < nCells; ++i)
    {
        elev[i] = static_cast<double>(elev_km[i]);
    }

    using QueueEntry = std::pair<double, uint32_t>;
    std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<>> frontier;
    std::vector<double> level(nCells, std::numeric_limits<double>::infinity());

    for (size_t i = 0u; i < nCells; ++i)
    {
        if (static_cast<double>(thickness[i]) <= k_SeaBasinThickKm && elev[i] < sea_level_km)
        {
            level[i] = sea_level_km;
            frontier.emplace(sea_level_km, static_cast<uint32_t>(i));
        }
    }

    while (!frontier.empty())
    {
        const auto [lvl, cell] = frontier.top();
        frontier.pop();

        if (lvl > level[cell])
        {
            continue;
        }

        for (uint32_t k = 0u; k < 4u; ++k)
        {
            const uint32_t nb = mesh.CellNbrs[(size_t{ cell } * 4u) + k];
            const double next = std::max(elev[nb], lvl);

            if (next < level[nb])
            {
                level[nb] = next;
                frontier.emplace(next, nb);
            }
        }
    }

    out_depth_km.assign(nCells, 0.0f);
    out_basin_target.assign(nCells, k_NoBasinTargetKm);
    DepressionStats stats{ .Count = 0, .CellFrac = 0.0, .MaxDepthKm = 0.0,
                     .HighestSurfaceKm = -std::numeric_limits<double>::infinity(),
                     .LowestSurfaceKm = std::numeric_limits<double>::infinity() };
    int64_t depressionCells = 0;

    for (size_t i = 0u; i < nCells; ++i)
    {
        // A level at the sea is the ocean itself (or land); with no seed at all the level stays infinite.
        const bool reachedAtSea = level[i] <= sea_level_km + 1e-9;
        const double surface = level[i];
        const double depth = surface - elev[i];

        if (!reachedAtSea && std::isfinite(level[i]) && depth > min_depth_km)
        {
            out_depth_km[i] = static_cast<float>(depth);
            ++depressionCells;
            stats.MaxDepthKm = std::max(stats.MaxDepthKm, depth);
            stats.HighestSurfaceKm = std::max(stats.HighestSurfaceKm, surface - sea_level_km);
            stats.LowestSurfaceKm = std::min(stats.LowestSurfaceKm, surface - sea_level_km);
        }
    }

    // Count depressions: connected groups of cells
    std::vector<uint8_t> seen(nCells, 0u);
    std::vector<uint32_t> stack;
    std::vector<uint32_t> members;

    for (size_t i = 0u; i < nCells; ++i)
    {
        if (out_depth_km[i] <= 0.0f || seen[i] != 0u)
        {
            continue;
        }

        ++stats.Count;
        seen[i] = 1u;
        stack.push_back(static_cast<uint32_t>(i));
        members.clear();
        float basinMaxDepth = 0.0f;

        while (!stack.empty())
        {
            const uint32_t cell = stack.back();
            stack.pop_back();
            members.push_back(cell);
            basinMaxDepth = std::max(basinMaxDepth, out_depth_km[cell]);

            for (uint32_t k = 0u; k < 4u; ++k)
            {
                const uint32_t nb = mesh.CellNbrs[(size_t{ cell } * 4u) + k];

                if (out_depth_km[nb] > 0.0f && seen[nb] == 0u)
                {
                    seen[nb] = 1u;
                    stack.push_back(nb);
                }
            }
        }

        // Fill target: a flat floor fill_fraction of the basin's depth up from its deepest point, so the
        // basin keeps (1 - fill_fraction) of its depth. In the unified height measure above sea (Ocean.slang,
        // DenudeHeight).
        for (const uint32_t cell : members)
        {
            const double fillLevel =
                level[cell] - ((1.0 - fill_fraction) * static_cast<double>(basinMaxDepth));
            out_basin_target[cell] = static_cast<float>(fillLevel - sea_level_km);
        }
    }

    stats.CellFrac = static_cast<double>(depressionCells) / static_cast<double>(std::max<size_t>(nCells, 1u));

    if (depressionCells == 0)
    {
        stats.HighestSurfaceKm = 0.0;
        stats.LowestSurfaceKm = 0.0;
    }

    return stats;
}

namespace
{
    double UnifiedElevationKm(float thickness_km,
                              float ocean_elev_km,
                              float ocean_state_y,
                              float flexure_km,
                              float dynamic_topo_km) noexcept
    {
        constexpr double k_OceanBlendKm = 20.0;
        const double tVal = static_cast<double>(thickness_km);
        const double u = std::clamp(tVal / k_OceanBlendKm, 0.0, 1.0);
        const double blend = u * u * (3.0 - (2.0 * u));
        const double airy = (tVal - k_T0Km) * k_ElevPerT;
        const double seamount = static_cast<double>(ocean_elev_km) + (tVal * k_ElevPerT);
        const double trenchKm = (tVal <= k_OceanBlendKm) ? static_cast<double>(ocean_state_y) : 0.0;
        return seamount + ((airy - seamount) * blend) - trenchKm
            + static_cast<double>(flexure_km) + static_cast<double>(dynamic_topo_km);
    }
}

}
