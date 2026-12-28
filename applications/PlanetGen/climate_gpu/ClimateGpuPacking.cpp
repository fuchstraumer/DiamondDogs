#include "ClimateGpuOps.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace planet::climate::gpu
{
namespace
{
    template<typename Source, typename Packed>
    void InterleaveFourOf(const std::array<std::span<const Source>, 4>& sources, std::vector<Packed>& out_packed)
    {
        const size_t count = sources[0].size();
        out_packed.resize(count * 4u);

        // SIMD exception (c): four values per cell, copied only
        for (size_t i = 0u; i < count; ++i)
        {
            for (size_t k = 0u; k < 4u; ++k)
            {
                out_packed[(i * 4u) + k] = static_cast<Packed>(sources[k][i]);
            }
        }
    }
}

ClimateGpuGraphConfig MakeClimateGpuGraphConfig(uint32_t order,
                                                int32_t pre_sweeps,
                                                int32_t post_sweeps,
                                                planet::solver::GpuCycleKind cycle_kind,
                                                int32_t w_cycle_start_level,
                                                bool enable_scalar,
                                                bool enable_block2)
{
    const uint32_t clampedOrder = (order >= k_ClimateCoarsestOrder) ? order : k_ClimateCoarsestOrder;
    const int32_t levelCount = static_cast<int32_t>(clampedOrder - k_ClimateCoarsestOrder + 1u);

    std::vector<int32_t> levelCells;
    levelCells.reserve(static_cast<size_t>(levelCount));

    for (int32_t level = 0; level < levelCount; ++level)
    {
        const uint32_t levelOrder = clampedOrder - static_cast<uint32_t>(level);
        const int32_t cells = 12 * (1 << (2u * levelOrder));
        levelCells.push_back(cells);
    }

    const int32_t partialCount = (levelCells[0] + k_ClimateReduceThreads - 1) / k_ClimateReduceThreads;

    return ClimateGpuGraphConfig
    {
        .Order = clampedOrder,
        .LevelCount = levelCount,
        .LevelCells = std::move(levelCells),
        .PartialCount = partialCount,
        .PreSweeps = pre_sweeps,
        .PostSweeps = post_sweeps,
        .CycleKind = cycle_kind,
        .WCycleStartLevel = w_cycle_start_level,
        .EnableScalar = enable_scalar,
        .EnableBlock2 = enable_block2,
    };
}

ClimateGpuUniforms MakeClimateLevelUniforms(const ClimateGpuGraphConfig& config,
                                            int32_t level,
                                            int32_t stencil_size,
                                            uint32_t flags,
                                            float coarse_off_scale,
                                            float jacobi_omega) noexcept
{
    const int32_t cells = config.LevelCells[static_cast<size_t>(level)];
    const int32_t coarseCells = (level + 1 < config.LevelCount)
        ? config.LevelCells[static_cast<size_t>(level + 1)]
        : 0;
    const int32_t partials = (cells + k_ClimateReduceThreads - 1) / k_ClimateReduceThreads;
    const uint32_t levelOrder = config.Order - static_cast<uint32_t>(level);

    return ClimateGpuUniforms
    {
        .CellCount = static_cast<uint32_t>(cells),
        .CoarseCellCount = static_cast<uint32_t>(coarseCells),
        .StencilSize = static_cast<uint32_t>(stencil_size),
        .Flags = flags,
        .CoarseOffScale = coarse_off_scale,
        .JacobiOmega = jacobi_omega,
        .PartialCount = static_cast<uint32_t>(partials),
        .Order = levelOrder,
    };
}

void InterleaveFour(const std::array<std::span<const float>, 4>& sources, std::vector<float>& out_packed)
{
    InterleaveFourOf(sources, out_packed);
}

void InterleaveFour(const std::array<std::span<const int32_t>, 4>& sources, std::vector<uint32_t>& out_packed)
{
    InterleaveFourOf(sources, out_packed);
}

void InterleaveLaplacian(std::span<const std::vector<int32_t>, 4> neighbors,
                         std::span<const std::vector<float>, 4> weights,
                         std::vector<uint32_t>& out_neighbors,
                         std::vector<float>& out_weights)
{
    const size_t count = neighbors[0].size();
    const std::array<const int32_t*, 4> neighborOf
    {
        neighbors[0].data(), neighbors[1].data(), neighbors[2].data(), neighbors[3].data(),
    };
    const std::array<const float*, 4> weightOf
    {
        weights[0].data(), weights[1].data(), weights[2].data(), weights[3].data(),
    };
    out_neighbors.resize(count * 4u);
    out_weights.resize(count * 4u);

    // SIMD exception (c): four values per cell
    for (size_t i = 0u; i < count; ++i)
    {
        for (size_t k = 0u; k < 4u; ++k)
        {
            const int32_t neighbor = neighborOf[k][i];
            const bool isCell = (neighbor >= 0) && (static_cast<size_t>(neighbor) < count);
            out_neighbors[(i * 4u) + k] = static_cast<uint32_t>(isCell ? neighbor : static_cast<int32_t>(i));
            out_weights[(i * 4u) + k] = isCell ? weightOf[k][i] : 0.0f;
        }
    }
}
}
