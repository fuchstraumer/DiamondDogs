#include "SphereSurface.hpp"
#include "SphereConstants.hpp"
#include "SphereFlood.hpp"
#include "SphereTypes.hpp"
#include "math/BatchDouble.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace continuum::sphere
{

namespace
{
    using math::DoubleVector;
    using DoubleBatch = math::Batch<double, 4>;

    // one pass over the cells serves this many bisections of the sea level
    constexpr int32_t k_BisectionsPerPass = 4;
    constexpr size_t k_Levels = size_t{ 1 } << k_BisectionsPerPass;
    constexpr size_t k_LevelGroups = k_Levels / 4u;
    using LevelLanes = std::array<math::Double4, k_LevelGroups>;

    [[nodiscard]] DoubleBatch UnifiedElevationKm(DoubleBatch thickness_km,
                                                 DoubleBatch ocean_elev_km,
                                                 DoubleBatch trench_km,
                                                 DoubleBatch flexure_km,
                                                 DoubleBatch dynamic_topo_km,
                                                 DoubleBatch crust_buoyancy) noexcept;
    // The water that the surface holds below each of k_Levels sea levels
    [[nodiscard]] LevelLanes WaterVolumes(std::span<const float> elev_km,
                                          double cell_area_km2,
                                          const LevelLanes& sea_levels_km) noexcept;
    // Finds the depth of every cell under the rim of its basin, and lists the cells of all basins.
    void MeasureBasinDepths(std::span<const float> elev_km,
                            double sea_level_km,
                            double min_depth_km,
                            const LandFlood& flood,
                            std::vector<float>& out_depth_km,
                            std::vector<uint32_t>& out_cells);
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
    const DoubleBatch zero = DoubleBatch::Zero();
    const DoubleBatch seafloor = DoubleBatch::Replicate(static_cast<double>(static_cast<float>(k_OceanFloorKm)));
    const DoubleBatch buoyancy = DoubleBatch::Replicate(crust_buoyancy);
    const DoubleBatch::Index everySecond = DoubleBatch::Index::Ramp(0).ShiftLeft(1);
    const auto loadOr = [](std::span<const float> field, size_t first, DoubleBatch when_empty)
    {
        return field.empty() ? when_empty : DoubleBatch::LoadFloat(&field[first]);
    };

    // a HEALPix sphere has a multiple of 4 cells
    for (size_t i = 0u; i < nCells; i += 4u)
    {
        const DoubleBatch trench = ocean_state.empty()
            ? zero
            : DoubleBatch::GatherFloat(&ocean_state[(i * 2u) + 1u], everySecond);
        const DoubleBatch elev = UnifiedElevationKm(DoubleBatch::LoadFloat(&thickness[i]),
                                                    loadOr(ocean_elev_km, i, seafloor),
                                                    trench,
                                                    loadOr(flexure_km, i, zero),
                                                    loadOr(dynamic_topo_km, i, zero),
                                                    buoyancy);
        elev.StoreFloat(&out_elev_km[i]);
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

double SolveSeaLevelForWaterVolume(std::span<const float> elev_km,
                                   double cell_area_km2,
                                   double target_water_vol) noexcept
{
    constexpr int32_t k_Bisections = 40;
    static_assert(k_Bisections % k_BisectionsPerPass == 0);
    // over the highest point, the sea covers everything and rises by volume over area
    const auto [lowest, highest] = std::ranges::minmax(elev_km);
    const double sphereAreaKm2 = cell_area_km2 * static_cast<double>(elev_km.size());
    double lo = static_cast<double>(lowest);
    double hi = static_cast<double>(highest) + (target_water_vol / sphereAreaKm2);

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
                                 std::span<const float> elev_km,
                                 double sea_level_km,
                                 double min_depth_km,
                                 double fill_fraction,
                                 const LandFlood& flood,
                                 BasinMap& out_basins)
{
    const size_t nCells = elev_km.size();
    std::vector<uint32_t> basinCells;
    MeasureBasinDepths(elev_km, sea_level_km, min_depth_km, flood, out_basins.DepthKm, basinCells);
    out_basins.FillTargetKm.assign(nCells, k_NoBasinTargetKm);
    out_basins.DeepestKm.assign(nCells, 0.0f);
    DepressionStats stats
    {
        .Count = 0,
        .CellFrac = static_cast<double>(basinCells.size()) / static_cast<double>(std::max<size_t>(nCells, 1u)),
        .MaxDepthKm = 0.0,
        .HighestSurfaceKm = 0.0,
        .LowestSurfaceKm = 0.0,
    };
    std::vector<uint32_t> members;
    const size_t slotStep = static_cast<size_t>(flood.Ways);

    // Each connected group of cells is one basin, and it has one water level.
    for (const uint32_t first : basinCells)
    {
        if (out_basins.DeepestKm[first] > 0.0f)
        {
            continue;
        }

        members.clear();
        members.push_back(first);
        out_basins.DeepestKm[first] = out_basins.DepthKm[first];
        float deepest = 0.0f;

        for (size_t m = 0u; m < members.size(); ++m)
        {
            const uint32_t cell = members[m];
            deepest = std::max(deepest, out_basins.DepthKm[cell]);

            for (size_t slot = 0u; slot < 8u; slot += slotStep)
            {
                const uint32_t nb = static_cast<uint32_t>(mesh.CellRing[(size_t{ cell } * 8u) + slot]);

                if (out_basins.DepthKm[nb] > 0.0f && out_basins.DeepestKm[nb] <= 0.0f)
                {
                    out_basins.DeepestKm[nb] = out_basins.DepthKm[nb];
                    members.push_back(nb);
                }
            }
        }

        // Fill target: a flat floor fill_fraction of the basin's depth up from its deepest point, so the
        // basin keeps (1 - fill_fraction) of its depth. In the unified height measure above sea (Ocean.slang,
        // DenudeHeight).
        const double surface = static_cast<double>(flood.LevelKm[first]);
        const double fillLevel = surface - ((1.0 - fill_fraction) * static_cast<double>(deepest));

        for (const uint32_t cell : members)
        {
            out_basins.FillTargetKm[cell] = static_cast<float>(fillLevel - sea_level_km);
            out_basins.DeepestKm[cell] = deepest;
        }

        const double surfaceAboveSea = surface - sea_level_km;
        stats.HighestSurfaceKm = (stats.Count == 0) ? surfaceAboveSea : std::max(stats.HighestSurfaceKm, surfaceAboveSea);
        stats.LowestSurfaceKm = (stats.Count == 0) ? surfaceAboveSea : std::min(stats.LowestSurfaceKm, surfaceAboveSea);
        stats.MaxDepthKm = std::max(stats.MaxDepthKm, static_cast<double>(deepest));
        ++stats.Count;
    }

    return stats;
}

namespace
{
    DoubleBatch UnifiedElevationKm(DoubleBatch thickness_km,
                                   DoubleBatch ocean_elev_km,
                                   DoubleBatch trench_km,
                                   DoubleBatch flexure_km,
                                   DoubleBatch dynamic_topo_km,
                                   DoubleBatch crust_buoyancy) noexcept
    {
        const DoubleBatch zero = DoubleBatch::Zero();
        const DoubleBatch one = DoubleBatch::Replicate(1.0);
        const DoubleBatch blendKm = DoubleBatch::Replicate(20.0);
        const DoubleBatch u = (thickness_km / blendKm).Max(zero).Min(one);
        const DoubleBatch blend = u * u * (DoubleBatch::Replicate(3.0) - (u + u));
        const DoubleBatch airy = (thickness_km - DoubleBatch::Replicate(k_T0Km)) * crust_buoyancy;
        const DoubleBatch seamount = ocean_elev_km + (thickness_km * crust_buoyancy);
        const DoubleBatch trench = Select(thickness_km.CompareLessOrEqual(blendKm), zero, trench_km);
        return seamount + ((airy - seamount) * blend) - trench + flexure_km + dynamic_topo_km;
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

        // one level per lane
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

    void MeasureBasinDepths(std::span<const float> elev_km,
                            double sea_level_km,
                            double min_depth_km,
                            const LandFlood& flood,
                            std::vector<float>& out_depth_km,
                            std::vector<uint32_t>& out_cells)
    {
        out_depth_km.resize(elev_km.size());
        const DoubleBatch zero = DoubleBatch::Zero();
        const DoubleBatch lowestRim = DoubleBatch::Replicate(sea_level_km + 1e-9);
        const DoubleBatch notReached = DoubleBatch::Replicate(static_cast<double>(k_FloodNotReached));
        const DoubleBatch minDepth = DoubleBatch::Replicate(min_depth_km);

        // a HEALPix sphere has a multiple of 4 cells
        for (size_t i = 0u; i < elev_km.size(); i += 4u)
        {
            const DoubleBatch level = DoubleBatch::LoadFloat(&flood.LevelKm[i]);
            const DoubleBatch depth = level - DoubleBatch::LoadFloat(&elev_km[i]);
            const DoubleBatch::Mask inBasin = level.CompareGreater(lowestRim)
                & level.CompareLess(notReached)
                & depth.CompareGreater(minDepth);
            Select(inBasin, zero, depth).StoreFloat(&out_depth_km[i]);

            for (uint32_t lanes = inBasin.LaneBits(); lanes != 0u; lanes &= lanes - 1u)
            {
                out_cells.push_back(static_cast<uint32_t>(i) + static_cast<uint32_t>(std::countr_zero(lanes)));
            }
        }
    }
}

}
