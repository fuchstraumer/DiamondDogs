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

    struct LakeParams
    {
        // Evaporation at 20 C (m/yr), scaled by max(T, 0) / 20 C (0 disables evaporation).
        double EvapM0;
        // Rock-seepage table multiplier (0 = impermeable floors).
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

    // Minimum grid size is 10x10.
    struct LakeInputs
    {
        int32_t Width;
        int32_t Height;
        // Total surface elevation (bedrock + sediment + ice) matching GPU fill arithmetic.
        std::span<const float> GroundH;
        std::span<const float> SedimentH;
        // Cells under > 1 m ice never form lakes; empty when glaciers are off.
        std::span<const float> IceH;
        // Non-zero on ocean and grid-border flood seeds.
        std::span<const uint8_t> IsSeed;
        // Per-cell water input (m^3/yr): precipitation * cell_area + border inflow.
        std::span<const float> WaterSource;
        std::span<const uint32_t> RockLayer;
        std::span<const geo::StrataGpuModel> Strata;
        std::span<const uint32_t> StrataIndex;
        std::span<const uint32_t> FillIndex;
        // Non-zero on prior step's open-lake outlets for tie-break hysteresis.
        std::span<const uint8_t> PrevOutlet;
    };

    // Inputs to predict next-step ground height (matching ErosionUpliftCS float32 math) so lakes are not tilted by uplift.
    struct NextGroundInputs
    {
        int32_t Width;
        int32_t Height;
        std::span<const float> BedrockH;
        std::span<const float> SedimentH;
        std::span<const float> IceH;
        std::span<const float> UpliftRate;
        std::span<const float> AnchorU;
        std::span<const float> SedSupply;
        std::span<const float> BasinFill;
        std::span<const float> Precip;
        std::span<const float> OceanBase;
        // Border inflow area (m^2); negative marks walled border cells.
        std::span<const float> EdgeWaterM2;
        // Pinned coarse-lake level on border cells, or k_NoLakeM; unused in interior.
        std::span<const float> EdgeLakeM;
        float SeaLevelM;
        float UpliftScale;
        float DtYr;
        float CellAreaM2;
        float BorderWallM;
    };

    void BuildLakeGround(const NextGroundInputs& in,
                         std::span<float> out_ground,
                         std::span<uint8_t> out_is_seed,
                         std::span<float> out_source);

    struct LakeOutputs
    {
        // Routing water surface: spill level on open lakes, rim on closed basins, eps-flood elsewhere.
        std::span<float> Water;
        // 0 = dry, 1 = open lake, 2 = closed lake, 3 = dry floor of a closed basin.
        std::span<float> State;
        std::span<uint8_t> Outlet;
        // >= 0: D8 receiver cell (outlet/spillway); -2: in-lake MFD; -1: standard MFD.
        std::span<int32_t> Receiver;
        // Closed-basin water loss (m^3/yr) deducted at the last cell before the outlet.
        std::span<float> Loss;
    };

    struct BasinSedimentInputs
    {
        // Trapped basin sediment volume per basin, stored as single-cell thickness (m) on its outlet cell.
        std::span<const float> KeptM;
        std::span<const float> BedrockH;
        std::span<const float> SedimentH;
        std::span<const float> IceH;
    };

    // Parameters for one shifted-block pass of open-lake mud leveling.
    struct MudSpread
    {
        int32_t BlockCells;
        int32_t OffsetX;
        int32_t OffsetY;
        double Share;
    };

    [[nodiscard]] int32_t MudPasses(double strength, double dt_yr);
    [[nodiscard]] MudSpread MakeMudSpread(double strength, double dx_m, double dt_yr, int32_t pass);

    // Returns the flat fill elevation for volume (in cell-thickness units, > 0) poured lowest-first over ground.
    [[nodiscard]] double FillLevel(std::span<const float> ground, double volume);

    // Reusable per-grid-size S2 fill-spill-merge lake solver (see erosion/README.md).
    class LakeSolver
    {
    public:

        LakeSolver(int32_t width, int32_t height);
        ~LakeSolver();
        LakeSolver(LakeSolver&& other) noexcept;
        LakeSolver& operator=(LakeSolver&& other) noexcept;

        [[nodiscard]] LakeStats Solve(const LakeInputs& in,
                                      const LakeParams& params,
                                      const LakeOutputs& out,
                                      StageTimes& io_times);

        // Spreads closed-basin trapped sediment lowest-first across each basin floor (may exceed rim to conserve mass).
        void SpreadBasinSediment(const BasinSedimentInputs& in, std::span<float> out_fill_m);

        // Zero-sum submerged mud leveling across open-lake floors; call after SpreadBasinSediment() (ignores in.KeptM).
        void SpreadLakeMud(const BasinSedimentInputs& in, const MudSpread& spread, std::span<float> io_fill_m);

    private:

        struct State;
        std::unique_ptr<State> state;
    };
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_LAKES_HPP
