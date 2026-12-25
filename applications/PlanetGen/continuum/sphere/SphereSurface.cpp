#include "SphereSurface.hpp"
#include "SphereConstants.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <queue>
#include <utility>

namespace continuum::sphere
{

namespace
{
    using math::DoubleVector;

    // one pass over the cells serves this many bisections of the sea level
    constexpr int32_t k_BisectionsPerPass = 4;
    constexpr size_t k_Levels = size_t{ 1 } << k_BisectionsPerPass;
    constexpr size_t k_LevelGroups = k_Levels / 4u;
    using LevelLanes = std::array<math::Double4, k_LevelGroups>;

    double UnifiedElevationKm(float thickness_km,
                              float ocean_elev_km,
                              float ocean_state_y,
                              float flexure_km,
                              float dynamic_topo_km,
                              double crust_buoyancy) noexcept;
    // ComputeWaterVolumeForSeaLevel for k_Levels sea levels
    [[nodiscard]] LevelLanes WaterVolumes(std::span<const float> elev_km,
                                          double cell_area_km2,
                                          const LevelLanes& sea_levels_km) noexcept;
    // Floods from the cells at the sea level: every other cell gets the lowest level at which water leaves it.
    void RaiseWaterLevels(const SphereMeshData& mesh,
                          std::span<const double> elev,
                          double sea_level_km,
                          std::span<double> io_level);
}

void ComputeElevationField(std::span<const float> thickness,
                           std::span<const float> ocean_elev_km,
                           std::span<const float> ocean_state,
                           std::span<const float> flexure_km,
                           std::span<const float> dynamic_topo_km,
                           double crust_buoyancy,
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
        out_elev_km[i] = static_cast<float>(UnifiedElevationKm(thickness[i], oe, osY, fl, dt, crust_buoyancy));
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
    constexpr int32_t k_Bisections = 40;
    static_assert(k_Bisections % k_BisectionsPerPass == 0);
    double lo = -10.0;
    double hi = 10.0;

    for (int32_t it = 0; it < k_Bisections; it += k_BisectionsPerPass)
    {
        // The levels that the next bisections can ask for, as a binary tree: the halves of node k are 2k and 2k + 1.
        std::array<double, k_Levels> low{};
        std::array<double, k_Levels> high{};
        LevelLanes mids{};
        low[1] = lo;
        high[1] = hi;

        for (size_t node = 1u; node < k_Levels; ++node)
        {
            const double mid = 0.5 * (low[node] + high[node]);
            mids[node / 4u][node % 4u] = mid;

            if (node < k_Levels / 2u)
            {
                low[2u * node] = low[node];
                high[2u * node] = mid;
                low[(2u * node) + 1u] = mid;
                high[(2u * node) + 1u] = high[node];
            }
        }

        const LevelLanes volumes = WaterVolumes(elev_km, cell_area_km2, mids);

        for (size_t node = 1u; node < k_Levels;)
        {
            const double mid = mids[node / 4u][node % 4u];
            const bool isBelow = volumes[node / 4u][node % 4u] < target_water_vol;
            lo = isBelow ? mid : lo;
            hi = isBelow ? hi : mid;
            node = (2u * node) + (isBelow ? 1u : 0u);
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

    std::vector<double> level(nCells, std::numeric_limits<double>::infinity());

    for (size_t i = 0u; i < nCells; ++i)
    {
        if (static_cast<double>(thickness[i]) <= k_SeaBasinThickKm && elev[i] < sea_level_km)
        {
            level[i] = sea_level_km;
        }
    }

    RaiseWaterLevels(mesh, elev, sea_level_km, level);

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
                              float dynamic_topo_km,
                              double crust_buoyancy) noexcept
    {
        constexpr double k_OceanBlendKm = 20.0;
        const double tVal = static_cast<double>(thickness_km);
        const double u = std::clamp(tVal / k_OceanBlendKm, 0.0, 1.0);
        const double blend = u * u * (3.0 - (2.0 * u));
        const double airy = (tVal - k_T0Km) * crust_buoyancy;
        const double seamount = static_cast<double>(ocean_elev_km) + (tVal * crust_buoyancy);
        const double trenchKm = (tVal <= k_OceanBlendKm) ? static_cast<double>(ocean_state_y) : 0.0;
        return seamount + ((airy - seamount) * blend) - trenchKm
            + static_cast<double>(flexure_km) + static_cast<double>(dynamic_topo_km);
    }

    LevelLanes WaterVolumes(std::span<const float> elev_km, double cell_area_km2, const LevelLanes& sea_levels_km) noexcept
    {
        const DoubleVector zero = DoubleVector::Zero();
        std::array<DoubleVector, k_LevelGroups> levels{};
        std::array<DoubleVector, k_LevelGroups> sums{};

        for (size_t group = 0u; group < k_LevelGroups; ++group)
        {
            levels[group] = DoubleVector::Load(sea_levels_km[group]);
            sums[group] = zero;
        }

        // one level per lane: each sum keeps the cell order, and with it the bits of ComputeWaterVolumeForSeaLevel
        for (const float elevVal : elev_km)
        {
            const DoubleVector elev = DoubleVector::Replicate(static_cast<double>(elevVal));

            for (size_t group = 0u; group < k_LevelGroups; ++group)
            {
                sums[group] = sums[group] + (levels[group] - elev).Max(zero);
            }
        }

        LevelLanes volumes{};

        for (size_t group = 0u; group < k_LevelGroups; ++group)
        {
            (sums[group] * DoubleVector::Replicate(cell_area_km2)).Store(volumes[group]);
        }

        return volumes;
    }

    void RaiseWaterLevels(const SphereMeshData& mesh,
                          std::span<const double> elev,
                          double sea_level_km,
                          std::span<double> io_level)
    {
        using QueueEntry = std::pair<double, uint32_t>;
        std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<>> frontier;
        // Cells that take the level of their neighbour need no order, so only the cells that rise go through the queue.
        std::vector<uint32_t> flat;
        const auto spread = [&](size_t cell)
        {
            const double lvl = io_level[cell];

            for (size_t k = 0u; k < 4u; ++k)
            {
                const uint32_t nb = mesh.CellNbrs[(cell * 4u) + k];
                const double next = std::max(elev[nb], lvl);

                if (next < io_level[nb])
                {
                    io_level[nb] = next;

                    if (next == lvl)
                    {
                        flat.push_back(nb);
                    }
                    else
                    {
                        frontier.emplace(next, nb);
                    }
                }
            }
        };

        const auto spreadFlat = [&]()
        {
            while (!flat.empty())
            {
                const uint32_t cell = flat.back();
                flat.pop_back();
                spread(cell);
            }
        };

        // the seeds, and the cells that joined them in this loop (a second visit changes nothing)
        for (size_t i = 0u; i < io_level.size(); ++i)
        {
            if (io_level[i] <= sea_level_km)
            {
                spread(i);
            }
        }

        spreadFlat();

        while (!frontier.empty())
        {
            const auto [lvl, cell] = frontier.top();
            frontier.pop();

            if (lvl > io_level[cell])
            {
                continue;
            }

            spread(cell);
            spreadFlat();
        }
    }
}

}
