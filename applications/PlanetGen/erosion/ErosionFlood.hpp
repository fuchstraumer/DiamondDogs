#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_FLOOD_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_FLOOD_HPP
#include <cstdint>
#include <span>
#include <vector>

namespace planet::erosion
{
    struct FloodNode
    {
        float WaterM;
        int32_t Cell;
    };

    // The Priority-Flood of Barnes (2014) with an eps gradient, with far fewer heap entries (erosion README, "The fast
    // flood"). A cell takes max(ground, water of its lowest neighbour + eps), eps times sqrt(2) on a diagonal. Only cells
    // beside ground that this rule can raise go through the heap; every other cell takes its ground height at once.
    // The result is that of the plain algorithm, bit for bit.
    class EpsFlood
    {
    public:

        // Ground gives the height of each cell that the flood can enter. io_water has the height of each cell that has water
        // now and +infinity elsewhere. Cells on the border of the grid get no water from the flood. BlockCell keeps the flood out of a
        // cell, and AlwaysPop makes Pop return a cell that has no dry neighbour. Call both before Start.
        void Begin(int32_t width, int32_t height, float eps, std::span<const float> ground, std::span<float> io_water);
        void BlockCell(int32_t cell);
        void AlwaysPop(int32_t cell);
        void Start();

        // Returns the lowest cell that has a dry neighbour (by height, then by index). False when there is none.
        [[nodiscard]] bool Pop(FloodNode& out_node);
        // Gives water to every dry neighbour of a popped cell.
        void Spread(const FloodNode& node);
        // Gives water to a blocked cell. The cell is not on the border of the grid.
        void SetWater(int32_t cell, float water_m);

    private:

        [[nodiscard]] uint32_t openNeighbours(int32_t cell) const;
        void sweepSlopes();
        void drainPending();
        void pushEdge(int32_t cell);

        int32_t gridWidth{ 0 };
        int32_t gridHeight{ 0 };
        float epsSide{ 0.0f };
        float epsDiagonal{ 0.0f };
        std::span<float> water;
        // The ground of a dry cell that the flood can enter, -infinity elsewhere.
        std::vector<float> dryGround;
        std::vector<uint8_t> alwaysPop;
        std::vector<int32_t> alwaysPopCells;
        // Cells that got water and have not looked at their neighbours yet.
        std::vector<int32_t> pending;
        // Cells that had a dry neighbour which their slope could not fill.
        std::vector<int32_t> edges;
        std::vector<uint64_t> heap;
    };

    // Floods the grid from the cells where is_seed is not 0. Seeds keep seed_h. A grid with no seed keeps its ground.
    void PriorityFlood(int32_t width,
                       int32_t height,
                       std::span<const float> ground,
                       std::span<const float> seed_h,
                       std::span<const uint8_t> is_seed,
                       float eps,
                       std::span<float> out_filled);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_FLOOD_HPP
