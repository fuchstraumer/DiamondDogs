#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_REBOUND_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_REBOUND_HPP
#include <cstdint>
#include <span>
#include <vector>

namespace planet
{
    struct PlanetConstants;
}

namespace planet::erosion
{
    // Spectral cosine flexural plate solver with symmetric mirror boundary conditions.
    class PlateSolver
    {
    public:
        // plate_km = elastic thickness T_e (0 = local Airy isostasy).
        PlateSolver(int32_t width, int32_t height, double dx_m, double plate_km, const PlanetConstants& world);

        // Computes flexural uplift (m) for removed_m rock load (negative = added load).
        void Solve(std::span<const float> removed_m, std::span<float> out_rise_m);

    private:
        struct Axis
        {
            int32_t Cells;
            int32_t Blocks;
            std::vector<double> WaveNumber;
            std::vector<float> AtBlock;
            std::vector<float> AtCell;
        };

        // Long-wavelength Airy ratio (rho_crust / rho_mantle).
        double reboundRatio;
        double flexuralM4;
        int32_t blockCells;
        Axis columns;
        Axis rows;
        std::vector<float> blockLoad;
        std::vector<float> halfway;
        std::vector<float> modes;
        std::vector<float> modeRows;
    };

    struct ReboundInputs
    {
        std::span<const float> BedrockH;
        std::span<const float> SedimentH;
        std::span<const float> UpliftRate;
        std::span<const float> SedSupply;
        std::span<const float> HostU;
        std::span<const float> OceanBase;
        float SeaLevelM;
        double UpliftScale;
    };

    // Parent rebound history resampled to this level's grid; empty on the base level.
    struct ParentRebound
    {
        std::span<const double> FrameYr;
        std::span<const std::vector<float>> RiseM;
        std::span<const std::vector<float>> RemovedM;
    };

    // Tracks net erosional unloading per window and outputs flexural uplift rates (m/yr).
    // Fine levels combine parent rise with plate response to their differential erosion.
    struct ReboundController
    {
        int32_t Width{ 0 };
        int32_t Height{ 0 };
        ParentRebound Parent{};
        // Rock-equivalent density weight of sediment (rho_sed / rho_crust).
        double SedimentWeight{ 0.0 };
        double GroundYr{ 0.0 };
        double WindowStartYr{ 0.0 };
        double WindowEndYr{ 0.0 };
        bool HaveGround{ false };
        bool HaveWindow{ false };
        std::vector<float> Bedrock;
        std::vector<float> Sediment;
        // Cumulative rock-equivalent thickness removed (m; negative where sediment accumulates).
        std::vector<float> Removed;
        std::vector<float> RemovedBefore;
        std::vector<float> Applied;
        std::vector<float> Rate;

        void Init(int32_t width, int32_t height, const ParentRebound& parent, const PlanetConstants& world);
        void Accumulate(const ReboundInputs& in, double now_yr);
        // Call Accumulate(now_yr) before planning the next window [now_yr, end_yr].
        void PlanWindow(PlateSolver& plate, double strength, double now_yr, double end_yr);
        [[nodiscard]] std::vector<float> RiseAt(double time_yr) const;
    };
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_REBOUND_HPP
