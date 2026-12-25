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
    // How far a stiff plate rises when rock is taken off it (README, "Isostatic rebound"). The plate continues as a mirror
    // image past the border.
    class PlateSolver
    {
    public:
        // plate_km is the elastic thickness. 0 = no stiffness: each cell rises on its own.
        PlateSolver(int32_t width, int32_t height, double dx_m, double plate_km, const PlanetConstants& world);

        // Fills out_rise_m with the rise for removed_m metres of rock taken off each cell (negative = rock added).
        void Solve(std::span<const float> removed_m, std::span<float> out_rise_m);

    private:
        // Tables of cos(pi m x) for the modes m of one axis.
        struct Axis
        {
            int32_t Cells;
            int32_t Blocks;
            std::vector<double> WaveNumber;
            // at the centre of each block, and of each cell
            std::vector<float> AtBlock;
            std::vector<float> AtCell;
        };

        // The share of removed rock that comes back as height when the load is wide: crust density / mantle density.
        double reboundRatio;
        double flexuralM4;
        int32_t blockCells;
        // by sample and mode for the first table of a product, by mode and sample for the second
        Axis columns;
        Axis rows;
        std::vector<float> blockLoad;
        std::vector<float> halfway;
        std::vector<float> modes;
        std::vector<float> modeRows;
    };

    // The state of the ground at the end of a window.
    struct ReboundInputs
    {
        std::span<const float> BedrockH;
        std::span<const float> SedimentH;
        // What the uplift pass added to land cells since the last call, per year: tectonic uplift, basin supply, and the
        // host's part (rebound, anchor), all in the units of UpliftRate.
        std::span<const float> UpliftRate;
        std::span<const float> SedSupply;
        std::span<const float> HostU;
        // A cell below this sea level keeps its bed and counts for nothing.
        std::span<const float> OceanBase;
        float SeaLevelM;
        double UpliftScale;
    };

    // The level above through time, on the cells of this level. Empty on the first level.
    struct ParentRebound
    {
        std::span<const double> FrameYr;
        std::span<const std::vector<float>> RiseM;
        std::span<const std::vector<float>> RemovedM;
    };

    // The controller adds up what erosion takes off each cell. At the end of each window it sets the uplift that brings the
    // plate to its balance at the end of the next one. A finer level takes the rise of its parent, plus what the plate does
    // for the difference between its own erosion and its parent's.
    struct ReboundController
    {
        int32_t Width{ 0 };
        int32_t Height{ 0 };
        ParentRebound Parent{};
        // The weight of a metre of loose sediment, in metres of rock.
        double SedimentWeight{ 0.0 };
        double GroundYr{ 0.0 };
        double WindowStartYr{ 0.0 };
        double WindowEndYr{ 0.0 };
        bool HaveGround{ false };
        bool HaveWindow{ false };
        std::vector<float> Bedrock;
        std::vector<float> Sediment;
        // The load that erosion took off since the first level started, in metres of rock (negative where sediment gathers), now
        // and at the start of the current window.
        std::vector<float> Removed;
        std::vector<float> RemovedBefore;
        // the rise at the end of the current window
        std::vector<float> Applied;
        // the rise per year of the current window
        std::vector<float> Rate;

        void Init(int32_t width, int32_t height, const ParentRebound& parent, const PlanetConstants& world);
        // Adds what erosion took since the last call.
        void Accumulate(const ReboundInputs& in, double now_yr);
        // Sets Rate for the window from now_yr to end_yr. Accumulate(now_yr) comes first.
        void PlanWindow(PlateSolver& plate, double strength, double now_yr, double end_yr);
        // The rise at a time inside the current window.
        [[nodiscard]] std::vector<float> RiseAt(double time_yr) const;
    };
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_REBOUND_HPP
