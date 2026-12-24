#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_OPS_HPP
#define DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_OPS_HPP

#include "ClimateGpuTypes.hpp"
#include "GpuSolverTypes.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace loom
{
class GraphBuilder;
class SequenceBuilder;
}

namespace planet::climate
{
struct ScalarLinearSystem;
struct Block2LinearSystem;
}

namespace planet::climate::gpu
{
struct ClimateScalarHookContext
{
    const ClimateGpuGraphConfig* Config;
    std::span<const ClimateScalarLevelKeys> Levels;
};

struct ClimateBlock2HookContext
{
    const ClimateGpuGraphConfig* Config;
    std::span<const ClimateBlock2LevelKeys> Levels;
};

/** Builds a graph configuration for nested HEALPix `order` down to order 1 (48 cells). */
[[nodiscard]] ClimateGpuGraphConfig MakeClimateGpuGraphConfig(uint32_t order,
                                                              int32_t pre_sweeps,
                                                              int32_t post_sweeps,
                                                              planet::solver::GpuCycleKind cycle_kind,
                                                              int32_t w_cycle_start_level,
                                                              bool enable_scalar,
                                                              bool enable_block2);

/** Builds the 32-byte per-level uniform record for `level`. */
[[nodiscard]] ClimateGpuUniforms MakeClimateLevelUniforms(const ClimateGpuGraphConfig& config,
                                                          int32_t level,
                                                          int32_t stencil_size,
                                                          uint32_t flags,
                                                          float coarse_off_scale,
                                                          float jacobi_omega) noexcept;

/** Returns the BiCGStab buffer keys for the scalar climate solver. */
[[nodiscard]] planet::solver::GpuBicgBuffers MakeClimateScalarBicgBuffers(
    const ClimateScalarLevelKeys& top_level) noexcept;

/** Returns the BiCGStab buffer keys for the 2x2 block climate solver. */
[[nodiscard]] planet::solver::GpuBicgBuffers MakeClimateBlock2BicgBuffers(
    const ClimateBlock2LevelKeys& top_level) noexcept;

/** Returns the Loom pass group keys for the scalar climate solver. */
[[nodiscard]] planet::solver::GpuBicgGroupKeys MakeClimateScalarGroupKeys() noexcept;

/** Returns the Loom pass group keys for the 2x2 block climate solver. */
[[nodiscard]] planet::solver::GpuBicgGroupKeys MakeClimateBlock2GroupKeys() noexcept;

/** Returns planet::solver::GpuSolverHooks wired to ClimateSphere scalar compute kernels. */
[[nodiscard]] planet::solver::GpuSolverHooks MakeClimateScalarHooks(ClimateScalarHookContext& ctx) noexcept;

/** Returns planet::solver::GpuSolverHooks wired to ClimateSphere 2x2 block compute kernels. */
[[nodiscard]] planet::solver::GpuSolverHooks MakeClimateBlock2Hooks(ClimateBlock2HookContext& ctx) noexcept;

/** Emits ClimateScalarSetupGroup (coarsening, fp16 packing, and order-1 48x48 direct inversion). */
void BuildClimateScalarSetupGroup(loom::GraphBuilder& graph,
                                  loom::SequenceBuilder& seq,
                                  const ClimateScalarHookContext& ctx);

/** Emits ClimateBlock2SetupGroup (coarsening, fp16 packing, and order-1 96x96 direct inversion). */
void BuildClimateBlock2SetupGroup(loom::GraphBuilder& graph,
                                  loom::SequenceBuilder& seq,
                                  const ClimateBlock2HookContext& ctx);

/** Packs a CPU ScalarLinearSystem into GPU uint4/float4 buffers, normalizing invalid -1 corners to self. */
void PackScalarSystemForGpu(const ScalarLinearSystem& sys,
                            std::vector<uint32_t>& out_nbr03,
                            std::vector<uint32_t>& out_nbr47,
                            std::vector<float>& out_off03,
                            std::vector<float>& out_off47,
                            std::vector<uint32_t>& out_active_mask);

/** Packs a CPU Block2LinearSystem into GPU float4/uint4 buffers, normalizing invalid -1 corners to self. */
void PackBlock2SystemForGpu(const Block2LinearSystem& sys,
                            std::vector<float>& out_diag,
                            std::vector<uint32_t>& out_nbr03,
                            std::vector<uint32_t>& out_nbr47,
                            std::vector<float>& out_off00_03,
                            std::vector<float>& out_off00_47,
                            std::vector<float>& out_off11_03,
                            std::vector<float>& out_off11_47);

/** Resizes `out_packed` to 4 values per cell and writes source k to value k of each cell. */
void InterleaveFour(const std::array<std::span<const float>, 4>& sources, std::vector<float>& out_packed);
void InterleaveFour(const std::array<std::span<const int32_t>, 4>& sources, std::vector<uint32_t>& out_packed);

/** Interleaves four Laplacian neighbours and weights per cell. A neighbour that is not a cell becomes the cell itself with weight 0. */
void InterleaveLaplacian(std::span<const std::vector<int32_t>, 4> neighbors,
                         std::span<const std::vector<float>, 4> weights,
                         std::vector<uint32_t>& out_neighbors,
                         std::vector<float>& out_weights);

/** Converts double scalar vector `x` to interleaved Dekker float2(hi, lo) values (`2 * x.size()` floats). */
void PackDoubleToDekkerScalar(std::span<const double> x, std::span<float> out_hi_lo) noexcept;

/** Converts interleaved Dekker float2(hi, lo) values back to double scalar vector `out_x`. */
void UnpackDekkerScalarToDouble(std::span<const float> hi_lo, std::span<double> out_x) noexcept;

/** Converts double 2-component vectors `(x0, x1)` to interleaved Dekker float4 (`4 * x0.size()` floats). */
void PackDoubleToDekkerBlock2(std::span<const double> x0,
                              std::span<const double> x1,
                              std::span<float> out_x01_hilo) noexcept;

/** Converts interleaved Dekker float4 `(x0_hi, x0_lo, x1_hi, x1_lo)` back to `(out_x0, out_x1)`. */
void UnpackDekkerBlock2ToDouble(std::span<const float> x01_hilo,
                                std::span<double> out_x0,
                                std::span<double> out_x1) noexcept;
}

#endif // !DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_OPS_HPP
