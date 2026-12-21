#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_LAKES_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_LAKES_HPP
#include <cstdint>
#include <span>

namespace geo
{
    struct StrataGpuModel;
}

namespace planet::erosion
{
    // S2 lakes: the water balance of each closed depression (erosion README, "Lakes S2").
    struct LakeParams
    {
        // Lake evaporation at 20 C (m/yr); it scales with max(T, 0) / 20 C. 0 = no evaporation.
        double EvapM0;
        // Multiplier on the rock seepage table. 0 = sealed floors.
        double SeepScale;
        double SeaLevelTempC;
        double SeaLevelM;
        double CellAreaM2;
        float FillEpsM;
    };

    struct LakeStats
    {
        int32_t Depressions;
        int32_t OpenLakes;
        int32_t ClosedLakes;
        int32_t DryBasins;
        int64_t OpenCells;
        int64_t ClosedCells;
        double MaxClosedDepthM;
    };

    struct LakeInputs
    {
        int32_t Width;
        int32_t Height;
        // bed + sediment + ice, the ground the GPU fill uses
        std::span<const float> GroundH;
        std::span<const float> SedimentH;
        // a cell under more than 1 m of ice holds no lake: a hollow in a glacier surface is not one
        std::span<const float> IceH;
        // 1 on ocean and border cells (the fill seeds)
        std::span<const uint8_t> IsSeed;
        // water source per cell (m3/yr): precipitation times cell area plus border inflow
        std::span<const float> WaterSource;
        std::span<const uint32_t> RockLayer;
        // null when the patch has no strata
        const geo::StrataGpuModel* Strata;
    };

    // Fills out_water with the water surface (open lakes full to their spill, closed lakes at the level where
    // inflow equals evaporation plus seepage, the eps routing fill elsewhere) and out_state with the cell state:
    // 0 dry, 1 open lake, 2 closed lake, 3 the sink of a closed lake or a dry basin.
    [[nodiscard]] LakeStats SolveLakes(const LakeInputs& in,
                                       const LakeParams& params,
                                       std::span<float> out_water,
                                       std::span<float> out_state);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_LAKES_HPP
