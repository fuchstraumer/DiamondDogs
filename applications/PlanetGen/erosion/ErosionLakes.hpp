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
        // 1 on the outlet cell (Saddle CellHere) of each open lake at the last update: the outlet hysteresis
        std::span<const uint8_t> PrevOutlet;
    };

    struct LakeOutputs
    {
        std::span<float> Water;
        std::span<float> State;
        // 1 on the outlet cell of each open lake, for the next update's PrevOutlet
        std::span<uint8_t> Outlet;
        // The single (D8) receiver cell index for each outlet and the short spillway past it. -2 inside a lake or closed
        // basin: MFD, but only to cells of the lake. -1 elsewhere: plain MFD.
        std::span<int32_t> Receiver;
        // Water that a closed basin loses (m3/yr) when it stands full to its rim, on its last cell before the outlet; 0
        // elsewhere. The GPU takes it off the flow there, so only a river the basin cannot take goes over the rim.
        std::span<float> Loss;
    };

    // Fills out.Water with the routing surface: an open lake at its spill level, a closed basin at its rim, the eps
    // routing fill elsewhere. out.State holds the cell state: 0 dry, 1 open lake, 2 closed lake (the lowest cells whose
    // evaporation and seepage match the inflow), 3 the dry floor of a closed basin, below its rim.
    // Each open lake has one outlet (erosion README, "Lake outlets"); out.Receiver routes the lake and its spillway D8.
    [[nodiscard]] LakeStats SolveLakes(const LakeInputs& in,
                                       const LakeParams& params,
                                       const LakeOutputs& out);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_LAKES_HPP
