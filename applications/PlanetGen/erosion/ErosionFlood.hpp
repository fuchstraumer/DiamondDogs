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

    // Barnes (2014) eps-gradient Priority-Flood skipping heap insertion for slope cells; bit-exact vs. plain flood.
    class EpsFlood
    {
    public:

        // io_water holds initial water levels and +inf elsewhere; border cells stay untouched.
        // Call BlockCell() and AlwaysPop() before Start().
        void Begin(int32_t width, int32_t height, float eps, std::span<const float> ground, std::span<float> io_water);
        void BlockCell(int32_t cell);
        void AlwaysPop(int32_t cell);
        void Start();

        // Pops the lowest cell with an unflooded neighbor (tie-broken by cell index); returns false when done.
        [[nodiscard]] bool Pop(FloodNode& out_node);
        void Spread(const FloodNode& node);
        // Sets water level on a non-border blocked cell.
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
        // Ground height for enterable dry cells, -inf elsewhere.
        std::vector<float> dryGround;
        std::vector<uint8_t> alwaysPop;
        std::vector<int32_t> alwaysPopCells;
        std::vector<int32_t> pending;
        std::vector<int32_t> edges;
        std::vector<uint64_t> heap;
    };

    // Priority-Flood from non-zero is_seed cells (retaining seed_h); copies ground unchanged if no seeds exist.
    void PriorityFlood(int32_t width,
                       int32_t height,
                       std::span<const float> ground,
                       std::span<const float> seed_h,
                       std::span<const uint8_t> is_seed,
                       float eps,
                       std::span<float> out_filled);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_FLOOD_HPP
