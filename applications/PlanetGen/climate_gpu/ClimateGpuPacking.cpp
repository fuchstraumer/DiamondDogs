#include "ClimateGpuOps.hpp"
#include "StencilSystem.hpp"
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

void PackScalarSystemForGpu(const ScalarLinearSystem& sys,
                            std::vector<uint32_t>& out_nbr03,
                            std::vector<uint32_t>& out_nbr47,
                            std::vector<float>& out_off03,
                            std::vector<float>& out_off47,
                            std::vector<uint32_t>& out_active_mask)
{
    const int32_t cellCount = sys.CellCount;
    const size_t n = static_cast<size_t>(cellCount);
    const int32_t stencil = sys.StencilSize;
    const bool hasMask = !sys.ActiveMask.empty();

    out_nbr03.resize(n * 4u);
    out_nbr47.resize(n * 4u);
    out_off03.resize(n * 4u);
    out_off47.resize(n * 4u);
    out_active_mask.resize(n);

    // Pure AoS marshaling (zero arithmetic; SIMD exception (a) / no ALU ops).
    for (int32_t i = 0; i < cellCount; ++i)
    {
        const size_t si = static_cast<size_t>(i);
        const size_t base = si * 4u;
        const uint32_t selfIdx = static_cast<uint32_t>(i);
        out_active_mask[si] = hasMask ? static_cast<uint32_t>(sys.ActiveMask[si]) : 1u;

        for (int32_t e = 0; e < 4; ++e)
        {
            const size_t se = static_cast<size_t>(e);
            const int32_t nb = (e < stencil) ? sys.Nbr[se][si] : -1;
            const bool valid = (nb >= 0 && nb < cellCount);
            out_nbr03[base + se] = valid ? static_cast<uint32_t>(nb) : selfIdx;
            out_off03[base + se] = (valid && e < stencil) ? sys.Off[se][si] : 0.0f;
        }

        for (int32_t e = 0; e < 4; ++e)
        {
            const int32_t slot = e + 4;
            const size_t se = static_cast<size_t>(slot);
            const int32_t nb = (slot < stencil) ? sys.Nbr[se][si] : -1;
            const bool valid = (nb >= 0 && nb < cellCount);
            out_nbr47[base + static_cast<size_t>(e)] = valid ? static_cast<uint32_t>(nb) : selfIdx;
            out_off47[base + static_cast<size_t>(e)] = (valid && slot < stencil) ? sys.Off[se][si] : 0.0f;
        }
    }
}

void PackBlock2SystemForGpu(const Block2LinearSystem& sys,
                            std::vector<float>& out_diag,
                            std::vector<uint32_t>& out_nbr03,
                            std::vector<uint32_t>& out_nbr47,
                            std::vector<float>& out_off00_03,
                            std::vector<float>& out_off00_47,
                            std::vector<float>& out_off11_03,
                            std::vector<float>& out_off11_47)
{
    const int32_t cellCount = sys.CellCount;
    const size_t n = static_cast<size_t>(cellCount);
    const int32_t stencil = sys.StencilSize;
    const bool sharedOff = sys.SharedOffDiagonal;

    out_diag.resize(n * 4u);
    out_nbr03.resize(n * 4u);
    out_nbr47.resize(n * 4u);
    out_off00_03.resize(n * 4u);
    out_off00_47.resize(n * 4u);
    out_off11_03.resize(n * 4u);
    out_off11_47.resize(n * 4u);

    // Pure AoS marshaling (zero arithmetic; no ALU ops).
    for (int32_t i = 0; i < cellCount; ++i)
    {
        const size_t si = static_cast<size_t>(i);
        const size_t base = si * 4u;
        const uint32_t selfIdx = static_cast<uint32_t>(i);

        out_diag[base + 0u] = sys.D00[si];
        out_diag[base + 1u] = sys.D01[si];
        out_diag[base + 2u] = sys.D10[si];
        out_diag[base + 3u] = sys.D11[si];

        for (int32_t e = 0; e < 4; ++e)
        {
            const size_t se = static_cast<size_t>(e);
            const int32_t nb = (e < stencil) ? sys.Nbr[se][si] : -1;
            const bool valid = (nb >= 0 && nb < cellCount);
            const float o00 = (valid && e < stencil) ? sys.Off00[se][si] : 0.0f;
            const float o11 = sharedOff ? o00 : ((valid && e < stencil) ? sys.Off11[se][si] : 0.0f);
            out_nbr03[base + se] = valid ? static_cast<uint32_t>(nb) : selfIdx;
            out_off00_03[base + se] = o00;
            out_off11_03[base + se] = o11;
        }

        for (int32_t e = 0; e < 4; ++e)
        {
            const int32_t slot = e + 4;
            const size_t se = static_cast<size_t>(slot);
            const size_t dstIdx = base + static_cast<size_t>(e);
            const int32_t nb = (slot < stencil) ? sys.Nbr[se][si] : -1;
            const bool valid = (nb >= 0 && nb < cellCount);
            const float o00 = (valid && slot < stencil) ? sys.Off00[se][si] : 0.0f;
            const float o11 = sharedOff ? o00 : ((valid && slot < stencil) ? sys.Off11[se][si] : 0.0f);
            out_nbr47[dstIdx] = valid ? static_cast<uint32_t>(nb) : selfIdx;
            out_off00_47[dstIdx] = o00;
            out_off11_47[dstIdx] = o11;
        }
    }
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

void PackDoubleToDekkerScalar(std::span<const double> x, std::span<float> out_hi_lo) noexcept
{
    const int32_t count = static_cast<int32_t>(x.size());

    // AoS marshaling with 1 subtraction per element (double -> float2 hi/lo).
    for (int32_t i = 0; i < count; ++i)
    {
        const size_t si = static_cast<size_t>(i);
        const double val = x[si];
        const float hi = static_cast<float>(val);
        const float lo = static_cast<float>(val - static_cast<double>(hi));
        out_hi_lo[si * 2u] = hi;
        out_hi_lo[si * 2u + 1u] = lo;
    }
}

void UnpackDekkerScalarToDouble(std::span<const float> hi_lo, std::span<double> out_x) noexcept
{
    const int32_t count = static_cast<int32_t>(out_x.size());

    // AoS demarshaling with 1 addition per element (float2 hi/lo -> double).
    for (int32_t i = 0; i < count; ++i)
    {
        const size_t si = static_cast<size_t>(i);
        out_x[si] = static_cast<double>(hi_lo[si * 2u]) + static_cast<double>(hi_lo[si * 2u + 1u]);
    }
}

void PackDoubleToDekkerBlock2(std::span<const double> x0,
                              std::span<const double> x1,
                              std::span<float> out_x01_hilo) noexcept
{
    const int32_t count = static_cast<int32_t>(x0.size());

    // AoS marshaling with 2 subtractions per cell (double pair -> float4 hi/lo).
    for (int32_t i = 0; i < count; ++i)
    {
        const size_t si = static_cast<size_t>(i);
        const double v0 = x0[si];
        const float hi0 = static_cast<float>(v0);
        const float lo0 = static_cast<float>(v0 - static_cast<double>(hi0));

        const double v1 = x1[si];
        const float hi1 = static_cast<float>(v1);
        const float lo1 = static_cast<float>(v1 - static_cast<double>(hi1));

        const size_t base = si * 4u;
        out_x01_hilo[base + 0u] = hi0;
        out_x01_hilo[base + 1u] = lo0;
        out_x01_hilo[base + 2u] = hi1;
        out_x01_hilo[base + 3u] = lo1;
    }
}

void UnpackDekkerBlock2ToDouble(std::span<const float> x01_hilo,
                                std::span<double> out_x0,
                                std::span<double> out_x1) noexcept
{
    const int32_t count = static_cast<int32_t>(out_x0.size());

    // AoS demarshaling with 2 additions per cell (float4 hi/lo -> double pair).
    for (int32_t i = 0; i < count; ++i)
    {
        const size_t si = static_cast<size_t>(i);
        const size_t base = si * 4u;
        out_x0[si] = static_cast<double>(x01_hilo[base + 0u]) + static_cast<double>(x01_hilo[base + 1u]);
        out_x1[si] = static_cast<double>(x01_hilo[base + 2u]) + static_cast<double>(x01_hilo[base + 3u]);
    }
}
}
