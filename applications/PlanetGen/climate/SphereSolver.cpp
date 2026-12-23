#include "SphereSolver.hpp"
#include "BiCgStab.hpp"
#include "ClimateMath.hpp"
#include "ClimateTypes.hpp"
#include "StencilSystem.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <span>
#include <string_view>
#include <vector>

namespace planet::climate
{
    namespace
    {
    constexpr int32_t k_SpinLimit = 512;

    void PrepareScalarWorkspace(const ScalarMgHierarchy& hierarchy, ScalarSolverWorkspace& ws);
    void PrepareBlock2Workspace(const Block2MgHierarchy& hierarchy, Block2SolverWorkspace& ws);
    }

SolverTeam::SolverTeam(int32_t thread_count) :
    workerCount{ std::max(1, thread_count) }
{
    if (workerCount <= 1)
    {
        return;
    }

    workers.reserve(static_cast<size_t>(workerCount - 1));

    for (int32_t w = 1; w < workerCount; ++w)
    {
        workers.emplace_back(&SolverTeam::workerLoop, this, w);
    }
}

SolverTeam::~SolverTeam()
{
    if (workerCount <= 1)
    {
        return;
    }

    stop.store(true, std::memory_order_release);
    generation.fetch_add(1, std::memory_order_release);
    generation.notify_all();
}

void SolverTeam::RunBlocks(int32_t block_count, BlockRangeFn fn, const void* ctx) noexcept
{
    if (block_count <= 0)
    {
        return;
    }

    if (workerCount <= 1 || block_count < k_SolverParallelMinBlocks)
    {
        fn(ctx, 0, block_count);
        return;
    }

    taskFn = fn;
    taskCtx = ctx;
    totalBlocks = block_count;
    doneCount.store(0, std::memory_order_relaxed);
    generation.fetch_add(1, std::memory_order_release);
    generation.notify_all();

    const int32_t end0 = block_count / workerCount;
    fn(ctx, 0, end0);

    const int32_t target = workerCount - 1;
    int32_t spins = 0;

    while (true)
    {
        const int32_t done = doneCount.load(std::memory_order_acquire);

        if (done >= target)
        {
            break;
        }

        if (spins < k_SpinLimit)
        {
            ++spins;
        }
        else
        {
            doneCount.wait(done, std::memory_order_acquire);
        }
    }
}

void SolverTeam::workerLoop(int32_t worker_idx) noexcept
{
    const std::span<const uint32_t> pCores = GetPerformanceCoreIds();

    if (!pCores.empty())
    {
        (void)foundation::threading::PinCurrentThread(pCores);
    }

    int32_t localGen = 0;

    while (true)
    {
        int32_t spins = 0;

        while (generation.load(std::memory_order_acquire) == localGen && spins < k_SpinLimit)
        {
            ++spins;
        }

        while (generation.load(std::memory_order_acquire) == localGen)
        {
            generation.wait(localGen, std::memory_order_acquire);
        }

        if (stop.load(std::memory_order_acquire))
        {
            break;
        }

        localGen = generation.load(std::memory_order_acquire);

        const int32_t blocks = totalBlocks;
        const int32_t begin = (blocks * worker_idx) / workerCount;
        const int32_t end = (blocks * (worker_idx + 1)) / workerCount;
        taskFn(taskCtx, begin, end);

        if (doneCount.fetch_add(1, std::memory_order_release) + 1 >= workerCount - 1)
        {
            doneCount.notify_one();
        }
    }
}

ScalarMgHierarchy BuildScalarMgHierarchy(const ScalarLinearSystem& sys, const SolverParams& params)
{
    if (params.Backend != nullptr && params.Backend->SolveScalar != nullptr)
    {
        ScalarMgHierarchy hierarchy{};
        hierarchy.Finest = &sys;
        return hierarchy;
    }

    return BuildScalarHierarchyImpl(sys, params);
}

Block2MgHierarchy BuildBlock2MgHierarchy(const Block2LinearSystem& sys, const SolverParams& params)
{
    if (params.Backend != nullptr && params.Backend->SolveBlock2 != nullptr)
    {
        Block2MgHierarchy hierarchy{};
        hierarchy.Finest = &sys;
        return hierarchy;
    }

    return BuildBlock2HierarchyImpl(sys, params);
}

double ComputeTrueRelativeResidualScalar(const ScalarLinearSystem& sys,
                                         std::span<const double> x,
                                         std::span<const float> rhs) noexcept
{
    const size_t n = static_cast<size_t>(sys.CellCount);
    std::vector<double> residual(n);
    std::vector<double> b(n);

    ApplyScalarDoubleUnpacked(sys, x, residual);
    WidenToDouble(rhs, b);
    ScaleAddDouble(residual, -1.0, b);

    return detail::RelativeResidualFromSquares(DotDouble(residual, residual), DotDouble(b, b));
}

double ComputeTrueRelativeResidualBlock2(const Block2LinearSystem& sys,
                                         std::span<const double> x0,
                                         std::span<const double> x1,
                                         std::span<const float> rhs0,
                                         std::span<const float> rhs1) noexcept
{
    const size_t n = static_cast<size_t>(sys.CellCount);
    std::vector<double> residual0(n);
    std::vector<double> residual1(n);
    std::vector<double> b0(n);
    std::vector<double> b1(n);

    ApplyBlock2DoubleUnpacked(sys, x0, x1, residual0, residual1);
    WidenToDouble(rhs0, b0);
    WidenToDouble(rhs1, b1);
    ScaleAddDouble(residual0, -1.0, b0);
    ScaleAddDouble(residual1, -1.0, b1);

    const double resSq = DotDouble(residual0, residual0) + DotDouble(residual1, residual1);
    const double rhsSq = DotDouble(b0, b0) + DotDouble(b1, b1);

    return detail::RelativeResidualFromSquares(resSq, rhsSq);
}

SolveStats SolveScalarWithHierarchy(const ScalarMgHierarchy& hierarchy,
                                    std::span<const float> rhs,
                                    std::span<double> x,
                                    const SolverParams& params,
                                    ScalarSolverWorkspace& workspace)
{
    if (hierarchy.Finest == nullptr)
    {
        SolveStats stats{};
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    const ScalarLinearSystem& sys = *hierarchy.Finest;
    const size_t nSize = static_cast<size_t>(sys.CellCount);

    if (sys.CellCount <= 0 || rhs.size() != nSize || x.size() != nSize || params.MaxIterations <= 0)
    {
        SolveStats stats{};
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    if (params.Backend != nullptr && params.Backend->SolveScalar != nullptr)
    {
        SolveStats stats{};
        const bool ok = params.Backend->SolveScalar(params.Backend->UserData,
                                                    sys,
                                                    rhs,
                                                    x,
                                                    params,
                                                    params.ReuseHierarchy,
                                                    stats);

        if (!ok && stats.Status == ClimateError::Invalid)
        {
            stats.Status = ClimateError::DidNotConverge;
        }

        detail::LogSolveStats(params, 1, sys.CellCount, stats);
        return stats;
    }

    if (hierarchy.Levels.empty())
    {
        SolveStats stats{};
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    PrepareScalarWorkspace(hierarchy, workspace);

    const foundation::threading::ScopedThreadPin mainPin(GetPerformanceCoreIds());
    const int32_t teamThreads = (sys.CellCount >= k_SolverParallelMinBlocks * k_SolverFloatLanes)
        ? std::max(1, params.IntraThreads)
        : 1;
    SolverTeam team(teamThreads);

    const PackedStencilLevel& fineLv = hierarchy.Levels[0];
    const auto applyOp = [&fineLv, &team](std::array<std::span<const double>, 1> in_x,
                                          std::array<std::span<double>, 1> out_ax) noexcept
    {
        ApplyDoublePacked<ScalarTraits>(fineLv, in_x, out_ax, team);
    };
    const auto precondOp = [&hierarchy, &workspace, &params, &team](
                               std::array<std::span<const double>, 1> in_r,
                               std::array<std::span<double>, 1> out_z) noexcept
    {
        PrecondScalarImpl(hierarchy, workspace, params, in_r[0], out_z[0], team);
    };

    const detail::BiCgStabBuffers<1> bufs
    {
        { &workspace.B },
        { &workspace.R },
        { &workspace.RHat },
        { &workspace.P },
        { &workspace.V },
        { &workspace.S },
        { &workspace.T },
        { &workspace.PHat },
        { &workspace.SHat },
    };

    return detail::RunBiCgStab<1>({ rhs }, { x }, bufs, params, applyOp, precondOp);
}

SolveStats SolveBlock2WithHierarchy(const Block2MgHierarchy& hierarchy,
                                    std::span<const float> rhs0,
                                    std::span<const float> rhs1,
                                    std::span<double> x0,
                                    std::span<double> x1,
                                    const SolverParams& params,
                                    Block2SolverWorkspace& workspace)
{
    if (hierarchy.Finest == nullptr)
    {
        SolveStats stats{};
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    const Block2LinearSystem& sys = *hierarchy.Finest;
    const size_t nSize = static_cast<size_t>(sys.CellCount);
    const bool sizesMatch = rhs0.size() == nSize && rhs1.size() == nSize && x0.size() == nSize
        && x1.size() == nSize;

    if (sys.CellCount <= 0 || !sizesMatch || params.MaxIterations <= 0)
    {
        SolveStats stats{};
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    if (params.Backend != nullptr && params.Backend->SolveBlock2 != nullptr)
    {
        SolveStats stats{};
        const bool ok = params.Backend->SolveBlock2(params.Backend->UserData,
                                                    sys,
                                                    rhs0,
                                                    rhs1,
                                                    x0,
                                                    x1,
                                                    params,
                                                    params.ReuseHierarchy,
                                                    stats);

        if (!ok && stats.Status == ClimateError::Invalid)
        {
            stats.Status = ClimateError::DidNotConverge;
        }

        detail::LogSolveStats(params, 2, sys.CellCount, stats);
        return stats;
    }

    if (hierarchy.Levels.empty())
    {
        SolveStats stats{};
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    PrepareBlock2Workspace(hierarchy, workspace);

    const foundation::threading::ScopedThreadPin mainPin(GetPerformanceCoreIds());
    const int32_t teamThreads = (sys.CellCount >= k_SolverParallelMinBlocks * k_SolverFloatLanes)
        ? std::max(1, params.IntraThreads)
        : 1;
    SolverTeam team(teamThreads);

    const PackedStencilLevel& fineLv = hierarchy.Levels[0];
    const auto applyOp = [&fineLv, &team](std::array<std::span<const double>, 2> in_x,
                                          std::array<std::span<double>, 2> out_ax) noexcept
    {
        if (fineLv.SharedOffDiagonal)
        {
            ApplyDoublePacked<Block2SharedTraits>(fineLv, in_x, out_ax, team);
        }
        else
        {
            ApplyDoublePacked<Block2SeparateTraits>(fineLv, in_x, out_ax, team);
        }
    };
    const auto precondOp = [&hierarchy, &workspace, &params, &team](
                               std::array<std::span<const double>, 2> in_r,
                               std::array<std::span<double>, 2> out_z) noexcept
    {
        PrecondBlock2Impl(hierarchy, workspace, params, in_r[0], in_r[1], out_z[0], out_z[1], team);
    };

    const detail::BiCgStabBuffers<2> bufs
    {
        { &workspace.B0, &workspace.B1 },
        { &workspace.R0, &workspace.R1 },
        { &workspace.RHat0, &workspace.RHat1 },
        { &workspace.P0, &workspace.P1 },
        { &workspace.V0, &workspace.V1 },
        { &workspace.S0, &workspace.S1 },
        { &workspace.T0, &workspace.T1 },
        { &workspace.PHat0, &workspace.PHat1 },
        { &workspace.SHat0, &workspace.SHat1 },
    };

    return detail::RunBiCgStab<2>({ rhs0, rhs1 }, { x0, x1 }, bufs, params, applyOp, precondOp);
}

SolveStats SolveScalar(const ScalarLinearSystem& sys,
                       std::span<const float> rhs,
                       std::span<double> x,
                       const SolverParams& params)
{
    if (sys.CellCount <= 0)
    {
        SolveStats stats{};
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    const ScalarMgHierarchy hierarchy = BuildScalarMgHierarchy(sys, params);
    ScalarSolverWorkspace workspace{};

    return SolveScalarWithHierarchy(hierarchy, rhs, x, params, workspace);
}

SolveStats SolveBlock2(const Block2LinearSystem& sys,
                       std::span<const float> rhs0,
                       std::span<const float> rhs1,
                       std::span<double> x0,
                       std::span<double> x1,
                       const SolverParams& params)
{
    if (sys.CellCount <= 0)
    {
        SolveStats stats{};
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    const Block2MgHierarchy hierarchy = BuildBlock2MgHierarchy(sys, params);
    Block2SolverWorkspace workspace{};

    return SolveBlock2WithHierarchy(hierarchy, rhs0, rhs1, x0, x1, params, workspace);
}

    namespace
    {
    void PrepareScalarWorkspace(const ScalarMgHierarchy& hierarchy, ScalarSolverWorkspace& ws)
    {
        const size_t levelCount = hierarchy.Levels.size();
        ws.X.resize(levelCount);
        ws.Rhs.resize(levelCount);
        ws.Scratch.resize(levelCount);

        for (size_t l = 0u; l < levelCount; ++l)
        {
            const size_t padded = static_cast<size_t>((hierarchy.Levels[l].CellCount + k_SolverFloatLanes - 1)
                                                      / k_SolverFloatLanes)
                * static_cast<size_t>(k_SolverFloatLanes);
            ws.X[l].resize(padded, 0.0f);
            ws.Rhs[l].resize(padded, 0.0f);
            ws.Scratch[l].resize(padded, 0.0f);
        }

        const size_t n = static_cast<size_t>(hierarchy.Finest->CellCount);
        ws.B.resize(n);
        ws.R.resize(n);
        ws.RHat.resize(n);
        ws.P.resize(n);
        ws.V.resize(n);
        ws.S.resize(n);
        ws.T.resize(n);
        ws.PHat.resize(n);
        ws.SHat.resize(n);
    }

    void PrepareBlock2Workspace(const Block2MgHierarchy& hierarchy, Block2SolverWorkspace& ws)
    {
        const size_t levelCount = hierarchy.Levels.size();
        ws.X01.resize(levelCount);
        ws.Scratch01.resize(levelCount);
        ws.Rhs0.resize(levelCount);
        ws.Rhs1.resize(levelCount);

        for (size_t l = 0u; l < levelCount; ++l)
        {
            const size_t padded = static_cast<size_t>((hierarchy.Levels[l].CellCount + k_SolverFloatLanes - 1)
                                                      / k_SolverFloatLanes)
                * static_cast<size_t>(k_SolverFloatLanes);
            ws.X01[l].resize(padded * 2u, 0.0f);
            ws.Scratch01[l].resize(padded * 2u, 0.0f);
            ws.Rhs0[l].resize(padded, 0.0f);
            ws.Rhs1[l].resize(padded, 0.0f);
        }

        const size_t n = static_cast<size_t>(hierarchy.Finest->CellCount);
        ws.B0.resize(n);
        ws.B1.resize(n);
        ws.R0.resize(n);
        ws.R1.resize(n);
        ws.RHat0.resize(n);
        ws.RHat1.resize(n);
        ws.P0.resize(n);
        ws.P1.resize(n);
        ws.V0.resize(n);
        ws.V1.resize(n);
        ws.S0.resize(n);
        ws.S1.resize(n);
        ws.T0.resize(n);
        ws.T1.resize(n);
        ws.PHat0.resize(n);
        ws.PHat1.resize(n);
        ws.SHat0.resize(n);
        ws.SHat1.resize(n);
    }
    }

    namespace detail
    {
    double ElapsedMs(std::chrono::steady_clock::time_point start) noexcept
    {
        const auto elapsed = std::chrono::steady_clock::now() - start;
        return std::chrono::duration<double, std::milli>(elapsed).count();
    }

    double RelativeResidualFromSquares(double res_sq, double rhs_sq) noexcept
    {
        const double rhsNorm = std::sqrt(rhs_sq);

        if (rhsNorm <= 0.0)
        {
            return std::sqrt(res_sq);
        }

        return std::sqrt(res_sq) / rhsNorm;
    }

    bool AllFiniteDouble(std::span<const double> values) noexcept
    {
        const auto isFinite = [](double value) noexcept
        {
            return std::isfinite(value);
        };
        return std::ranges::all_of(values, isFinite);
    }

    void UpdateDirectionP(std::span<double> p,
                          std::span<const double> r,
                          std::span<const double> v,
                          double beta,
                          double omega) noexcept
    {
        const size_t n = p.size();
        const math::DoubleVector vBeta = math::DoubleVector::Replicate(beta);
        const math::DoubleVector vNegOmega = math::DoubleVector::Replicate(-omega);
        size_t i = 0u;

        for (; i + static_cast<size_t>(k_SolverDoubleLanes) <= n; i += static_cast<size_t>(k_SolverDoubleLanes))
        {
            const math::DoubleVector vp = math::DoubleVector::Load(p.data() + i);
            const math::DoubleVector vr = math::DoubleVector::Load(r.data() + i);
            const math::DoubleVector vv = math::DoubleVector::Load(v.data() + i);
            const math::DoubleVector diff = vNegOmega.MultiplyAdd(vv, vp);
            vBeta.MultiplyAdd(diff, vr).Store(p.data() + i);
        }

        for (; i < n; ++i)
        {
            p[i] = r[i] + beta * (p[i] - omega * v[i]);
        }
    }

    double ComputeSubAndNormSq(std::span<double> out_dst,
                               std::span<const double> a,
                               std::span<const double> b,
                               double scale) noexcept
    {
        const size_t n = out_dst.size();
        const math::DoubleVector vNegScale = math::DoubleVector::Replicate(-scale);
        math::DoubleVector acc = math::DoubleVector::Zero();
        size_t i = 0u;

        for (; i + static_cast<size_t>(k_SolverDoubleLanes) <= n; i += static_cast<size_t>(k_SolverDoubleLanes))
        {
            const math::DoubleVector va = math::DoubleVector::Load(a.data() + i);
            const math::DoubleVector vb = math::DoubleVector::Load(b.data() + i);
            const math::DoubleVector diff = vNegScale.MultiplyAdd(vb, va);
            diff.Store(out_dst.data() + i);
            acc = diff.MultiplyAdd(diff, acc);
        }

        std::array<double, k_SolverDoubleLanes> lanes{};
        acc.Store(lanes.data());
        double sum = lanes[0] + lanes[1] + lanes[2] + lanes[3];

        for (; i < n; ++i)
        {
            const double diff = a[i] - scale * b[i];
            out_dst[i] = diff;
            sum += diff * diff;
        }

        return sum;
    }

    DotPair DotSelfAndOther(std::span<const double> t, std::span<const double> s) noexcept
    {
        const size_t n = t.size();
        math::DoubleVector accSelf = math::DoubleVector::Zero();
        math::DoubleVector accOther = math::DoubleVector::Zero();
        size_t i = 0u;

        for (; i + static_cast<size_t>(k_SolverDoubleLanes) <= n; i += static_cast<size_t>(k_SolverDoubleLanes))
        {
            const math::DoubleVector vt = math::DoubleVector::Load(t.data() + i);
            const math::DoubleVector vs = math::DoubleVector::Load(s.data() + i);
            accSelf = vt.MultiplyAdd(vt, accSelf);
            accOther = vt.MultiplyAdd(vs, accOther);
        }

        std::array<double, k_SolverDoubleLanes> selfLanes{};
        std::array<double, k_SolverDoubleLanes> otherLanes{};
        accSelf.Store(selfLanes.data());
        accOther.Store(otherLanes.data());

        double selfSum = selfLanes[0] + selfLanes[1] + selfLanes[2] + selfLanes[3];
        double otherSum = otherLanes[0] + otherLanes[1] + otherLanes[2] + otherLanes[3];

        for (; i < n; ++i)
        {
            selfSum += t[i] * t[i];
            otherSum += t[i] * s[i];
        }

        return DotPair{ selfSum, otherSum };
    }

    void UpdateSolutionX(std::span<double> x,
                         std::span<const double> p_hat,
                         std::span<const double> s_hat,
                         double alpha,
                         double omega) noexcept
    {
        const size_t n = x.size();
        const math::DoubleVector vAlpha = math::DoubleVector::Replicate(alpha);
        const math::DoubleVector vOmega = math::DoubleVector::Replicate(omega);
        size_t i = 0u;

        for (; i + static_cast<size_t>(k_SolverDoubleLanes) <= n; i += static_cast<size_t>(k_SolverDoubleLanes))
        {
            math::DoubleVector vx = math::DoubleVector::Load(x.data() + i);
            vx = vAlpha.MultiplyAdd(math::DoubleVector::Load(p_hat.data() + i), vx);
            vx = vOmega.MultiplyAdd(math::DoubleVector::Load(s_hat.data() + i), vx);
            vx.Store(x.data() + i);
        }

        for (; i < n; ++i)
        {
            x[i] += alpha * p_hat[i] + omega * s_hat[i];
        }
    }

    void LogSolveStats(const SolverParams& params,
                       int32_t components,
                       int32_t cell_count,
                       const SolveStats& stats)
    {
        if (!params.VerboseStats)
        {
            return;
        }

        const std::string_view label = params.Label.empty()
            ? (components == 1 ? std::string_view{ "scalar" } : std::string_view{ "block2" })
            : params.Label;
        std::cout << std::format(
            "[solver] {} (cells={}, {}x{}): iters={}, tol={:.1e}, rel_res={:.3e}, time={:.2f} ms, status={}\n",
            label,
            cell_count,
            components,
            params.UseWCycle ? "W" : "V",
            stats.Iterations,
            params.RelativeTolerance,
            stats.TrueRelResidual,
            stats.SolveTimeMs,
            ToString(stats.Status));
    }
    }
}
