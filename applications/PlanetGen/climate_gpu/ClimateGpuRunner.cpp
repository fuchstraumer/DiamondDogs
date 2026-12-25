#include "ClimateGpuRunner.hpp"
#include "AnalyticRadiation.hpp"
#include "AtmosphereWinds.hpp"
#include "ClimateGpuEnergyWinds.hpp"
#include "ClimateGpuMoisture.hpp"
#include "ClimateGpuOps.hpp"
#include "GpuBicgStabRunner.hpp"
#include "Insolation.hpp"
#include "OceanCirculation.hpp"
#include "ClimateConstants.hpp"
#include "SeasonalEbm.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>

namespace planet::climate::gpu
{
namespace
{
    constexpr int32_t k_BicgRestartIters = 15;
    constexpr int32_t k_MaxRefinementPasses = 6;
    constexpr int32_t k_MaxPicardIters = 8;
    constexpr double k_InexactPicardTol = 1e-4;
    constexpr double k_AlbedoRelax = 0.5;
    constexpr double k_IceDeltaTol = 0.005;
    constexpr double k_TempDeltaTolK = 0.15;
    constexpr float k_InvSecondsPerDay = 1.0f / 86400.0f;
    constexpr int32_t k_FloatLanes = 8;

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
    void BuildMonthlyRingInsolationForGpu(const InsolationHarmonics& harmonics,
                                          std::vector<float>& out_ring_q_monthly);
    [[nodiscard]] bool UploadEwUniforms(ClimateGpuContext& ctx, const ClimateEnergyWindsUniforms& u);
    void ScaleUpwellingMDayToMS(std::span<const float> m_day,
                                std::span<float> out_ms,
                                double& out_max_m_day) noexcept;
    void UnpackAnnualWindF2(std::span<const float> packed_f2,
                            std::span<float> out_east,
                            std::span<float> out_north) noexcept;
    [[nodiscard]] double ComputeMeanEffectiveDiffusivity(const GenotypeParams& params,
                                                         std::span<const float> t0_c) noexcept;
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
    return uploadScalarUniformsRaw(sys.StencilSize,
                                   !sys.ActiveMask.empty(),
                                   sys.CoarseOffScale,
                                   static_cast<float>(params.JacobiOmega),
                                   false);
}

bool ClimateGpuRunner::uploadScalarUniformsRaw(int32_t stencil_size,
                                               bool use_active_mask,
                                               float coarse_off_scale,
                                               float jacobi_omega,
                                               bool use_alu_healpix)
{
    const ClimateGpuGraphConfig& cfg = ctx.Layout().Config;
    const ClimateScalarGpuBuffers& bufs = ctx.ScalarBuffers();
    const uint32_t baseFlags = use_active_mask ? k_ClimateFlagUseActiveMask : 0u;

    for (int32_t level = 0; level < cfg.LevelCount; ++level)
    {
        uint32_t flags = baseFlags;

        if (use_alu_healpix && stencil_size == 8)
        {
            if (level == 0)
            {
                flags |= k_ClimateFlagAluHealpixNbr;
            }
            else if (level == 1)
            {
                flags |= k_ClimateFlagFineAluHealpixNbr;
            }
        }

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

bool ClimateGpuRunner::uploadBlock2Uniforms(const Block2LinearSystem& sys, const SolverParams& params)
{
    return uploadBlock2UniformsRaw(sys.StencilSize,
                                  sys.SharedOffDiagonal,
                                  sys.CoarseOffScale,
                                  static_cast<float>(params.JacobiOmega),
                                  false);
}

bool ClimateGpuRunner::uploadBlock2UniformsRaw(int32_t stencil_size,
                                              bool shared_off,
                                              float coarse_off_scale,
                                              float jacobi_omega,
                                              bool use_alu_healpix)
{
    const ClimateGpuGraphConfig& cfg = ctx.Layout().Config;
    const ClimateBlock2GpuBuffers& bufs = ctx.Block2Buffers();
    const uint32_t baseFlags = shared_off ? k_ClimateFlagSharedOffDiagonal : 0u;

    for (int32_t level = 0; level < cfg.LevelCount; ++level)
    {
        uint32_t flags = baseFlags;

        if (use_alu_healpix && stencil_size == 8)
        {
            if (level == 0)
            {
                flags |= k_ClimateFlagAluHealpixNbr;
            }
            else if (level == 1)
            {
                flags |= k_ClimateFlagFineAluHealpixNbr;
            }
        }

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
    return runMoistureLfpmOnGpu(mesh, mask, &base_state, params, solver_params);
}

ClimateResult<ClimateStateM3> ClimateGpuRunner::SolveGlobalClimateM3OnGpu(const SphereMeshFV& mesh,
                                                                          const ClimateMask& mask,
                                                                          const GenotypeParams& params,
                                                                          const SolverParams& solver_params)
{
    ClimateResult<ClimateStateM3> pass1 = solveGlobalClimateM3SinglePassOnGpu(mesh, mask, params, solver_params);

    if (!pass1.has_value())
    {
        return pass1;
    }

    if (params.Biosphere != BiosphereMode::None && params.Fidelity != FidelityTier::Fast)
    {
        const ClimateConstants pc = MakeClimateConstants(params);
        const RadiationParams rad = MakeRadiationParams(pc, params);
        const ClimateMask coupledMask = BuildCoupledBiosphereMask(mask, *pass1, rad, params);
        return solveGlobalClimateM3SinglePassOnGpu(mesh, coupledMask, params, solver_params);
    }

    return pass1;
}

ClimateResult<ClimateStateM3> ClimateGpuRunner::solveGlobalClimateM3SinglePassOnGpu(
    const SphereMeshFV& mesh,
    const ClimateMask& mask,
    const GenotypeParams& params,
    const SolverParams& solver_params)
{
    const auto tM2Start = std::chrono::steady_clock::now();
    const size_t n = static_cast<size_t>(mesh.CellCount);
    const size_t monthlySize = n * static_cast<size_t>(k_EwMonthCount);

    if (params.Fidelity == FidelityTier::Deep)
    {
        return std::unexpected(ClimateError::NotImplemented);
    }

    if (params.Fidelity == FidelityTier::Invalid)
    {
        return std::unexpected(ClimateError::InvalidArguments);
    }

    if (!ctx.IsReady()
        || mesh.CellCount != ctx.Layout().Config.LevelCells[0]
        || mask.ElevKm.size() != n
        || mask.ConnectedOcean.size() != n
        || mask.FloodedLake.size() != n)
    {
        return std::unexpected(ClimateError::InvalidDimensions);
    }

    const bool fastMode = (params.Fidelity == FidelityTier::Fast);
    const int32_t maxPicardIters = fastMode ? 3 : k_MaxPicardIters;

    scalarSetupValid = false;
    lastScalarSys = nullptr;

    // A1: exact daily-mean insolation harmonics & 12x5 ring weights (< 1 ms on CPU).
    ClimateResult<InsolationHarmonics> harmRes = ComputeInsolationHarmonics(mesh, params, 365);

    if (!harmRes.has_value())
    {
        return std::unexpected(harmRes.error());
    }

    ClimateEnergyWindsRingWeights ringWeights{};

    if (!BuildClimateRingWeights(*harmRes, ringWeights))
    {
        return std::unexpected(ClimateError::InvalidDimensions);
    }

    ClimateEnergyWindsStaticInputs staticInputs{};
    PackClimateEnergyWindsStaticInputs(mesh, mask, staticInputs);

    std::vector<float> surfacePropsF2;
    PackClimateSurfaceProps(mask, params, surfacePropsF2);

    ClimateEnergyWindsUniforms ewU = MakeClimateEnergyWindsUniforms(mesh, params);

    const ClimateEnergyWindsGpuBuffers& ewBufs = ctx.EnergyWindsBuffers();
    const ClimateScalarGpuBuffers& sBufs = ctx.ScalarBuffers();
    const ClimateBlock2GpuBuffers& b2Bufs = ctx.Block2Buffers();
    const ClimateMoistureGpuBuffers& mBufs = ctx.MoistureBuffers();
    const ClimateGpuGraphConfig& gcfg = ctx.Layout().Config;

    std::vector<float> tidalQ;

    if (harmRes->TidalQ.size() == n)
    {
        tidalQ = harmRes->TidalQ;
    }
    else
    {
        tidalQ.assign(n, 0.0f);
    }

    if (!ctx.WaitForGpu()
        || !UploadEwUniforms(ctx, ewU)
        || !ctx.UploadFloats(ewBufs.CellDirSinLat, staticInputs.CellDirSinLat)
        || !ctx.UploadFloats(ewBufs.CellBasisEast, staticInputs.CellBasisEast)
        || !ctx.UploadFloats(ewBufs.CellBasisNorth, staticInputs.CellBasisNorth)
        || !ctx.UploadUints(ewBufs.CellRingIdx, staticInputs.CellRingIdx)
        || !ctx.UploadUints(ewBufs.CellMaskFlags, staticInputs.CellMaskFlags)
        || !ctx.UploadFloats(ewBufs.SurfaceProps, surfacePropsF2)
        || !ctx.UploadUints(ewBufs.EdgeNbr, staticInputs.EdgeNbr)
        || !ctx.UploadFloats(ewBufs.EdgeLenM, staticInputs.EdgeLenM)
        || !ctx.UploadFloats(ewBufs.EdgeDistM, staticInputs.EdgeDistM)
        || !ctx.UploadFloats(ewBufs.EdgeGeom, staticInputs.EdgeGeom)
        || !ctx.UploadFloats(ewBufs.EdgeNormX, staticInputs.EdgeNormX)
        || !ctx.UploadFloats(ewBufs.EdgeNormY, staticInputs.EdgeNormY)
        || !ctx.UploadFloats(ewBufs.EdgeNormZ, staticInputs.EdgeNormZ)
        || !ctx.UploadUints(ewBufs.LapNbr03, staticInputs.LapNbr03)
        || !ctx.UploadUints(ewBufs.LapNbr47, staticInputs.LapNbr47)
        || !ctx.UploadFloats(ewBufs.LapGeom03, staticInputs.LapGeom03)
        || !ctx.UploadFloats(ewBufs.LapGeom47, staticInputs.LapGeom47)
        || !ctx.UploadFloats(ewBufs.RingW0, ringWeights.W0)
        || !ctx.UploadFloats(ewBufs.RingW1Re, ringWeights.W1Re)
        || !ctx.UploadFloats(ewBufs.RingW1Im, ringWeights.W1Im)
        || !ctx.UploadFloats(ewBufs.RingW2Re, ringWeights.W2Re)
        || !ctx.UploadFloats(ewBufs.RingW2Im, ringWeights.W2Im)
        || !ctx.UploadFloats(ewBufs.TidalQ, tidalQ)
        || !ctx.UploadUints(ewBufs.RingStart, staticInputs.RingStart)
        || !ctx.UploadUints(ewBufs.RingCells, staticInputs.RingCells)
        || !ctx.UploadFloats(ewBufs.RingSinLat, staticInputs.RingSinLat)
        || !ctx.UploadUints(ewBufs.LonBinStart, staticInputs.LonBinStart)
        || !ctx.UploadUints(ewBufs.LonBinCells, staticInputs.LonBinCells)
        || !ctx.UploadFloats(ewBufs.CellLonFracLat, staticInputs.CellLonFracLat))
    {
        return std::unexpected(ClimateError::DidNotConverge);
    }

    // A2: initial Picard state & initial zonal geostrophic winds on GPU.
    if (!ctx.TickGroup(ClimateEwInitGroup))
    {
        return std::unexpected(ClimateError::DidNotConverge);
    }

    CallbackEnv scalarEnv
    {
        .Ctx = &ctx,
        .ScalarsBuf = sBufs.BicgScalars,
        .ScalarsReadback = sBufs.ScalarsReadback,
    };
    const planet::solver::GpuSolverRunnerCallbacks scalarCbs
    {
        .UserData = &scalarEnv,
        .TickGroup = TickGroupCb,
        .ReadBicgScalars = ReadBicgScalarsCb,
        .OnIterationComplete = nullptr,
    };

    CallbackEnv block2Env
    {
        .Ctx = &ctx,
        .ScalarsBuf = b2Bufs.BicgScalars,
        .ScalarsReadback = b2Bufs.ScalarsReadback,
    };
    const planet::solver::GpuSolverRunnerCallbacks block2Cbs
    {
        .UserData = &block2Env,
        .TickGroup = TickGroupCb,
        .ReadBicgScalars = ReadBicgScalarsCb,
        .OnIterationComplete = nullptr,
    };

    // A3: initial Bhatnagar (2026) two-layer dynamical slab ocean on GPU (zero linear solves).
    ewU.OceanInitMode = 1.0f;

    if (!ctx.WaitForGpu()
        || !UploadEwUniforms(ctx, ewU)
        || !ctx.TickGroup(ClimateOceanSlabGroup))
    {
        return std::unexpected(ClimateError::DidNotConverge);
    }

    ewU.OceanInitMode = 0.0f;

    // A4-A5: GPU-resident under-relaxed Picard loop on albedo & per-cell moist diffusivity.
    if (!ctx.WaitForGpu()
        || !uploadScalarUniformsRaw(8, false, 0.5f, static_cast<float>(solver_params.JacobiOmega), true)
        || !uploadBlock2UniformsRaw(8, true, 0.5f, static_cast<float>(solver_params.JacobiOmega), true))
    {
        return std::unexpected(ClimateError::DidNotConverge);
    }

    double prevMeanIce = params.IceStartCold ? 1.0 : 0.0;
    bool runFinalTightPass = false;
    int32_t picardIters = 0;
    std::array<float, k_EwWindScalarsCount> windScalars{};

    for (int32_t pass = 0; pass < maxPicardIters; ++pass)
    {
        picardIters = pass + 1;
        const bool isFinalTightPass = runFinalTightPass || (pass + 1 == maxPicardIters);
        const double passTol = isFinalTightPass
            ? solver_params.RelativeTolerance
            : std::max(solver_params.RelativeTolerance, k_InexactPicardTol);

        ewU.AlbedoRelax = (pass == 0) ? 1.0f : static_cast<float>(k_AlbedoRelax);
        ewU.Harmonic = 1.0f;

        if (!ctx.WaitForGpu()
            || !UploadEwUniforms(ctx, ewU)
            || !ctx.TickGroup(ClimateInsolationGroup)
            || !ctx.TickGroup(ClimateOceanSlabGroup)
            || !ctx.TickGroup(ClimateEbmPrepGroup)
            || !ctx.TickGroup(ClimateEbmAssembleScalarGroup))
        {
            return std::unexpected(ClimateError::DidNotConverge);
        }

        const planet::solver::GpuSolverConfig ebmCfg
        {
            .LevelCount = gcfg.LevelCount,
            .LevelCells = gcfg.LevelCells,
            .PreSweeps = gcfg.PreSweeps,
            .PostSweeps = gcfg.PostSweeps,
            .CycleKind = gcfg.CycleKind,
            .WCycleStartLevel = gcfg.WCycleStartLevel,
            .BicgRestartIters = k_BicgRestartIters,
            .MaxIterations = solver_params.MaxIterations,
            .RelativeTolerance = passTol,
            .MaxRefinementPasses = k_MaxRefinementPasses,
            .VerboseStats = solver_params.VerboseStats,
        };

        planet::solver::GpuSolverStats t0Stats{};

        if (!planet::solver::RunGpuBicgStab(ebmCfg,
                                            MakeClimateScalarGroupKeys(),
                                            ClimateScalarSetupGroup,
                                            true,
                                            scalarCbs,
                                            t0Stats)
            || !t0Stats.Converged
            || !ctx.TickGroup(ClimateEbmStoreT0Group))
        {
            return std::unexpected(ClimateError::DidNotConverge);
        }

        if (!IsLockedToStar(params.Spin, params.TidalLock))
        {
            planet::solver::GpuSolverStats t1Stats{};

            if (!ctx.TickGroup(ClimateEbmAssembleBlock2Group)
                || !planet::solver::RunGpuBicgStab(ebmCfg,
                                                   MakeClimateBlock2GroupKeys(),
                                                   ClimateBlock2SetupGroup,
                                                   true,
                                                   block2Cbs,
                                                   t1Stats)
                || !t1Stats.Converged
                || !ctx.TickGroup(ClimateEbmStoreT1Group))
            {
                return std::unexpected(ClimateError::DidNotConverge);
            }

            if (!fastMode)
            {
                ewU.Harmonic = 2.0f;
                planet::solver::GpuSolverStats t2Stats{};

                if (!ctx.WaitForGpu()
                    || !UploadEwUniforms(ctx, ewU)
                    || !ctx.TickGroup(ClimateEbmAssembleBlock2Group)
                    || !planet::solver::RunGpuBicgStab(ebmCfg,
                                                       MakeClimateBlock2GroupKeys(),
                                                       ClimateBlock2SetupGroup,
                                                       true,
                                                       block2Cbs,
                                                       t2Stats)
                    || !t2Stats.Converged
                    || !ctx.TickGroup(ClimateEbmStoreT2Group))
                {
                    return std::unexpected(ClimateError::DidNotConverge);
                }
            }
        }

        if (!ctx.TickGroup(ClimateMonthlyTempGroup)
            || !ctx.TickGroup(ClimateAlbedoUpdateGroup)
            || !ctx.ReadbackFloats(ewBufs.EwWindScalars, ewBufs.WindScalarsReadback, windScalars))
        {
            return std::unexpected(ClimateError::DidNotConverge);
        }

        const double curMeanIce = static_cast<double>(windScalars[2]);
        const double maxDeltaT0 = static_cast<double>(windScalars[3]);
        const bool converged = (pass >= 2)
            && (std::abs(curMeanIce - prevMeanIce) < k_IceDeltaTol)
            && (maxDeltaT0 < k_TempDeltaTolK);

        if (isFinalTightPass)
        {
            if (converged)
            {
                break;
            }
        }
        else if (converged)
        {
            runFinalTightPass = true;
        }

        prevMeanIce = curMeanIce;
    }

    // A7: 12 monthly ITCZ, conservative zonal momentum, and collapsed 1-scalar Matsuno-Gill winds on GPU.
    // Assemble the Matsuno-Gill operator ONCE per planet and share its MG hierarchy across all 12 months.
    if (!ctx.WaitForGpu()
        || !uploadScalarUniformsRaw(8, false, 0.5f, static_cast<float>(solver_params.JacobiOmega), true)
        || !ctx.TickGroup(ClimateMatsunoGillAssembleGroup))
    {
        return std::unexpected(ClimateError::DidNotConverge);
    }

    const planet::solver::GpuSolverConfig mgCfg
    {
        .LevelCount = gcfg.LevelCount,
        .LevelCells = gcfg.LevelCells,
        .PreSweeps = gcfg.PreSweeps,
        .PostSweeps = gcfg.PostSweeps,
        .CycleKind = gcfg.CycleKind,
        .WCycleStartLevel = gcfg.WCycleStartLevel,
        .BicgRestartIters = k_BicgRestartIters,
        .MaxIterations = std::max(solver_params.MaxIterations, 100),
        .RelativeTolerance = std::min(solver_params.RelativeTolerance, 1e-6),
        .MaxRefinementPasses = k_MaxRefinementPasses,
        .VerboseStats = solver_params.VerboseStats,
    };

    const int32_t windMonthLimit = fastMode ? 1 : k_EwMonthCount;

    for (int32_t m = 0; m < windMonthLimit; ++m)
    {
        ewU.MonthIndex = static_cast<uint32_t>(m);

        if (!ctx.WaitForGpu()
            || !UploadEwUniforms(ctx, ewU)
            || !ctx.TickGroup(ClimateWindsMonthPrepGroup))
        {
            return std::unexpected(ClimateError::DidNotConverge);
        }

        planet::solver::GpuSolverStats mgStats{};

        if (!planet::solver::RunGpuBicgStab(mgCfg,
                                            MakeClimateScalarGroupKeys(),
                                            ClimateScalarSetupGroup,
                                            m == 0,
                                            scalarCbs,
                                            mgStats)
            || !mgStats.Converged
            || !ctx.TickGroup(ClimateWindsMonthPostGroup))
        {
            return std::unexpected(ClimateError::DidNotConverge);
        }
    }

    // A9: outer refresh of the two-layer dynamical slab ocean with the converged monthly winds,
    // followed by one final T0 solve so SST matches the converged Matsuno-Gill winds and ocean heat flux.
    if (!fastMode)
    {
        ewU.OceanInitMode = 0.0f;

        if (!ctx.WaitForGpu()
            || !UploadEwUniforms(ctx, ewU)
            || !ctx.TickGroup(ClimateAnnualRingMeanGroup)
            || !ctx.TickGroup(ClimateOceanSlabGroup)
            || !ctx.TickGroup(ClimateEbmPrepGroup)
            || !ctx.TickGroup(ClimateEbmAssembleScalarGroup))
        {
            return std::unexpected(ClimateError::DidNotConverge);
        }

        const planet::solver::GpuSolverConfig finalT0Cfg
        {
            .LevelCount = gcfg.LevelCount,
            .LevelCells = gcfg.LevelCells,
            .PreSweeps = gcfg.PreSweeps,
            .PostSweeps = gcfg.PostSweeps,
            .CycleKind = gcfg.CycleKind,
            .WCycleStartLevel = gcfg.WCycleStartLevel,
            .BicgRestartIters = k_BicgRestartIters,
            .MaxIterations = solver_params.MaxIterations,
            .RelativeTolerance = solver_params.RelativeTolerance,
            .MaxRefinementPasses = k_MaxRefinementPasses,
            .VerboseStats = solver_params.VerboseStats,
        };
        planet::solver::GpuSolverStats finalT0Stats{};

        if (!planet::solver::RunGpuBicgStab(finalT0Cfg,
                                            MakeClimateScalarGroupKeys(),
                                            ClimateScalarSetupGroup,
                                            true,
                                            scalarCbs,
                                            finalT0Stats)
            || !finalT0Stats.Converged
            || !ctx.TickGroup(ClimateEbmStoreT0Group)
            || !ctx.TickGroup(ClimateMonthlyTempGroup))
        {
            return std::unexpected(ClimateError::DidNotConverge);
        }
    }

    const auto tM2GpuDone = std::chrono::steady_clock::now();

    // M3: run 12-month LFPM directly on GPU-resident MonthlyTempC / MonthlyWindEast / MonthlyWindNorth.
    ClimateResult<MoistureState> moistureRes = runMoistureLfpmOnGpu(mesh, mask, nullptr, params, solver_params);

    if (!moistureRes.has_value())
    {
        return std::unexpected(moistureRes.error());
    }

    // Final one-time readback of M2 outputs for ClimateIo & --verify-cpu.
    ClimateStateM2 base{};
    base.Order = mesh.Order;
    base.CellCount = mesh.CellCount;
    base.DxKm = mesh.DxM * 0.001;
    base.PicardIterations = picardIters;
    base.T0C.resize(n);
    base.TempMeanC.resize(n);
    base.TempAmpC.resize(n);
    base.TempMonthlyC.resize(monthlySize);
    base.SeaIceFrac.resize(n);
    base.CloudFracMean.resize(n);
    base.OlrMeanWM2.resize(n);
    base.Ocean.MixedLayerDepthM = std::max(params.OceanMixedLayerM, 10.0);
    base.Ocean.DeepLayerDepthM = 3.0 * base.Ocean.MixedLayerDepthM;
    base.Ocean.DeepTempC.resize(n);
    base.Ocean.OceanHeatFluxWM2.resize(n);
    base.Ocean.UpwellingMS.resize(n);
    base.Winds.MonthCount = k_EwMonthCount;
    base.Winds.HadleyWidthDeg = ComputeHadleyWidthDeg(params.RotationRateRadS);
    base.Winds.BandCount = ComputeBandCount(params.RotationRateRadS);
    base.Winds.WindEast.resize(monthlySize);
    base.Winds.WindNorth.resize(monthlySize);
    base.Winds.ItczLatDeg.resize(monthlySize);
    base.Winds.AnnualWindEast.resize(n);
    base.Winds.AnnualWindNorth.resize(n);
    base.Winds.AnnualSurfaceTauEast.resize(n);
    base.Winds.AnnualSurfaceTauNorth.resize(n);

    std::vector<float> upwellingMDay(n);
    std::vector<float> annualWindF2(n * 2u);
    std::vector<float> annualSurfaceTauF2(n * 2u);
    std::array<float, 8> oceanStats{};

    if (!ctx.ReadbackFloats(ewBufs.EwT0, mBufs.AnnualReadback, base.T0C)
        || !ctx.ReadbackFloats(ewBufs.TempMeanC, mBufs.AnnualReadback, base.TempMeanC)
        || !ctx.ReadbackFloats(ewBufs.TempAmpC, mBufs.AnnualReadback, base.TempAmpC)
        || !ctx.ReadbackFloats(ewBufs.SeaIceFrac, mBufs.AnnualReadback, base.SeaIceFrac)
        || !ctx.ReadbackFloats(ewBufs.CloudFracMean, mBufs.AnnualReadback, base.CloudFracMean)
        || !ctx.ReadbackFloats(ewBufs.OlrMeanWM2, mBufs.AnnualReadback, base.OlrMeanWM2)
        || !ctx.ReadbackFloats(ewBufs.OceanDeepT, mBufs.AnnualReadback, base.Ocean.DeepTempC)
        || !ctx.ReadbackFloats(ewBufs.OceanHeatFlux, mBufs.AnnualReadback, base.Ocean.OceanHeatFluxWM2)
        || !ctx.ReadbackFloats(ewBufs.OceanStats, ewBufs.OceanStatsReadback, oceanStats)
        || !ctx.ReadbackFloats(ewBufs.UpwellingMDay, mBufs.AnnualReadback, upwellingMDay)
        || !ctx.ReadbackFloats(ewBufs.EwAnnualWind, ewBufs.CellF2Readback, annualWindF2)
        || !ctx.ReadbackFloats(ewBufs.EwAnnualSurfaceTau, ewBufs.CellF2Readback, annualSurfaceTauF2)
        || !ctx.ReadbackFloats(mBufs.MonthlyTempC, mBufs.MonthlyReadback, base.TempMonthlyC)
        || !ctx.ReadbackFloats(mBufs.MonthlyWindEast, mBufs.MonthlyReadback, base.Winds.WindEast)
        || !ctx.ReadbackFloats(mBufs.MonthlyWindNorth, mBufs.MonthlyReadback, base.Winds.WindNorth)
        || !ctx.ReadbackFloats(ewBufs.EwItczMonthly, mBufs.MonthlyReadback, base.Winds.ItczLatDeg))
    {
        return std::unexpected(ClimateError::DidNotConverge);
    }

    const ClimateConstants pc = MakeClimateConstants(params);
    base.TempSeaLevelC = base.T0C;
    base.EffectiveDiffusivityD = ComputeMeanEffectiveDiffusivity(params, base.T0C);
    ScaleUpwellingMDayToMS(upwellingMDay, base.Ocean.UpwellingMS, base.Ocean.UpwellingMaxMDay);
    UnpackAnnualWindF2(annualWindF2, base.Winds.AnnualWindEast, base.Winds.AnnualWindNorth);
    UnpackAnnualWindF2(annualSurfaceTauF2,
                       base.Winds.AnnualSurfaceTauEast,
                       base.Winds.AnnualSurfaceTauNorth);
    ComputeWindStress(mesh,
                      mask.ConnectedOcean,
                      base.Winds.AnnualWindEast,
                      base.Winds.AnnualWindNorth,
                      pc.RhoAirKgM3,
                      base.Ocean.WindStressEast,
                      base.Ocean.WindStressNorth);
    ComputeMeridionalOhtProfile(mesh,
                                mask.ConnectedOcean,
                                base.Ocean.OceanHeatFluxWM2,
                                base.Ocean.MeridionalOhtPW,
                                base.Ocean.PeakMeridionalOhtPW);
    double fluxSum = 0.0;
    double olrSum = 0.0;

    for (size_t i = 0u; i < n; ++i)
    {
        fluxSum += static_cast<double>(base.Ocean.OceanHeatFluxWM2[i]);
        olrSum += static_cast<double>(base.OlrMeanWM2[i]);
    }

    base.Ocean.MocOhtPW = static_cast<double>(oceanStats[2]);
    base.Ocean.HeatFluxMeanWM2 = fluxSum / static_cast<double>(n);
    const double meanOlr = olrSum / static_cast<double>(n);
    base.BondAlbedo = std::clamp(1.0 - meanOlr / std::max(pc.MeanInsolationQ, 1.0), 0.0, 1.0);
    base.Ledger.NonDim = pc.NonDim;
    base.Ledger.NetTorque = ComputeGlobalNetTorque(mesh, base.Winds.AnnualSurfaceTauEast);
    base.Ledger.WaterBalanceRelErr = moistureRes->WaterBalanceRelErr;
    base.SolveTimeMs = std::chrono::duration<double, std::milli>(tM2GpuDone - tM2Start).count();

    ClimateStateM3 fullState{};
    fullState.Base = std::move(base);
    fullState.Moisture = std::move(*moistureRes);
    return fullState;
}

ClimateResult<MoistureState> ClimateGpuRunner::runMoistureLfpmOnGpu(const SphereMeshFV& mesh,
                                                                    const ClimateMask& mask,
                                                                    const ClimateStateM2* base_state,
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

    const ClimateResult<InsolationHarmonics> harmRes = ComputeInsolationHarmonics(mesh, params, 365);

    if (!harmRes.has_value())
    {
        return std::unexpected(harmRes.error());
    }

    std::vector<float> ringQMonthly;
    BuildMonthlyRingInsolationForGpu(*harmRes, ringQMonthly);

    const ClimateMoistureGpuBuffers& moistureBufs = ctx.MoistureBuffers();
    const ClimateBlock2GpuBuffers& b2Bufs = ctx.Block2Buffers();
    const ClimateGpuGraphConfig& gcfg = ctx.Layout().Config;
    const LfpmGpuUniforms initUniforms = MakeLfpmGpuUniforms(mesh, params, 0, gcfg.PartialCount);

    if (!ctx.WaitForGpu()
        || !ctx.UploadBytes(moistureBufs.Uniforms, std::span{ reinterpret_cast<const std::byte*>(&initUniforms), sizeof(initUniforms) })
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
        || !ctx.UploadFloats(moistureBufs.RingQMonthly, ringQMonthly))
    {
        return std::unexpected(ClimateError::DidNotConverge);
    }

    if (base_state != nullptr)
    {
        if (!ctx.UploadFloats(moistureBufs.MonthlyTempC, base_state->TempMonthlyC)
            || !ctx.UploadFloats(moistureBufs.MonthlyWindEast, base_state->Winds.WindEast)
            || !ctx.UploadFloats(moistureBufs.MonthlyWindNorth, base_state->Winds.WindNorth))
        {
            return std::unexpected(ClimateError::DidNotConverge);
        }
    }

    if (!uploadBlock2UniformsRaw(8, false, 1.0f, static_cast<float>(solver_params.JacobiOmega), true)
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
        .MaxIterations = std::max(solver_params.MaxIterations, 160),
        .RelativeTolerance = std::min(solver_params.RelativeTolerance, 1e-6),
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
    const int32_t moistureMonthLimit = (params.Fidelity == FidelityTier::Fast) ? 1 : k_LfpmMonthCount;

    for (int32_t m = 0; m < moistureMonthLimit; ++m)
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

    void BuildMonthlyRingInsolationForGpu(const InsolationHarmonics& harmonics,
                                          std::vector<float>& out_ring_q_monthly)
    {
        const int32_t ringCount = harmonics.RingCount;
        const int32_t sampleCount = harmonics.SamplesPerYear;
        const size_t tableSize = static_cast<size_t>(ringCount) * static_cast<size_t>(k_LfpmMonthCount);
        out_ring_q_monthly.assign(tableSize, 0.0f);

        if (ringCount <= 0 || sampleCount <= 0 || harmonics.DailyQ.empty())
        {
            return;
        }

        const double invSamples = 1.0 / static_cast<double>(sampleCount);
        const size_t nSamples = static_cast<size_t>(sampleCount);

        for (int32_t r = 0; r < ringCount; ++r)
        {
            const size_t rowBase = static_cast<size_t>(r) * nSamples;
            const size_t outBase = static_cast<size_t>(r) * static_cast<size_t>(k_LfpmMonthCount);
            std::array<double, k_LfpmMonthCount> accum{};

            for (size_t s = 0u; s < nSamples; ++s)
            {
                const double u = static_cast<double>(s) * invSamples;
                const double mf = u * 12.0;
                const int32_t m0 = static_cast<int32_t>(std::floor(mf)) % k_LfpmMonthCount;
                const int32_t m1 = (m0 + 1) % k_LfpmMonthCount;
                const double frac = mf - std::floor(mf);
                const double q = static_cast<double>(harmonics.DailyQ[rowBase + s]) * invSamples;
                accum[static_cast<size_t>(m0)] += (1.0 - frac) * q;
                accum[static_cast<size_t>(m1)] += frac * q;
            }

            for (size_t m = 0u; m < static_cast<size_t>(k_LfpmMonthCount); ++m)
            {
                out_ring_q_monthly[outBase + m] = static_cast<float>(12.0 * accum[m]);
            }
        }
    }

    bool UploadEwUniforms(ClimateGpuContext& ctx, const ClimateEnergyWindsUniforms& u)
    {
        const std::span<const std::byte> bytes{ reinterpret_cast<const std::byte*>(&u), sizeof(u) };
        return ctx.UploadBytes(ctx.EnergyWindsBuffers().Uniforms, bytes);
    }

    void ScaleUpwellingMDayToMS(std::span<const float> m_day,
                                std::span<float> out_ms,
                                double& out_max_m_day) noexcept
    {
        const size_t n = m_day.size();
        const math::FloatVector8 invDay = math::FloatVector8::Replicate(k_InvSecondsPerDay);
        math::FloatVector8 maxVec = math::FloatVector8::Zero();
        size_t i = 0u;

        for (; i + static_cast<size_t>(k_FloatLanes) <= n; i += static_cast<size_t>(k_FloatLanes))
        {
            const math::FloatVector8 v = math::FloatVector8::Load(m_day.data() + i);
            maxVec = maxVec.Max(v);
            (v * invDay).Store(out_ms.data() + i);
        }

        std::array<float, k_FloatLanes> lanes{};
        maxVec.Store(lanes.data());
        double maxMDay = 0.0;

        for (float lane : lanes)
        {
            maxMDay = std::max(maxMDay, static_cast<double>(lane));
        }

        for (; i < n; ++i)
        {
            maxMDay = std::max(maxMDay, static_cast<double>(m_day[i]));
            out_ms[i] = m_day[i] * k_InvSecondsPerDay;
        }

        out_max_m_day = maxMDay;
    }

    void UnpackAnnualWindF2(std::span<const float> packed_f2,
                            std::span<float> out_east,
                            std::span<float> out_north) noexcept
    {
        const size_t n = out_east.size();

        // Pure AoS-to-SoA deinterleave (zero ALU ops).
        for (size_t i = 0u; i < n; ++i)
        {
            out_east[i] = packed_f2[i * 2u];
            out_north[i] = packed_f2[i * 2u + 1u];
        }
    }

    double ComputeMeanEffectiveDiffusivity(const GenotypeParams& params,
                                           std::span<const float> t0_c) noexcept
    {
        if (t0_c.empty())
        {
            return 0.0;
        }

        double sumD = 0.0;

        for (float tVal : t0_c)
        {
            sumD += ComputeEffectiveDiffusivityD(params, static_cast<double>(tVal));
        }

        return sumD / static_cast<double>(t0_c.size());
    }
}
}
