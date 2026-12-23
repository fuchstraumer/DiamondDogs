#include "ClimateGpuRunner.hpp"
#include "ClimateGpuMoisture.hpp"
#include "ClimateGpuOps.hpp"
#include "GpuBicgStabRunner.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>

namespace planet::climate::gpu
{
namespace
{
    constexpr int32_t k_BicgRestartIters = 15;
    constexpr int32_t k_MaxRefinementPasses = 6;

    struct CallbackEnv
    {
        ClimateGpuContext* Ctx;
        GraphicsResource ScalarsBuf;
        GraphicsResource ScalarsReadback;
    };

    bool TickGroupCb(void* user_data, loom::PassGroupKey group);
    bool ReadBicgScalarsCb(void* user_data, std::span<float> dst);
    bool SolveScalarThunk(void* user_data,
                          const ScalarLinearSystem& sys,
                          std::span<const float> rhs,
                          std::span<double> x,
                          const SolverParams& params,
                          bool reuse_hierarchy,
                          SolveStats& out_stats);
    bool SolveBlock2Thunk(void* user_data,
                          const Block2LinearSystem& sys,
                          std::span<const float> rhs0,
                          std::span<const float> rhs1,
                          std::span<double> x0,
                          std::span<double> x1,
                          const SolverParams& params,
                          bool reuse_hierarchy,
                          SolveStats& out_stats);
}

ClimateGpuRunner::ClimateGpuRunner(ClimateGpuContext& context) noexcept :
    ctx{ context }
{
}

SolverBackendHooks ClimateGpuRunner::MakeBackendHooks() noexcept
{
    return SolverBackendHooks
    {
        .UserData = this,
        .SolveScalar = SolveScalarThunk,
        .SolveBlock2 = SolveBlock2Thunk,
    };
}

bool ClimateGpuRunner::SolveScalar(const ScalarLinearSystem& sys,
                                   std::span<const float> rhs,
                                   std::span<double> x,
                                   const SolverParams& params,
                                   bool reuse_hierarchy,
                                   SolveStats& out_stats)
{
    out_stats = SolveStats{};

    if (!ctx.IsReady() || sys.CellCount != ctx.Layout().Config.LevelCells[0])
    {
        out_stats.Status = ClimateError::InvalidArguments;
        return false;
    }

    const ClimateScalarGpuBuffers& bufs = ctx.ScalarBuffers();
    const bool runSetup = !(reuse_hierarchy && scalarSetupValid && lastScalarSys == &sys);

    if (runSetup)
    {
        scalarSetupValid = false;
        lastScalarSys = nullptr;
        PackScalarSystemForGpu(sys,
                               nbr03Scratch,
                               nbr47Scratch,
                               off03Scratch,
                               off47Scratch,
                               activeMaskScratch);

        if (!uploadScalarUniforms(sys, params)
            || !ctx.UploadFloats(bufs.Diag, sys.Diag)
            || !ctx.UploadUints(bufs.Nbr03, nbr03Scratch)
            || !ctx.UploadUints(bufs.Nbr47, nbr47Scratch)
            || !ctx.UploadFloats(bufs.Off03, off03Scratch)
            || !ctx.UploadFloats(bufs.Off47, off47Scratch)
            || !ctx.UploadUints(bufs.ActiveMask, activeMaskScratch))
        {
            out_stats.Status = ClimateError::DidNotConverge;
            return false;
        }
    }

    const size_t n = static_cast<size_t>(sys.CellCount);
    dekkerScratch.resize(n * 2u);
    PackDoubleToDekkerScalar(x, dekkerScratch);

    if (!ctx.UploadFloats(bufs.OuterX, dekkerScratch) || !ctx.UploadFloats(bufs.OuterB, rhs))
    {
        out_stats.Status = ClimateError::DidNotConverge;
        return false;
    }

    const ClimateGpuGraphConfig& gcfg = ctx.Layout().Config;
    const planet::solver::GpuSolverConfig solverCfg
    {
        .LevelCount = gcfg.LevelCount,
        .LevelCells = gcfg.LevelCells,
        .PreSweeps = gcfg.PreSweeps,
        .PostSweeps = gcfg.PostSweeps,
        .CycleKind = gcfg.CycleKind,
        .WCycleStartLevel = gcfg.WCycleStartLevel,
        .BicgRestartIters = k_BicgRestartIters,
        .MaxIterations = params.MaxIterations,
        .RelativeTolerance = params.RelativeTolerance,
        .MaxRefinementPasses = k_MaxRefinementPasses,
        .VerboseStats = params.VerboseStats,
    };

    CallbackEnv env
    {
        .Ctx = &ctx,
        .ScalarsBuf = bufs.BicgScalars,
        .ScalarsReadback = bufs.ScalarsReadback,
    };
    const planet::solver::GpuSolverRunnerCallbacks cbs
    {
        .UserData = &env,
        .TickGroup = TickGroupCb,
        .ReadBicgScalars = ReadBicgScalarsCb,
        .OnIterationComplete = nullptr,
    };

    planet::solver::GpuSolverStats gpuStats{};
    const bool ok = planet::solver::RunGpuBicgStab(solverCfg,
                                                   MakeClimateScalarGroupKeys(),
                                                   ClimateScalarSetupGroup,
                                                   runSetup,
                                                   cbs,
                                                   gpuStats);

    if (runSetup && ok)
    {
        scalarSetupValid = true;
        lastScalarSys = &sys;
    }

    out_stats.Iterations = gpuStats.Iterations;
    out_stats.TrueRelResidual = gpuStats.TrueRelResidual;
    out_stats.SolveTimeMs = gpuStats.SetupMs + gpuStats.SolveMs;

    if (!ok)
    {
        out_stats.Status = ClimateError::DidNotConverge;
        return false;
    }

    if (!ctx.ReadbackFloats(bufs.OuterX, bufs.OuterXReadback, dekkerScratch))
    {
        out_stats.Status = ClimateError::DidNotConverge;
        return false;
    }

    UnpackDekkerScalarToDouble(dekkerScratch, x);
    out_stats.Status = gpuStats.Converged ? ClimateError::Success : ClimateError::DidNotConverge;
    return gpuStats.Converged;
}

bool ClimateGpuRunner::SolveBlock2(const Block2LinearSystem& sys,
                                   std::span<const float> rhs0,
                                   std::span<const float> rhs1,
                                   std::span<double> x0,
                                   std::span<double> x1,
                                   const SolverParams& params,
                                   bool /*reuse_hierarchy*/,
                                   SolveStats& out_stats)
{
    out_stats = SolveStats{};

    if (!ctx.IsReady() || sys.CellCount != ctx.Layout().Config.LevelCells[0])
    {
        out_stats.Status = ClimateError::InvalidArguments;
        return false;
    }

    const ClimateBlock2GpuBuffers& bufs = ctx.Block2Buffers();
    PackBlock2SystemForGpu(sys,
                           diagScratch,
                           nbr03Scratch,
                           nbr47Scratch,
                           off03Scratch,
                           off47Scratch,
                           off11_03Scratch,
                           off11_47Scratch);

    if (!uploadBlock2Uniforms(sys, params)
        || !ctx.UploadFloats(bufs.Diag, diagScratch)
        || !ctx.UploadUints(bufs.Nbr03, nbr03Scratch)
        || !ctx.UploadUints(bufs.Nbr47, nbr47Scratch)
        || !ctx.UploadFloats(bufs.Off00_03, off03Scratch)
        || !ctx.UploadFloats(bufs.Off00_47, off47Scratch)
        || !ctx.UploadFloats(bufs.Off11_03, off11_03Scratch)
        || !ctx.UploadFloats(bufs.Off11_47, off11_47Scratch))
    {
        out_stats.Status = ClimateError::DidNotConverge;
        return false;
    }

    const size_t n = static_cast<size_t>(sys.CellCount);
    dekkerScratch.resize(n * 4u);
    PackDoubleToDekkerBlock2(x0, x1, dekkerScratch);

    rhsInterleavedScratch.resize(n * 2u);

    for (size_t i = 0u; i < n; ++i)
    {
        rhsInterleavedScratch[i * 2u] = rhs0[i];
        rhsInterleavedScratch[i * 2u + 1u] = rhs1[i];
    }

    if (!ctx.UploadFloats(bufs.OuterX, dekkerScratch) || !ctx.UploadFloats(bufs.OuterB, rhsInterleavedScratch))
    {
        out_stats.Status = ClimateError::DidNotConverge;
        return false;
    }

    const ClimateGpuGraphConfig& gcfg = ctx.Layout().Config;
    const planet::solver::GpuSolverConfig solverCfg
    {
        .LevelCount = gcfg.LevelCount,
        .LevelCells = gcfg.LevelCells,
        .PreSweeps = gcfg.PreSweeps,
        .PostSweeps = gcfg.PostSweeps,
        .CycleKind = gcfg.CycleKind,
        .WCycleStartLevel = gcfg.WCycleStartLevel,
        .BicgRestartIters = k_BicgRestartIters,
        .MaxIterations = params.MaxIterations,
        .RelativeTolerance = params.RelativeTolerance,
        .MaxRefinementPasses = k_MaxRefinementPasses,
        .VerboseStats = params.VerboseStats,
    };

    CallbackEnv env
    {
        .Ctx = &ctx,
        .ScalarsBuf = bufs.BicgScalars,
        .ScalarsReadback = bufs.ScalarsReadback,
    };
    const planet::solver::GpuSolverRunnerCallbacks cbs
    {
        .UserData = &env,
        .TickGroup = TickGroupCb,
        .ReadBicgScalars = ReadBicgScalarsCb,
        .OnIterationComplete = nullptr,
    };

    planet::solver::GpuSolverStats gpuStats{};
    const bool ok = planet::solver::RunGpuBicgStab(solverCfg,
                                                   MakeClimateBlock2GroupKeys(),
                                                   ClimateBlock2SetupGroup,
                                                   true,
                                                   cbs,
                                                   gpuStats);

    out_stats.Iterations = gpuStats.Iterations;
    out_stats.TrueRelResidual = gpuStats.TrueRelResidual;
    out_stats.SolveTimeMs = gpuStats.SetupMs + gpuStats.SolveMs;

    if (!ok)
    {
        out_stats.Status = ClimateError::DidNotConverge;
        return false;
    }

    if (!ctx.ReadbackFloats(bufs.OuterX, bufs.OuterXReadback, dekkerScratch))
    {
        out_stats.Status = ClimateError::DidNotConverge;
        return false;
    }

    UnpackDekkerBlock2ToDouble(dekkerScratch, x0, x1);
    out_stats.Status = gpuStats.Converged ? ClimateError::Success : ClimateError::DidNotConverge;
    return gpuStats.Converged;
}

bool ClimateGpuRunner::uploadScalarUniforms(const ScalarLinearSystem& sys, const SolverParams& params)
{
    const ClimateGpuGraphConfig& cfg = ctx.Layout().Config;
    const ClimateScalarGpuBuffers& bufs = ctx.ScalarBuffers();
    const uint32_t flags = sys.ActiveMask.empty() ? 0u : k_ClimateFlagUseActiveMask;
    const float omega = static_cast<float>(params.JacobiOmega);

    for (int32_t level = 0; level < cfg.LevelCount; ++level)
    {
        const ClimateGpuUniforms u = MakeClimateLevelUniforms(cfg,
                                                              level,
                                                              sys.StencilSize,
                                                              flags,
                                                              sys.CoarseOffScale,
                                                              omega);

        if (!ctx.UploadUniform(bufs.Uniforms[static_cast<size_t>(level)], u))
        {
            return false;
        }
    }

    return true;
}

bool ClimateGpuRunner::uploadBlock2Uniforms(const Block2LinearSystem& sys, const SolverParams& params)
{
    return uploadBlock2UniformsRaw(sys.StencilSize,
                                  sys.SharedOffDiagonal,
                                  sys.CoarseOffScale,
                                  static_cast<float>(params.JacobiOmega));
}

bool ClimateGpuRunner::uploadBlock2UniformsRaw(int32_t stencil_size,
                                              bool shared_off,
                                              float coarse_off_scale,
                                              float jacobi_omega)
{
    const ClimateGpuGraphConfig& cfg = ctx.Layout().Config;
    const ClimateBlock2GpuBuffers& bufs = ctx.Block2Buffers();
    const uint32_t flags = shared_off ? k_ClimateFlagSharedOffDiagonal : 0u;

    for (int32_t level = 0; level < cfg.LevelCount; ++level)
    {
        const ClimateGpuUniforms u = MakeClimateLevelUniforms(cfg,
                                                              level,
                                                              stencil_size,
                                                              flags,
                                                              coarse_off_scale,
                                                              jacobi_omega);

        if (!ctx.UploadUniform(bufs.Uniforms[static_cast<size_t>(level)], u))
        {
            return false;
        }
    }

    return true;
}

ClimateResult<MoistureState> ClimateGpuRunner::SolveMoistureLfpmOnGpu(const SphereMeshFV& mesh,
                                                                      const ClimateMask& mask,
                                                                      const ClimateStateM2& base_state,
                                                                      const GenotypeParams& params,
                                                                      const SolverParams& solver_params)
{
    const auto tStart = std::chrono::steady_clock::now();
    const size_t n = static_cast<size_t>(mesh.CellCount);
    const size_t monthlySize = n * static_cast<size_t>(k_LfpmMonthCount);

    if (!ctx.IsReady() || mesh.CellCount != ctx.Layout().Config.LevelCells[0])
    {
        return std::unexpected(ClimateError::InvalidArguments);
    }

    LfpmStaticMeshInputs staticInputs{};
    PackLfpmStaticInputsForGpu(mesh, mask, staticInputs);

    const ClimateMoistureGpuBuffers& moistureBufs = ctx.MoistureBuffers();
    const ClimateBlock2GpuBuffers& b2Bufs = ctx.Block2Buffers();
    const ClimateGpuGraphConfig& gcfg = ctx.Layout().Config;
    const LfpmGpuUniforms initUniforms = MakeLfpmGpuUniforms(mesh, params, 0, gcfg.PartialCount);

    if (!ctx.UploadBytes(moistureBufs.Uniforms, std::span{ reinterpret_cast<const std::byte*>(&initUniforms), sizeof(initUniforms) })
        || !ctx.UploadFloats(moistureBufs.DirSinLat, staticInputs.DirSinLat)
        || !ctx.UploadFloats(moistureBufs.EastElev, staticInputs.EastElev)
        || !ctx.UploadFloats(moistureBufs.NorthMask, staticInputs.NorthMask)
        || !ctx.UploadUints(moistureBufs.EdgeNbr, staticInputs.EdgeNbr)
        || !ctx.UploadFloats(moistureBufs.EdgeLenM, staticInputs.EdgeLenM)
        || !ctx.UploadFloats(moistureBufs.EdgeDistM, staticInputs.EdgeDistM)
        || !ctx.UploadUints(moistureBufs.LapNbr03, staticInputs.LapNbr03)
        || !ctx.UploadUints(moistureBufs.LapNbr47, staticInputs.LapNbr47)
        || !ctx.UploadFloats(moistureBufs.LapGeom03, staticInputs.LapGeom03)
        || !ctx.UploadFloats(moistureBufs.LapGeom47, staticInputs.LapGeom47)
        || !ctx.UploadFloats(moistureBufs.MonthlyTempC, base_state.TempMonthlyC)
        || !ctx.UploadFloats(moistureBufs.MonthlyWindEast, base_state.Winds.WindEast)
        || !ctx.UploadFloats(moistureBufs.MonthlyWindNorth, base_state.Winds.WindNorth)
        || !uploadBlock2UniformsRaw(8, false, 1.0f, static_cast<float>(solver_params.JacobiOmega))
        || !ctx.TickGroup(ClimateLfpmGeomGroup))
    {
        return std::unexpected(ClimateError::DidNotConverge);
    }

    const planet::solver::GpuSolverConfig solverCfg
    {
        .LevelCount = gcfg.LevelCount,
        .LevelCells = gcfg.LevelCells,
        .PreSweeps = gcfg.PreSweeps,
        .PostSweeps = gcfg.PostSweeps,
        .CycleKind = gcfg.CycleKind,
        .WCycleStartLevel = gcfg.WCycleStartLevel,
        .BicgRestartIters = k_BicgRestartIters,
        .MaxIterations = std::max(solver_params.MaxIterations, 120),
        .RelativeTolerance = std::min(solver_params.RelativeTolerance, 1e-5),
        .MaxRefinementPasses = k_MaxRefinementPasses,
        .VerboseStats = solver_params.VerboseStats,
    };

    CallbackEnv env
    {
        .Ctx = &ctx,
        .ScalarsBuf = b2Bufs.BicgScalars,
        .ScalarsReadback = b2Bufs.ScalarsReadback,
    };
    const planet::solver::GpuSolverRunnerCallbacks cbs
    {
        .UserData = &env,
        .TickGroup = TickGroupCb,
        .ReadBicgScalars = ReadBicgScalarsCb,
        .OnIterationComplete = nullptr,
    };

    double maxRelRes = 0.0;
    dekkerScratch.assign(n * 4u, 0.0f);

    for (int32_t m = 0; m < k_LfpmMonthCount; ++m)
    {
        const LfpmGpuUniforms mu = MakeLfpmGpuUniforms(mesh, params, m, gcfg.PartialCount);
        const std::span<const std::byte> muBytes{ reinterpret_cast<const std::byte*>(&mu), sizeof(mu) };

        if (!ctx.WaitForGpu()
            || !ctx.UploadBytes(moistureBufs.Uniforms, muBytes)
            || !ctx.UploadFloats(b2Bufs.OuterX, dekkerScratch)
            || !ctx.TickGroup(ClimateLfpmMonthAssembleGroup))
        {
            return std::unexpected(ClimateError::DidNotConverge);
        }

        planet::solver::GpuSolverStats gpuStats{};

        if (!planet::solver::RunGpuBicgStab(solverCfg,
                                            MakeClimateBlock2GroupKeys(),
                                            ClimateBlock2SetupGroup,
                                            true,
                                            cbs,
                                            gpuStats)
            || !gpuStats.Converged)
        {
            return std::unexpected(ClimateError::DidNotConverge);
        }

        maxRelRes = std::max(maxRelRes, gpuStats.TrueRelResidual);

        if (!ctx.TickGroup(ClimateLfpmMonthPostGroup))
        {
            return std::unexpected(ClimateError::DidNotConverge);
        }
    }

    if (!ctx.TickGroup(ClimateLfpmAnnualGroup))
    {
        return std::unexpected(ClimateError::DidNotConverge);
    }

    MoistureState moisture{};
    moisture.MonthCount = k_LfpmMonthCount;
    moisture.MaxRelResidual = maxRelRes;
    moisture.PrecipMonthlyMS.resize(monthlySize);
    moisture.PrecipMonthlyMYr.resize(monthlySize);
    moisture.EvapMonthlyMS.resize(monthlySize);
    moisture.VapourFluxMonthlyM2S.resize(monthlySize);
    moisture.CloudFluxMonthlyM2S.resize(monthlySize);
    moisture.PrecipAnnualMYr.resize(n);
    moisture.EvapAnnualMYr.resize(n);
    moisture.PetAnnualMYr.resize(n);
    moisture.FloodRainShare.resize(n);
    moisture.SeasonalityIndex.resize(n);
    moisture.AridityIndex.resize(n);

    std::array<float, k_LfpmGlobalStatsCount> globalStats{};

    if (!ctx.ReadbackFloats(moistureBufs.MonthlyPrecipMS, moistureBufs.MonthlyReadback, moisture.PrecipMonthlyMS)
        || !ctx.ReadbackFloats(moistureBufs.MonthlyPrecipMYr, moistureBufs.MonthlyReadback, moisture.PrecipMonthlyMYr)
        || !ctx.ReadbackFloats(moistureBufs.MonthlyEvapMS, moistureBufs.MonthlyReadback, moisture.EvapMonthlyMS)
        || !ctx.ReadbackFloats(moistureBufs.MonthlyVapourFlux, moistureBufs.MonthlyReadback, moisture.VapourFluxMonthlyM2S)
        || !ctx.ReadbackFloats(moistureBufs.MonthlyCloudFlux, moistureBufs.MonthlyReadback, moisture.CloudFluxMonthlyM2S)
        || !ctx.ReadbackFloats(moistureBufs.PrecipAnnualMYr, moistureBufs.AnnualReadback, moisture.PrecipAnnualMYr)
        || !ctx.ReadbackFloats(moistureBufs.EvapAnnualMYr, moistureBufs.AnnualReadback, moisture.EvapAnnualMYr)
        || !ctx.ReadbackFloats(moistureBufs.PetAnnualMYr, moistureBufs.AnnualReadback, moisture.PetAnnualMYr)
        || !ctx.ReadbackFloats(moistureBufs.FloodRainShare, moistureBufs.AnnualReadback, moisture.FloodRainShare)
        || !ctx.ReadbackFloats(moistureBufs.SeasonalityIndex, moistureBufs.AnnualReadback, moisture.SeasonalityIndex)
        || !ctx.ReadbackFloats(moistureBufs.AridityIndex, moistureBufs.AnnualReadback, moisture.AridityIndex)
        || !ctx.ReadbackFloats(moistureBufs.GlobalStats, moistureBufs.StatsReadback, globalStats))
    {
        return std::unexpected(ClimateError::DidNotConverge);
    }

    moisture.PrecipMeanMYr = static_cast<double>(globalStats[0]);
    moisture.PrecipLandMeanMYr = static_cast<double>(globalStats[1]);
    moisture.EvapOceanMeanMYr = static_cast<double>(globalStats[2]);
    moisture.WetShareLandMean = static_cast<double>(globalStats[3]);
    const double totalEvapSum = static_cast<double>(globalStats[4]);
    const double totalNetPrecipSum = static_cast<double>(globalStats[5]);

    if (totalEvapSum > 0.0)
    {
        moisture.WaterBalanceRelErr = std::abs(totalNetPrecipSum - totalEvapSum) / totalEvapSum;
    }

    const auto tEnd = std::chrono::steady_clock::now();
    moisture.SolveTimeMs = std::chrono::duration<double, std::milli>(tEnd - tStart).count();
    return moisture;
}

namespace
{
    bool TickGroupCb(void* user_data, loom::PassGroupKey group)
    {
        CallbackEnv& env = *static_cast<CallbackEnv*>(user_data);
        return env.Ctx->TickGroup(group);
    }

    bool ReadBicgScalarsCb(void* user_data, std::span<float> dst)
    {
        CallbackEnv& env = *static_cast<CallbackEnv*>(user_data);
        return env.Ctx->ReadbackFloats(env.ScalarsBuf, env.ScalarsReadback, dst);
    }

    bool SolveScalarThunk(void* user_data,
                          const ScalarLinearSystem& sys,
                          std::span<const float> rhs,
                          std::span<double> x,
                          const SolverParams& params,
                          bool reuse_hierarchy,
                          SolveStats& out_stats)
    {
        ClimateGpuRunner& runner = *static_cast<ClimateGpuRunner*>(user_data);
        return runner.SolveScalar(sys, rhs, x, params, reuse_hierarchy, out_stats);
    }

    bool SolveBlock2Thunk(void* user_data,
                          const Block2LinearSystem& sys,
                          std::span<const float> rhs0,
                          std::span<const float> rhs1,
                          std::span<double> x0,
                          std::span<double> x1,
                          const SolverParams& params,
                          bool reuse_hierarchy,
                          SolveStats& out_stats)
    {
        ClimateGpuRunner& runner = *static_cast<ClimateGpuRunner*>(user_data);
        return runner.SolveBlock2(sys, rhs0, rhs1, x0, x1, params, reuse_hierarchy, out_stats);
    }
}
}
