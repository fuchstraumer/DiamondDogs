#include "ErosionFlood.hpp"
#include "math/Math.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <span>
#include <vector>

namespace
{
    using math::FloatVector8;
    using math::Vector;
    using math::VectorMask8;
    using planet::erosion::FloodNode;

    constexpr float k_Infinity = std::numeric_limits<float>::infinity();
    // Vector loads read a few cells past the end of a row, and past the end of the grid on the last one.
    constexpr size_t k_LoadPadding = 8u;
    constexpr int32_t k_WideLanes = 8;
    // Slope sweeps over the whole grid, down and up in turn, before the flood goes cell by cell.
    constexpr int32_t k_SlopeSweeps = 6;

    // The 3 x 3 cells around a cell are bits 0 to 8, row by row. Bit 4 is the cell itself.
    constexpr uint32_t k_DiagonalBits = 0b101000101u;

    [[nodiscard]] uint64_t HeapKey(float water_m, int32_t cell);
    [[nodiscard]] FloodNode NodeOf(uint64_t key);
    // The bits of the 3 x 3 cells around center that are at least limit.
    [[nodiscard]] uint32_t AtLeastBits(const float* center, ptrdiff_t width, Vector limit);
    // The lowest and the highest of the 8 neighbours of 8 cells in a row.
    [[nodiscard]] FloatVector8 LowestNeighbour(const float* center, ptrdiff_t width);
    [[nodiscard]] FloatVector8 HighestNeighbour(const float* center, ptrdiff_t width);
}

namespace planet::erosion
{
    void EpsFlood::Begin(int32_t width, int32_t height, float eps, std::span<const float> ground, std::span<float> io_water)
    {
        const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
        gridWidth = width;
        gridHeight = height;
        epsSide = eps;
        epsDiagonal = eps * 1.41421356237310f;
        water = io_water;
        dryGround.resize(count + k_LoadPadding);
        alwaysPop.resize(count, 0u);

        for (const int32_t cell : alwaysPopCells)
        {
            alwaysPop[static_cast<size_t>(cell)] = 0u;
        }

        alwaysPopCells.clear();
        pending.clear();
        edges.clear();
        heap.clear();

        for (size_t i = 0u; i < count; ++i)
        {
            dryGround[i] = (io_water[i] < k_Infinity) ? -k_Infinity : ground[i];
        }

        std::fill(dryGround.begin() + static_cast<ptrdiff_t>(count), dryGround.end(), -k_Infinity);
    }

    void EpsFlood::BlockCell(int32_t cell)
    {
        dryGround[static_cast<size_t>(cell)] = -k_Infinity;
    }

    void EpsFlood::AlwaysPop(int32_t cell)
    {
        alwaysPop[static_cast<size_t>(cell)] = 1u;
        alwaysPopCells.push_back(cell);
    }

    void EpsFlood::Start()
    {
        sweepSlopes();
        const ptrdiff_t width = gridWidth;
        const FloatVector8 dryLimit = FloatVector8::Replicate(-k_Infinity);
        const FloatVector8 wetLimit = FloatVector8::Replicate(k_Infinity);

        // What still has a dry neighbour goes on, cell by cell.
        for (int32_t y = 1; y + 1 < gridHeight; ++y)
        {
            for (int32_t x = 1; x + 1 < gridWidth; x += k_WideLanes)
            {
                const ptrdiff_t i = (y * width) + x;
                const int32_t lanes = std::min(k_WideLanes, gridWidth - 1 - x);
                const VectorMask8 wet = FloatVector8::Load(water.data() + i).CompareLess(wetLimit);
                const VectorMask8 dryBeside = HighestNeighbour(dryGround.data() + i, width).CompareGreater(dryLimit);
                uint32_t bits = (wet & dryBeside).LaneBits() & ((1u << lanes) - 1u);

                for (; bits != 0u; bits &= bits - 1u)
                {
                    pending.push_back(static_cast<int32_t>(i) + std::countr_zero(bits));
                }
            }
        }


        for (const int32_t cell : alwaysPopCells)
        {
            if (water[static_cast<size_t>(cell)] < k_Infinity)
            {
                edges.push_back(cell);
            }
        }

        drainPending();
        const auto pushOpenCell = [this](int32_t cell)
        {
            if ((water[static_cast<size_t>(cell)] < k_Infinity) && (openNeighbours(cell) != 0u))
            {
                pushEdge(cell);
            }
        };

        for (int32_t x = 0; x < gridWidth; ++x)
        {
            pushOpenCell(x);
            pushOpenCell(((gridHeight - 1) * gridWidth) + x);
        }

        for (int32_t y = 1; y + 1 < gridHeight; ++y)
        {
            pushOpenCell(y * gridWidth);
            pushOpenCell((y * gridWidth) + gridWidth - 1);
        }
    }

    bool EpsFlood::Pop(FloodNode& out_node)
    {
        drainPending();

        if (heap.empty())
        {
            return false;
        }

        std::ranges::pop_heap(heap, std::greater<>{});
        out_node = NodeOf(heap.back());
        heap.pop_back();
        return true;
    }

    void EpsFlood::Spread(const FloodNode& node)
    {
        const std::array<int32_t, 9> offset
        {
            -gridWidth - 1, -gridWidth, -gridWidth + 1, -1, 0, 1, gridWidth - 1, gridWidth, gridWidth + 1,
        };

        for (uint32_t bits = openNeighbours(node.Cell); bits != 0u; bits &= bits - 1u)
        {
            const uint32_t slot = static_cast<uint32_t>(std::countr_zero(bits));
            const int32_t next = node.Cell + offset[slot];
            const float step = (((k_DiagonalBits >> slot) & 1u) != 0u) ? epsDiagonal : epsSide;
            SetWater(next, std::max(dryGround[static_cast<size_t>(next)], node.WaterM + step));
        }
    }

    void EpsFlood::SetWater(int32_t cell, float water_m)
    {
        water[static_cast<size_t>(cell)] = water_m;
        dryGround[static_cast<size_t>(cell)] = -k_Infinity;
        pending.push_back(cell);
    }

    uint32_t EpsFlood::openNeighbours(int32_t cell) const
    {
        const int32_t x = cell % gridWidth;
        const int32_t y = cell / gridWidth;

        if ((x > 0) && (y > 0) && (x + 1 < gridWidth) && (y + 1 < gridHeight))
        {
            return AtLeastBits(dryGround.data() + cell, gridWidth, Vector::Replicate(std::numeric_limits<float>::lowest()));
        }

        uint32_t bits = 0u;

        for (int32_t slot = 0; slot < 9; ++slot)
        {
            const int32_t nx = x + (slot % 3) - 1;
            const int32_t ny = y + (slot / 3) - 1;

            if ((nx >= 0) && (ny >= 0) && (nx < gridWidth) && (ny < gridHeight))
            {
                const size_t next = (static_cast<size_t>(ny) * static_cast<size_t>(gridWidth)) + static_cast<size_t>(nx);
                bits |= (dryGround[next] > -k_Infinity) ? (1u << slot) : 0u;
            }
        }

        return bits;
    }

    // Gives a dry cell its ground height where that is at least one diagonal step above a neighbour with water. No order is
    // needed: the lowest neighbour is at or below that one, so the flood cannot raise the cell.
    void EpsFlood::sweepSlopes()
    {
        const ptrdiff_t width = gridWidth;
        const FloatVector8 step = FloatVector8::Replicate(epsDiagonal);
        const FloatVector8 filled = FloatVector8::Replicate(-k_Infinity);

        for (int32_t sweep = 0; sweep < k_SlopeSweeps; ++sweep)
        {
            const bool down = (sweep & 1) == 0;

            for (int32_t row = 1; row + 1 < gridHeight; ++row)
            {
                const int32_t y = down ? row : (gridHeight - 1 - row);

                // The store of a group waits until the next group has loaded its cells: a load that overlaps a fresh store
                // stalls. So a height moves by one group along a row in each sweep, and by any number of rows.
                FloatVector8 nextWater{};
                FloatVector8 nextDry{};
                ptrdiff_t held = -1;
                const auto storeHeld = [&]()
                {
                    if (held >= 0)
                    {
                        nextWater.Store(water.data() + held);
                        nextDry.Store(dryGround.data() + held);
                    }
                };

                // The last group overlaps the one before it, and gives the same result for the cells that they share.
                for (int32_t x = 1; x + 1 < gridWidth; x += k_WideLanes)
                {
                    const ptrdiff_t i = (y * width) + std::min(x, gridWidth - 1 - k_WideLanes);
                    const FloatVector8 ground = FloatVector8::Load(dryGround.data() + i);
                    const FloatVector8 wet = FloatVector8::Load(water.data() + i);
                    const FloatVector8 limit = LowestNeighbour(water.data() + i, width) + step;
                    storeHeld();
                    const VectorMask8 settled = ground.CompareGreaterOrEqual(limit);
                    nextWater = math::Select(settled, wet, ground);
                    nextDry = math::Select(settled, ground, filled);
                    held = i;
                }

                storeHeld();
            }
        }
    }

    void EpsFlood::drainPending()
    {
        const std::array<int32_t, 9> offset
        {
            -gridWidth - 1, -gridWidth, -gridWidth + 1, -1, 0, 1, gridWidth - 1, gridWidth, gridWidth + 1,
        };
        const Vector anyGround = Vector::Replicate(std::numeric_limits<float>::lowest());

        // First in, first out: the last cell in got its values a moment ago, and a wide load of fresh small stores stalls.
        for (size_t head = 0u; head < pending.size(); ++head)
        {
            const int32_t cell = pending[head];
            const float* const center = dryGround.data() + cell;
            const uint32_t dry = AtLeastBits(center, gridWidth, anyGround);
            uint32_t slope = 0u;

            if (dry != 0u)
            {
                slope = AtLeastBits(center, gridWidth, Vector::Replicate(water[static_cast<size_t>(cell)] + epsDiagonal));
            }

            if (((dry & ~slope) != 0u) || (alwaysPop[static_cast<size_t>(cell)] != 0u))
            {
                edges.push_back(cell);
            }

            for (; slope != 0u; slope &= slope - 1u)
            {
                const int32_t next = cell + offset[static_cast<size_t>(std::countr_zero(slope))];
                SetWater(next, dryGround[static_cast<size_t>(next)]);
            }
        }

        pending.clear();

        for (const int32_t cell : edges)
        {
            if ((alwaysPop[static_cast<size_t>(cell)] != 0u) || (AtLeastBits(dryGround.data() + cell, gridWidth, anyGround) != 0u))
            {
                pushEdge(cell);
            }
        }

        edges.clear();
    }

    void EpsFlood::pushEdge(int32_t cell)
    {
        heap.push_back(HeapKey(water[static_cast<size_t>(cell)], cell));
        std::ranges::push_heap(heap, std::greater<>{});
    }

    void PriorityFlood(int32_t width,
                       int32_t height,
                       std::span<const float> ground,
                       std::span<const float> seed_h,
                       std::span<const uint8_t> is_seed,
                       float eps,
                       std::span<float> out_filled)
    {
        // A ring of blocked cells with no water around the grid, because the flood gives none to a border cell.
        const int32_t outerWidth = std::max(width + 2, k_WideLanes + 2);
        const int32_t outerHeight = height + 2;
        const size_t outerCount = static_cast<size_t>(outerWidth) * static_cast<size_t>(outerHeight);
        std::vector<float> outerGround(outerCount, -k_Infinity);
        std::vector<float> outerWater(outerCount + k_LoadPadding, k_Infinity);

        for (int32_t y = 0; y < height; ++y)
        {
            const size_t inner = static_cast<size_t>(y) * static_cast<size_t>(width);
            const size_t outer = (static_cast<size_t>(y + 1) * static_cast<size_t>(outerWidth)) + 1u;

            for (size_t x = 0u; x < static_cast<size_t>(width); ++x)
            {
                outerGround[outer + x] = ground[inner + x];
                outerWater[outer + x] = (is_seed[inner + x] != 0u) ? seed_h[inner + x] : k_Infinity;
            }
        }

        EpsFlood flood{};
        flood.Begin(outerWidth, outerHeight, eps, outerGround, outerWater);
        flood.Start();
        FloodNode node{};

        while (flood.Pop(node))
        {
            flood.Spread(node);
        }

        for (int32_t y = 0; y < height; ++y)
        {
            const size_t inner = static_cast<size_t>(y) * static_cast<size_t>(width);
            const size_t outer = (static_cast<size_t>(y + 1) * static_cast<size_t>(outerWidth)) + 1u;

            for (size_t x = 0u; x < static_cast<size_t>(width); ++x)
            {
                const float filled = outerWater[outer + x];
                out_filled[inner + x] = (filled < k_Infinity) ? filled : ground[inner + x];
            }
        }
    }
}

namespace
{
    uint64_t HeapKey(float water_m, int32_t cell)
    {
        // Adding 0 turns -0 into +0. Then the bits of a float, with this change of sign, sort as the float does.
        const uint32_t bits = std::bit_cast<uint32_t>(water_m + 0.0f);
        const uint32_t ordered = ((bits & 0x80000000u) != 0u) ? ~bits : (bits | 0x80000000u);
        return (static_cast<uint64_t>(ordered) << 32u) | static_cast<uint32_t>(cell);
    }

    FloodNode NodeOf(uint64_t key)
    {
        const uint32_t ordered = static_cast<uint32_t>(key >> 32u);
        const uint32_t bits = ((ordered & 0x80000000u) != 0u) ? (ordered & 0x7FFFFFFFu) : ~ordered;
        return FloodNode{ .WaterM = std::bit_cast<float>(bits), .Cell = static_cast<int32_t>(static_cast<uint32_t>(key)) };
    }

    uint32_t AtLeastBits(const float* center, ptrdiff_t width, Vector limit)
    {
        const uint32_t above = Vector::Load(center - width - 1).CompareGreaterOrEqual(limit).LaneBits() & 7u;
        const uint32_t middle = Vector::Load(center - 1).CompareGreaterOrEqual(limit).LaneBits() & 7u;
        const uint32_t below = Vector::Load(center + width - 1).CompareGreaterOrEqual(limit).LaneBits() & 7u;
        return above | (middle << 3u) | (below << 6u);
    }

    FloatVector8 LowestNeighbour(const float* center, ptrdiff_t width)
    {
        const float* const above = center - width;
        const float* const below = center + width;
        const FloatVector8 top = FloatVector8::Load(above - 1).Min(FloatVector8::Load(above)).Min(FloatVector8::Load(above + 1));
        const FloatVector8 bottom = FloatVector8::Load(below - 1).Min(FloatVector8::Load(below)).Min(FloatVector8::Load(below + 1));
        return top.Min(bottom).Min(FloatVector8::Load(center - 1)).Min(FloatVector8::Load(center + 1));
    }

    FloatVector8 HighestNeighbour(const float* center, ptrdiff_t width)
    {
        const float* const above = center - width;
        const float* const below = center + width;
        const FloatVector8 top = FloatVector8::Load(above - 1).Max(FloatVector8::Load(above)).Max(FloatVector8::Load(above + 1));
        const FloatVector8 bottom = FloatVector8::Load(below - 1).Max(FloatVector8::Load(below)).Max(FloatVector8::Load(below + 1));
        return top.Max(bottom).Max(FloatVector8::Load(center - 1)).Max(FloatVector8::Load(center + 1));
    }
}
