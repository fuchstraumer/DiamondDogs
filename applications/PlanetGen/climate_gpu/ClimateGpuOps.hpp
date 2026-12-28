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

/** Resizes `out_packed` to 4 values per cell and writes source k to value k of each cell. */
void InterleaveFour(const std::array<std::span<const float>, 4>& sources, std::vector<float>& out_packed);
void InterleaveFour(const std::array<std::span<const int32_t>, 4>& sources, std::vector<uint32_t>& out_packed);

/** Interleaves four Laplacian neighbours and weights per cell. A neighbour that is not a cell becomes the cell itself with weight 0. */
void InterleaveLaplacian(std::span<const std::vector<int32_t>, 4> neighbors,
                         std::span<const std::vector<float>, 4> weights,
                         std::vector<uint32_t>& out_neighbors,
                         std::vector<float>& out_weights);
}

#endif // !DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_OPS_HPP
