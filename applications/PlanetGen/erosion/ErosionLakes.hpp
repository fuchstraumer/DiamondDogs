#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_LAKES_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_LAKES_HPP
#include <cstdint>
#include <memory>
#include <span>

namespace geo
{
    struct StrataGpuModel;
}

namespace planet::erosion
{
    class StageTimes;

    // S2 lakes: the water balance of each closed depression (erosion README, "Lakes S2").
    struct LakeParams
    {
        // Lake evaporation at 20 C (m/yr); it scales with max(T, 0) / 20 C. 0 = no evaporation.
        double EvapM0;
        // Multiplier on the rock seepage table. 0 = sealed floors.
        double SeepScale;
        double SeaLevelTempC;
        double LapseKPerM;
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

    // The grid is at least 10 cells wide and high.
    struct LakeInputs
    {
        int32_t Width;
        int32_t Height;
        // bed + sediment + ice, the ground the GPU fill uses
        std::span<const float> GroundH;
        std::span<const float> SedimentH;
        // a cell under more than 1 m of ice holds no lake: a hollow in a glacier surface is not one. Empty = no ice.
        std::span<const float> IceH;
        // 1 on ocean cells and on every border cell (the fill seeds)
        std::span<const uint8_t> IsSeed;
        // water source per cell (m3/yr): precipitation times cell area plus border inflow
        std::span<const float> WaterSource;
        std::span<const uint32_t> RockLayer;
        // empty when the patch has no strata; StrataIndex is the model of each cell
        std::span<const geo::StrataGpuModel> Strata;
        std::span<const uint32_t> StrataIndex;
        std::span<const uint32_t> FillIndex;
        // 1 on the outlet cell (Saddle CellHere) of each open lake at the last update: the outlet hysteresis
        std::span<const uint8_t> PrevOutlet;
    };

    // What the next step does to the ground before its fill runs: ErosionUpliftCS in the same float arithmetic. At 15 kyr a
    // step uplift is many meters, so lakes solved on the old ground come out tilted.
    struct NextGroundInputs
    {
        int32_t Width;
        int32_t Height;
        std::span<const float> BedrockH;
        std::span<const float> SedimentH;
        // empty when the level has no ice
        std::span<const float> IceH;
        std::span<const float> UpliftRate;
        std::span<const float> AnchorU;
        std::span<const float> SedSupply;
        // what SpreadBasinSediment gave (m)
        std::span<const float> BasinFill;
        std::span<const float> Precip;
        std::span<const float> OceanBase;
        // drainage area that enters across the border (m2), negative on a border cell that lets no water out
        std::span<const float> EdgeWaterM2;
        // On a border cell: the water level of the coarse level's lake that stands there, or k_NoLakeM. Not read elsewhere.
        std::span<const float> EdgeLakeM;
        float SeaLevelM;
        float UpliftScale;
        float DtYr;
        float CellAreaM2;
        float BorderWallM;
    };

    // Fills GroundH, IsSeed and WaterSource of LakeInputs.
    void BuildLakeGround(const NextGroundInputs& in,
                         std::span<float> out_ground,
                         std::span<uint8_t> out_is_seed,
                         std::span<float> out_source);

    struct LakeOutputs
    {
        // The routing surface: an open lake at its spill level, a closed basin at its rim, the eps routing fill elsewhere.
        std::span<float> Water;
        // 0 dry, 1 open lake, 2 closed lake (the lowest cells whose evaporation and seepage match the inflow), 3 the dry
        // floor of a closed basin, below its rim.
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

    // The sediment that closed basins kept, and the ground it settles on.
    struct BasinSedimentInputs
    {
        // the volume that each basin kept since the last solve, as the height of one cell (m), on its outlet cell
        std::span<const float> KeptM;
        std::span<const float> BedrockH;
        std::span<const float> SedimentH;
        // empty when the level has no ice
        std::span<const float> IceH;
    };

    // How the mud on a lake floor spreads in one step: inside each square of BlockCells cells it moves by Share of the way to a
    // flat floor. The squares shift by the offset, so that their edges do not show and mud gets from one to the next.
    struct MudSpread
    {
        int32_t BlockCells;
        int32_t OffsetX;
        int32_t OffsetY;
        double Share;
    };

    // How many passes the spread over dt_yr takes. One strong pass left its squares in the lake floor.
    [[nodiscard]] int32_t MudPasses(double strength, double dt_yr);
    // One pass over dt_yr: squares of the same size and the same rate on every level. strength is a dial, 1 = our choice. Each
    // pass has its own number.
    [[nodiscard]] MudSpread MakeMudSpread(double strength, double dx_m, double dt_yr, int32_t pass);

    // The surface that a volume fills to over cells of these heights, lowest cells first. The volume is in heights of one
    // cell and above 0. There is at least one cell.
    [[nodiscard]] double FillLevel(std::span<const float> ground, double volume);

    // Solves the lakes of one grid size, again and again. It keeps its work arrays between calls.
    class LakeSolver
    {
    public:

        LakeSolver(int32_t width, int32_t height);
        ~LakeSolver();
        LakeSolver(LakeSolver&& other) noexcept;
        LakeSolver& operator=(LakeSolver&& other) noexcept;

        // Each open lake has one outlet (erosion README, "Lake outlets"); out.Receiver routes the lake and its spillway D8.
        [[nodiscard]] LakeStats Solve(const LakeInputs& in,
                                      const LakeParams& params,
                                      const LakeOutputs& out,
                                      StageTimes& io_times);

        // Fills the floor of each closed basin of the last Solve with the sediment that it kept, lowest cells first. A level
        // above the rim is possible, and then the floor rises past the outlet: no volume is lost.
        void SpreadBasinSediment(const BasinSedimentInputs& in, std::span<float> out_fill_m);

        // Moves mud from the high parts of the floor of each open lake to the low parts, all under water. Adds the change of each cell to
        // io_fill_m; the sum over a lake is 0. Call it after SpreadBasinSediment. in.KeptM is not read.
        void SpreadLakeMud(const BasinSedimentInputs& in, const MudSpread& spread, std::span<float> io_fill_m);

    private:

        struct State;
        std::unique_ptr<State> state;
    };
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_LAKES_HPP
