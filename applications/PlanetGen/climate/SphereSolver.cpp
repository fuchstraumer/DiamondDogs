#include "SphereSolver.hpp"
#include "ClimateMath.hpp"
#include "ClimateTypes.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ratio>
#include <span>
#include <thread>
#include <utility>
#include <vector>

//NOLINTBEGIN(readability-identifier-length)
namespace planet::climate
{
    namespace
    {
    constexpr int32_t k_FloatLanes = 8;
    constexpr int32_t k_DoubleLanes = 4;
    constexpr int32_t k_ParallelMinBlocks = 8192;
    constexpr int32_t k_SpinLimit = 512;
    constexpr double k_Tiny = 1e-30;

    struct DotPair
    {
        double Self;
        double Other;
    };

    using BlockRangeFn = void (*)(const void*, int32_t, int32_t) noexcept;

    class SolverTeam final
    {
    public:
        explicit SolverTeam(int32_t thread_count);
        ~SolverTeam();

        SolverTeam(const SolverTeam&) = delete;
        SolverTeam& operator=(const SolverTeam&) = delete;

        void RunBlocks(int32_t block_count, BlockRangeFn fn, const void* ctx) noexcept;

    private:
        void workerLoop(int32_t worker_idx) noexcept;

        int32_t workerCount{ 1 };
        std::atomic<int32_t> generation{ 0 };
        std::atomic<int32_t> doneCount{ 0 };
        std::atomic<bool> stop{ false };
        BlockRangeFn taskFn{ nullptr };
        const void* taskCtx{ nullptr };
        int32_t totalBlocks{ 0 };
        std::vector<std::jthread> workers;
    };

    double ElapsedMs(std::chrono::steady_clock::time_point start) noexcept;
    bool IsFiniteDouble(double value) noexcept;
    bool AllFiniteD(std::span<const double> v) noexcept;
    math::DoubleVector GatherDouble(const double* base, const int32_t* indices) noexcept;
    double RelativeResidualFromSquares(double res_sq, double rhs_sq) noexcept;
    PackedScalarLevel PackScalarLevel(const ScalarLinearSystem& sys);
    PackedBlock2Level PackBlock2Level(const Block2LinearSystem& sys);
    void PrepareScalarWorkspace(const ScalarMgHierarchy& hierarchy, ScalarSolverWorkspace& ws);
    void PrepareBlock2Workspace(const Block2MgHierarchy& hierarchy, Block2SolverWorkspace& ws);
    void UpdateDirectionP(std::span<double> p,
                          std::span<const double> r,
                          std::span<const double> v,
                          double beta,
                          double omega) noexcept;
    double ComputeSubAndNormSq(std::span<double> out_dst,
                               std::span<const double> a,
                               std::span<const double> b,
                               double scale) noexcept;
    DotPair DotSelfAndOther(std::span<const double> t, std::span<const double> s) noexcept;
    void UpdateSolutionX(std::span<double> x,
                         std::span<const double> p_hat,
                         std::span<const double> s_hat,
                         double alpha,
                         double omega) noexcept;
    void ApplyScalarDouble(const ScalarLinearSystem& sys,
                           std::span<const double> x,
                           std::span<double> out_ax) noexcept;
    void ApplyBlock2Double(const Block2LinearSystem& sys,
                           std::span<const double> x0,
                           std::span<const double> x1,
                           std::span<double> out_ax0,
                           std::span<double> out_ax1) noexcept;
    void ApplyScalarDoublePacked(const PackedScalarLevel& lv,
                                 std::span<const double> x,
                                 std::span<double> out_ax,
                                 SolverTeam& team) noexcept;
    void ApplyBlock2DoublePacked(const PackedBlock2Level& lv,
                                 std::span<const double> x0,
                                 std::span<const double> x1,
                                 std::span<double> out_ax0,
                                 std::span<double> out_ax1,
                                 SolverTeam& team) noexcept;
    ScalarLinearSystem BuildCoarseScalarSystem(const ScalarLinearSystem& fine);
    Block2LinearSystem BuildCoarseBlock2System(const Block2LinearSystem& fine);
    void DampedJacobiScalar(const PackedScalarLevel& lv,
                            std::span<const float> rhs,
                            std::vector<float>& io_x,
                            std::vector<float>& io_scratch,
                            int32_t sweeps,
                            float omega,
                            bool zero_initial,
                            SolverTeam& team) noexcept;
    void ResidualAndRestrictScalar(const PackedScalarLevel& lv,
                                   std::span<const float> rhs,
                                   std::span<const float> x,
                                   std::span<float> out_coarse_rhs,
                                   SolverTeam& team) noexcept;
    void ProlongAdd(std::span<const float> coarse, std::span<float> fine) noexcept;
    void ProlongAddInterleaved(std::span<const float> coarse01, std::span<float> fine01) noexcept;
    void WidenInterleavedToDouble(std::span<const float> src01,
                                  std::span<double> out0,
                                  std::span<double> out1) noexcept;
    void VCycleScalar(const ScalarMgHierarchy& hierarchy,
                      ScalarSolverWorkspace& ws,
                      int32_t level_idx,
                      const SolverParams& params,
                      SolverTeam& team) noexcept;
    void PrecondScalar(const ScalarMgHierarchy& hierarchy,
                       ScalarSolverWorkspace& ws,
                       const SolverParams& params,
                       std::span<const double> in,
                       std::span<double> out,
                       SolverTeam& team) noexcept;
    void DampedJacobiBlock2(const PackedBlock2Level& lv,
                            std::span<const float> rhs0,
                            std::span<const float> rhs1,
                            std::vector<float>& io_x01,
                            std::vector<float>& io_scratch01,
                            int32_t sweeps,
                            float omega,
                            bool zero_initial,
                            SolverTeam& team) noexcept;
    void ResidualAndRestrictBlock2(const PackedBlock2Level& lv,
                                   std::span<const float> rhs0,
                                   std::span<const float> rhs1,
                                   std::span<const float> x01,
                                   std::span<float> out_coarse_rhs0,
                                   std::span<float> out_coarse_rhs1,
                                   SolverTeam& team) noexcept;
    void VCycleBlock2(const Block2MgHierarchy& hierarchy,
                      Block2SolverWorkspace& ws,
                      int32_t level_idx,
                      const SolverParams& params,
                      SolverTeam& team) noexcept;
    void PrecondBlock2(const Block2MgHierarchy& hierarchy,
                       Block2SolverWorkspace& ws,
                       const SolverParams& params,
                       std::span<const double> in0,
                       std::span<const double> in1,
                       std::span<double> out0,
                       std::span<double> out1,
                       SolverTeam& team) noexcept;
    }

ScalarMgHierarchy BuildScalarMgHierarchy(const ScalarLinearSystem& sys, const SolverParams& params)
{
    const int32_t maxOrder = static_cast<int32_t>(sys.Order);
    const int32_t coarsestOrder = std::max(1, std::min(params.CoarsestOrder, maxOrder));
    const size_t levelCount = static_cast<size_t>(maxOrder - coarsestOrder + 1);

    ScalarMgHierarchy hierarchy{};
    hierarchy.Finest = &sys;
    hierarchy.Levels.reserve(levelCount);
    hierarchy.Levels.push_back(PackScalarLevel(sys));

    ScalarLinearSystem prevCoarse{};

    for (size_t l = 1u; l < levelCount; ++l)
    {
        const ScalarLinearSystem& prev = (l == 1u) ? sys : prevCoarse;
        ScalarLinearSystem nextCoarse = BuildCoarseScalarSystem(prev);
        hierarchy.Levels.push_back(PackScalarLevel(nextCoarse));
        prevCoarse = std::move(nextCoarse);
    }

    return hierarchy;
}

Block2MgHierarchy BuildBlock2MgHierarchy(const Block2LinearSystem& sys, const SolverParams& params)
{
    const int32_t maxOrder = static_cast<int32_t>(sys.Order);
    const int32_t coarsestOrder = std::max(1, std::min(params.CoarsestOrder, maxOrder));
    const size_t levelCount = static_cast<size_t>(maxOrder - coarsestOrder + 1);

    Block2MgHierarchy hierarchy{};
    hierarchy.Finest = &sys;
    hierarchy.Levels.reserve(levelCount);
    hierarchy.Levels.push_back(PackBlock2Level(sys));

    Block2LinearSystem prevCoarse{};

    for (size_t l = 1u; l < levelCount; ++l)
    {
        const Block2LinearSystem& prev = (l == 1u) ? sys : prevCoarse;
        Block2LinearSystem nextCoarse = BuildCoarseBlock2System(prev);
        hierarchy.Levels.push_back(PackBlock2Level(nextCoarse));
        prevCoarse = std::move(nextCoarse);
    }

    return hierarchy;
}

void ApplyScalar(const ScalarLinearSystem& sys, std::span<const float> x, std::span<float> out_ax) noexcept
{
    const int32_t n = sys.CellCount;
    const int32_t stencil = sys.StencilSize;
    const float* xPtr = x.data();
    const float* diagPtr = sys.Diag.data();
    float* outPtr = out_ax.data();

    int32_t i = 0;

    for (; i + 8 <= n; i += 8)
    {
        math::FloatVector8 sum = math::FloatVector8::Load(diagPtr + i) * math::FloatVector8::Load(xPtr + i);

        for (int32_t e = 0; e < stencil; ++e)
        {
            const size_t eIdx = static_cast<size_t>(e);
            const math::IntVector8 idx = math::IntVector8::Load(sys.Nbr[eIdx].data() + i);
            sum = math::FloatVector8::Load(sys.Off[eIdx].data() + i).MultiplyAdd(
                math::FloatVector8::Gather(xPtr, idx),
                sum);
        }

        sum.Store(outPtr + i);
    }

    for (; i < n; ++i)
    {
        const size_t s = static_cast<size_t>(i);
        float sum = diagPtr[s] * xPtr[s];

        for (int32_t e = 0; e < stencil; ++e)
        {
            const size_t eIdx = static_cast<size_t>(e);
            sum += sys.Off[eIdx][s] * xPtr[sys.Nbr[eIdx][s]];
        }

        outPtr[s] = sum;
    }
}

void ApplyBlock2(const Block2LinearSystem& sys,
                 std::span<const float> x0,
                 std::span<const float> x1,
                 std::span<float> out_ax0,
                 std::span<float> out_ax1) noexcept
{
    const int32_t n = sys.CellCount;
    const int32_t stencil = sys.StencilSize;
    const bool sharedOff = sys.SharedOffDiagonal;
    const float* x0Ptr = x0.data();
    const float* x1Ptr = x1.data();
    float* out0Ptr = out_ax0.data();
    float* out1Ptr = out_ax1.data();

    const float* d00Ptr = sys.D00.data();
    const float* d01Ptr = sys.D01.data();
    const float* d10Ptr = sys.D10.data();
    const float* d11Ptr = sys.D11.data();

    int32_t i = 0;

    if (sharedOff)
    {
        for (; i + 8 <= n; i += 8)
        {
            const math::FloatVector8 vx0 = math::FloatVector8::Load(x0Ptr + i);
            const math::FloatVector8 vx1 = math::FloatVector8::Load(x1Ptr + i);

            math::FloatVector8 s0 = math::FloatVector8::Load(d00Ptr + i) * vx0;
            s0 = math::FloatVector8::Load(d01Ptr + i).MultiplyAdd(vx1, s0);

            math::FloatVector8 s1 = math::FloatVector8::Load(d10Ptr + i) * vx0;
            s1 = math::FloatVector8::Load(d11Ptr + i).MultiplyAdd(vx1, s1);

            for (int32_t e = 0; e < stencil; ++e)
            {
                const size_t eIdx = static_cast<size_t>(e);
                const math::IntVector8 nb = math::IntVector8::Load(sys.Nbr[eIdx].data() + i);
                const math::FloatVector8 off = math::FloatVector8::Load(sys.Off00[eIdx].data() + i);
                s0 = off.MultiplyAdd(math::FloatVector8::Gather(x0Ptr, nb), s0);
                s1 = off.MultiplyAdd(math::FloatVector8::Gather(x1Ptr, nb), s1);
            }

            s0.Store(out0Ptr + i);
            s1.Store(out1Ptr + i);
        }
    }
    else
    {
        for (; i + 8 <= n; i += 8)
        {
            const math::FloatVector8 vx0 = math::FloatVector8::Load(x0Ptr + i);
            const math::FloatVector8 vx1 = math::FloatVector8::Load(x1Ptr + i);

            math::FloatVector8 s0 = math::FloatVector8::Load(d00Ptr + i) * vx0;
            s0 = math::FloatVector8::Load(d01Ptr + i).MultiplyAdd(vx1, s0);

            math::FloatVector8 s1 = math::FloatVector8::Load(d10Ptr + i) * vx0;
            s1 = math::FloatVector8::Load(d11Ptr + i).MultiplyAdd(vx1, s1);

            for (int32_t e = 0; e < stencil; ++e)
            {
                const size_t eIdx = static_cast<size_t>(e);
                const math::IntVector8 nb = math::IntVector8::Load(sys.Nbr[eIdx].data() + i);
                s0 = math::FloatVector8::Load(sys.Off00[eIdx].data() + i)
                         .MultiplyAdd(math::FloatVector8::Gather(x0Ptr, nb), s0);
                s1 = math::FloatVector8::Load(sys.Off11[eIdx].data() + i)
                         .MultiplyAdd(math::FloatVector8::Gather(x1Ptr, nb), s1);
            }

            s0.Store(out0Ptr + i);
            s1.Store(out1Ptr + i);
        }
    }

    for (; i < n; ++i)
    {
        const size_t s = static_cast<size_t>(i);
        float s0 = d00Ptr[s] * x0Ptr[s] + d01Ptr[s] * x1Ptr[s];
        float s1 = d10Ptr[s] * x0Ptr[s] + d11Ptr[s] * x1Ptr[s];

        for (int32_t e = 0; e < stencil; ++e)
        {
            const size_t eIdx = static_cast<size_t>(e);
            const size_t nb = static_cast<size_t>(sys.Nbr[eIdx][s]);
            const float o00 = sys.Off00[eIdx][s];
            const float o11 = sharedOff ? o00 : sys.Off11[eIdx][s];
            s0 += o00 * x0Ptr[nb];
            s1 += o11 * x1Ptr[nb];
        }

        out0Ptr[s] = s0;
        out1Ptr[s] = s1;
    }
}

double ComputeTrueRelativeResidualScalar(const ScalarLinearSystem& sys,
                                         std::span<const double> x,
                                         std::span<const float> rhs) noexcept
{
    const size_t n = static_cast<size_t>(sys.CellCount);
    std::vector<double> residual(n);
    std::vector<double> b(n);

    ApplyScalarDouble(sys, x, residual);
    WidenToDouble(rhs, b);
    ScaleAddDouble(residual, -1.0, b);

    return RelativeResidualFromSquares(DotDouble(residual, residual), DotDouble(b, b));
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

    ApplyBlock2Double(sys, x0, x1, residual0, residual1);
    WidenToDouble(rhs0, b0);
    WidenToDouble(rhs1, b1);
    ScaleAddDouble(residual0, -1.0, b0);
    ScaleAddDouble(residual1, -1.0, b1);

    const double resSq = DotDouble(residual0, residual0) + DotDouble(residual1, residual1);
    const double rhsSq = DotDouble(b0, b0) + DotDouble(b1, b1);

    return RelativeResidualFromSquares(resSq, rhsSq);
}

SolveStats SolveScalarWithHierarchy(const ScalarMgHierarchy& hierarchy,
                                    std::span<const float> rhs,
                                    std::span<double> x,
                                    const SolverParams& params,
                                    ScalarSolverWorkspace& workspace)
{
    const auto tStart = std::chrono::steady_clock::now();
    SolveStats stats{};

    if (hierarchy.Finest == nullptr || hierarchy.Levels.empty())
    {
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    const ScalarLinearSystem& sys = *hierarchy.Finest;
    const PackedScalarLevel& fineLv = hierarchy.Levels[0];
    const size_t nSize = static_cast<size_t>(sys.CellCount);

    if (sys.CellCount <= 0 || rhs.size() != nSize || x.size() != nSize || params.MaxIterations <= 0)
    {
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    const double rhsSq = DotDouble(rhs, rhs);
    const double rhsNorm = std::sqrt(rhsSq);

    if (rhsNorm <= 0.0)
    {
        std::ranges::fill(x, 0.0);
        stats.Status = ClimateError::Success;
        stats.TrueRelResidual = 0.0;
        stats.SolveTimeMs = ElapsedMs(tStart);
        return stats;
    }

    PrepareScalarWorkspace(hierarchy, workspace);

    const foundation::threading::ScopedThreadPin mainPin(GetPerformanceCoreIds());
    const int32_t teamThreads = (sys.CellCount >= k_ParallelMinBlocks * k_FloatLanes)
        ? std::max(1, params.IntraThreads)
        : 1;
    SolverTeam team(teamThreads);

    std::vector<double>& bVec = workspace.B;
    std::vector<double>& r = workspace.R;
    std::vector<double>& rHat = workspace.RHat;
    std::vector<double>& p = workspace.P;
    std::vector<double>& v = workspace.V;
    std::vector<double>& s = workspace.S;
    std::vector<double>& t = workspace.T;
    std::vector<double>& pHat = workspace.PHat;
    std::vector<double>& sHat = workspace.SHat;

    WidenToDouble(rhs, bVec);
    ApplyScalarDoublePacked(fineLv, x, r, team);
    ScaleAddDouble(r, -1.0, bVec);
    std::ranges::copy(r, rHat.begin());

    double rho = 1.0;
    double alpha = 1.0;
    double omega = 1.0;

    for (int32_t iter = 1; iter <= params.MaxIterations; ++iter)
    {
        stats.Iterations = iter;
        const double rhoNew = DotDouble(rHat, r);

        if (std::abs(rhoNew) <= k_Tiny)
        {
            break;
        }

        if (iter == 1)
        {
            std::ranges::copy(r, p.begin());
        }
        else
        {
            const double beta = (rhoNew / rho) * (alpha / omega);
            UpdateDirectionP(p, r, v, beta, omega);
        }

        rho = rhoNew;
        PrecondScalar(hierarchy, workspace, params, p, pHat, team);
        ApplyScalarDoublePacked(fineLv, pHat, v, team);
        const double rHatDotV = DotDouble(rHat, v);

        if (std::abs(rHatDotV) <= k_Tiny)
        {
            break;
        }

        alpha = rho / rHatDotV;
        const double sNormSq = ComputeSubAndNormSq(s, r, v, alpha);

        if (std::sqrt(sNormSq) / rhsNorm <= params.RelativeTolerance)
        {
            AxpyDouble(x, alpha, pHat);
            break;
        }

        PrecondScalar(hierarchy, workspace, params, s, sHat, team);
        ApplyScalarDoublePacked(fineLv, sHat, t, team);
        const DotPair dots = DotSelfAndOther(t, s);

        if (dots.Self <= k_Tiny)
        {
            AxpyDouble(x, alpha, pHat);
            break;
        }

        omega = dots.Other / dots.Self;
        UpdateSolutionX(x, pHat, sHat, alpha, omega);
        const double rNormSq = ComputeSubAndNormSq(r, s, t, omega);

        if (std::sqrt(rNormSq) / rhsNorm <= params.RelativeTolerance || std::abs(omega) <= k_Tiny)
        {
            break;
        }
    }

    stats.SolveTimeMs = ElapsedMs(tStart);

    if (!AllFiniteD(x))
    {
        stats.Status = ClimateError::NonFiniteResult;
        stats.TrueRelResidual = std::numeric_limits<double>::infinity();
        return stats;
    }

    // Always compute true relative residual in double precision reusing workspace buffers.
    ApplyScalarDoublePacked(fineLv, x, r, team);
    const double trueResSq = ComputeSubAndNormSq(r, bVec, r, 1.0);
    stats.TrueRelResidual = RelativeResidualFromSquares(trueResSq, rhsSq);
    stats.Status = (stats.TrueRelResidual <= params.RelativeTolerance)
        ? ClimateError::Success
        : ClimateError::DidNotConverge;

    return stats;
}

SolveStats SolveBlock2WithHierarchy(const Block2MgHierarchy& hierarchy,
                                    std::span<const float> rhs0,
                                    std::span<const float> rhs1,
                                    std::span<double> x0,
                                    std::span<double> x1,
                                    const SolverParams& params,
                                    Block2SolverWorkspace& workspace)
{
    const auto tStart = std::chrono::steady_clock::now();
    SolveStats stats{};

    if (hierarchy.Finest == nullptr || hierarchy.Levels.empty())
    {
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    const Block2LinearSystem& sys = *hierarchy.Finest;
    const PackedBlock2Level& fineLv = hierarchy.Levels[0];
    const size_t nSize = static_cast<size_t>(sys.CellCount);
    const bool sizesMatch = rhs0.size() == nSize && rhs1.size() == nSize && x0.size() == nSize
        && x1.size() == nSize;

    if (sys.CellCount <= 0 || !sizesMatch || params.MaxIterations <= 0)
    {
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    const double rhsSq = DotDouble(rhs0, rhs0) + DotDouble(rhs1, rhs1);
    const double rhsNorm = std::sqrt(rhsSq);

    if (rhsNorm <= 0.0)
    {
        std::ranges::fill(x0, 0.0);
        std::ranges::fill(x1, 0.0);
        stats.Status = ClimateError::Success;
        stats.TrueRelResidual = 0.0;
        stats.SolveTimeMs = ElapsedMs(tStart);
        return stats;
    }

    PrepareBlock2Workspace(hierarchy, workspace);

    const foundation::threading::ScopedThreadPin mainPin(GetPerformanceCoreIds());
    const int32_t teamThreads = (sys.CellCount >= k_ParallelMinBlocks * k_FloatLanes)
        ? std::max(1, params.IntraThreads)
        : 1;
    SolverTeam team(teamThreads);

    std::vector<double>& b0 = workspace.B0;
    std::vector<double>& b1 = workspace.B1;
    std::vector<double>& r0 = workspace.R0;
    std::vector<double>& r1 = workspace.R1;
    std::vector<double>& rHat0 = workspace.RHat0;
    std::vector<double>& rHat1 = workspace.RHat1;
    std::vector<double>& p0 = workspace.P0;
    std::vector<double>& p1 = workspace.P1;
    std::vector<double>& v0 = workspace.V0;
    std::vector<double>& v1 = workspace.V1;
    std::vector<double>& s0 = workspace.S0;
    std::vector<double>& s1 = workspace.S1;
    std::vector<double>& t0 = workspace.T0;
    std::vector<double>& t1 = workspace.T1;
    std::vector<double>& pHat0 = workspace.PHat0;
    std::vector<double>& pHat1 = workspace.PHat1;
    std::vector<double>& sHat0 = workspace.SHat0;
    std::vector<double>& sHat1 = workspace.SHat1;

    WidenToDouble(rhs0, b0);
    WidenToDouble(rhs1, b1);
    ApplyBlock2DoublePacked(fineLv, x0, x1, r0, r1, team);
    ScaleAddDouble(r0, -1.0, b0);
    ScaleAddDouble(r1, -1.0, b1);
    std::ranges::copy(r0, rHat0.begin());
    std::ranges::copy(r1, rHat1.begin());

    const double tinySq = k_Tiny * rhsSq;
    double rho = 1.0;
    double alpha = 1.0;
    double omega = 1.0;

    for (int32_t iter = 1; iter <= params.MaxIterations; ++iter)
    {
        stats.Iterations = iter;
        const double rhoNew = DotDouble(rHat0, r0) + DotDouble(rHat1, r1);

        if (std::abs(rhoNew) <= tinySq)
        {
            break;
        }

        if (iter == 1)
        {
            std::ranges::copy(r0, p0.begin());
            std::ranges::copy(r1, p1.begin());
        }
        else
        {
            const double beta = (rhoNew / rho) * (alpha / omega);
            UpdateDirectionP(p0, r0, v0, beta, omega);
            UpdateDirectionP(p1, r1, v1, beta, omega);
        }

        rho = rhoNew;
        PrecondBlock2(hierarchy, workspace, params, p0, p1, pHat0, pHat1, team);
        ApplyBlock2DoublePacked(fineLv, pHat0, pHat1, v0, v1, team);
        const double rHatDotV = DotDouble(rHat0, v0) + DotDouble(rHat1, v1);

        if (std::abs(rHatDotV) <= tinySq)
        {
            break;
        }

        alpha = rho / rHatDotV;
        const double sNormSq = ComputeSubAndNormSq(s0, r0, v0, alpha)
            + ComputeSubAndNormSq(s1, r1, v1, alpha);

        if (std::sqrt(sNormSq) / rhsNorm <= params.RelativeTolerance)
        {
            AxpyDouble(x0, alpha, pHat0);
            AxpyDouble(x1, alpha, pHat1);
            break;
        }

        PrecondBlock2(hierarchy, workspace, params, s0, s1, sHat0, sHat1, team);
        ApplyBlock2DoublePacked(fineLv, sHat0, sHat1, t0, t1, team);
        const DotPair d0 = DotSelfAndOther(t0, s0);
        const DotPair d1 = DotSelfAndOther(t1, s1);
        const double tDotT = d0.Self + d1.Self;

        if (tDotT <= tinySq)
        {
            AxpyDouble(x0, alpha, pHat0);
            AxpyDouble(x1, alpha, pHat1);
            break;
        }

        omega = (d0.Other + d1.Other) / tDotT;
        UpdateSolutionX(x0, pHat0, sHat0, alpha, omega);
        UpdateSolutionX(x1, pHat1, sHat1, alpha, omega);
        const double rNormSq = ComputeSubAndNormSq(r0, s0, t0, omega)
            + ComputeSubAndNormSq(r1, s1, t1, omega);

        if (std::sqrt(rNormSq) / rhsNorm <= params.RelativeTolerance || std::abs(omega) <= k_Tiny)
        {
            break;
        }
    }

    stats.SolveTimeMs = ElapsedMs(tStart);

    if (!AllFiniteD(x0) || !AllFiniteD(x1))
    {
        stats.Status = ClimateError::NonFiniteResult;
        stats.TrueRelResidual = std::numeric_limits<double>::infinity();
        return stats;
    }

    ApplyBlock2DoublePacked(fineLv, x0, x1, r0, r1, team);
    const double trueResSq = ComputeSubAndNormSq(r0, b0, r0, 1.0)
        + ComputeSubAndNormSq(r1, b1, r1, 1.0);
    stats.TrueRelResidual = RelativeResidualFromSquares(trueResSq, rhsSq);
    stats.Status = (stats.TrueRelResidual <= params.RelativeTolerance)
        ? ClimateError::Success
        : ClimateError::DidNotConverge;

    return stats;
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

        if (workerCount <= 1 || block_count < k_ParallelMinBlocks)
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

    double ElapsedMs(std::chrono::steady_clock::time_point start) noexcept
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

    bool IsFiniteDouble(double value) noexcept
    {
        return std::isfinite(value);
    }

    bool AllFiniteD(std::span<const double> v) noexcept
    {
        return std::ranges::all_of(v, IsFiniteDouble);
    }

    math::DoubleVector GatherDouble(const double* base, const int32_t* indices) noexcept
    {
        return math::DoubleVector(base[indices[0]], base[indices[1]], base[indices[2]], base[indices[3]]);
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

    PackedScalarLevel PackScalarLevel(const ScalarLinearSystem& sys)
    {
        const int32_t n = sys.CellCount;
        const int32_t stencil = sys.StencilSize;
        const int32_t blockCount = (n + k_FloatLanes - 1) / k_FloatLanes;
        const size_t diagStride = static_cast<size_t>(k_FloatLanes * 2);
        const size_t edgeStride = static_cast<size_t>(stencil) * static_cast<size_t>(k_FloatLanes);

        PackedScalarLevel lv{};
        lv.CellCount = n;
        lv.StencilSize = stencil;
        lv.DiagAndInv.assign(static_cast<size_t>(blockCount) * diagStride, 0.0f);
        lv.Nbr.assign(static_cast<size_t>(blockCount) * edgeStride, 0);
        lv.Off.assign(static_cast<size_t>(blockCount) * edgeStride, 0.0f);

        for (int32_t b = 0; b < blockCount; ++b)
        {
            const int32_t baseCell = b * k_FloatLanes;
            float* diagDst = lv.DiagAndInv.data() + static_cast<size_t>(b) * diagStride;
            float* invDst = diagDst + k_FloatLanes;

            for (int32_t lane = 0; lane < k_FloatLanes; ++lane)
            {
                const int32_t cell = baseCell + lane;

                if (cell < n)
                {
                    const float d = sys.Diag[static_cast<size_t>(cell)];
                    diagDst[lane] = d;
                    invDst[lane] = (std::abs(d) > 1e-30f) ? (1.0f / d) : 0.0f;
                }
                else
                {
                    diagDst[lane] = 1.0f;
                    invDst[lane] = 0.0f;
                }
            }

            int32_t* nbrDst = lv.Nbr.data() + static_cast<size_t>(b) * edgeStride;
            float* offDst = lv.Off.data() + static_cast<size_t>(b) * edgeStride;

            for (int32_t e = 0; e < stencil; ++e)
            {
                const size_t eIdx = static_cast<size_t>(e);
                const int32_t* srcNbr = sys.Nbr[eIdx].data();
                const float* srcOff = sys.Off[eIdx].data();

                for (int32_t lane = 0; lane < k_FloatLanes; ++lane)
                {
                    const int32_t cell = baseCell + lane;

                    if (cell < n)
                    {
                        nbrDst[lane] = srcNbr[cell];
                        offDst[lane] = srcOff[cell];
                    }
                    else
                    {
                        nbrDst[lane] = 0;
                        offDst[lane] = 0.0f;
                    }
                }

                nbrDst += k_FloatLanes;
                offDst += k_FloatLanes;
            }
        }

        return lv;
    }

    PackedBlock2Level PackBlock2Level(const Block2LinearSystem& sys)
    {
        const int32_t n = sys.CellCount;
        const int32_t stencil = sys.StencilSize;
        const bool sharedOff = sys.SharedOffDiagonal;
        const int32_t blockCount = (n + k_FloatLanes - 1) / k_FloatLanes;
        const size_t diagStride = static_cast<size_t>(k_FloatLanes * 8);
        const size_t nbrStride = static_cast<size_t>(stencil) * static_cast<size_t>(k_FloatLanes);
        const size_t offStride = nbrStride * (sharedOff ? 1u : 2u);

        PackedBlock2Level lv{};
        lv.CellCount = n;
        lv.StencilSize = stencil;
        lv.SharedOffDiagonal = sharedOff;
        lv.DiagAndInv.assign(static_cast<size_t>(blockCount) * diagStride, 0.0f);
        lv.Nbr.assign(static_cast<size_t>(blockCount) * nbrStride, 0);
        lv.Off.assign(static_cast<size_t>(blockCount) * offStride, 0.0f);

        for (int32_t b = 0; b < blockCount; ++b)
        {
            const int32_t baseCell = b * k_FloatLanes;
            float* d00Dst = lv.DiagAndInv.data() + static_cast<size_t>(b) * diagStride;
            float* d01Dst = d00Dst + k_FloatLanes;
            float* d10Dst = d01Dst + k_FloatLanes;
            float* d11Dst = d10Dst + k_FloatLanes;
            float* id00Dst = d11Dst + k_FloatLanes;
            float* id01Dst = id00Dst + k_FloatLanes;
            float* id10Dst = id01Dst + k_FloatLanes;
            float* id11Dst = id10Dst + k_FloatLanes;

            for (int32_t lane = 0; lane < k_FloatLanes; ++lane)
            {
                const int32_t cell = baseCell + lane;

                if (cell < n)
                {
                    const size_t s = static_cast<size_t>(cell);
                    const double d00 = static_cast<double>(sys.D00[s]);
                    const double d01 = static_cast<double>(sys.D01[s]);
                    const double d10 = static_cast<double>(sys.D10[s]);
                    const double d11 = static_cast<double>(sys.D11[s]);
                    d00Dst[lane] = sys.D00[s];
                    d01Dst[lane] = sys.D01[s];
                    d10Dst[lane] = sys.D10[s];
                    d11Dst[lane] = sys.D11[s];

                    const double det = d00 * d11 - d01 * d10;

                    if (std::abs(det) > k_Tiny)
                    {
                        const double invDet = 1.0 / det;
                        id00Dst[lane] = static_cast<float>(d11 * invDet);
                        id01Dst[lane] = static_cast<float>(-d01 * invDet);
                        id10Dst[lane] = static_cast<float>(-d10 * invDet);
                        id11Dst[lane] = static_cast<float>(d00 * invDet);
                    }
                }
                else
                {
                    d00Dst[lane] = 1.0f;
                    d11Dst[lane] = 1.0f;
                }
            }

            int32_t* nbrDst = lv.Nbr.data() + static_cast<size_t>(b) * nbrStride;
            float* offDst = lv.Off.data() + static_cast<size_t>(b) * offStride;

            for (int32_t e = 0; e < stencil; ++e)
            {
                const size_t eIdx = static_cast<size_t>(e);
                const int32_t* srcNbr = sys.Nbr[eIdx].data();
                const float* srcOff00 = sys.Off00[eIdx].data();
                const float* srcOff11 = sharedOff ? nullptr : sys.Off11[eIdx].data();

                for (int32_t lane = 0; lane < k_FloatLanes; ++lane)
                {
                    const int32_t cell = baseCell + lane;

                    if (cell < n)
                    {
                        nbrDst[lane] = srcNbr[cell];
                        offDst[lane] = srcOff00[cell];

                        if (!sharedOff)
                        {
                            offDst[lane + k_FloatLanes] = srcOff11[cell];
                        }
                    }
                }

                nbrDst += k_FloatLanes;
                offDst += sharedOff ? k_FloatLanes : (k_FloatLanes * 2);
            }
        }

        return lv;
    }

    void PrepareScalarWorkspace(const ScalarMgHierarchy& hierarchy, ScalarSolverWorkspace& ws)
    {
        const size_t levelCount = hierarchy.Levels.size();
        ws.X.resize(levelCount);
        ws.Rhs.resize(levelCount);
        ws.Scratch.resize(levelCount);

        for (size_t l = 0u; l < levelCount; ++l)
        {
            const size_t padded = static_cast<size_t>((hierarchy.Levels[l].CellCount + k_FloatLanes - 1)
                                                      / k_FloatLanes)
                * static_cast<size_t>(k_FloatLanes);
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
            const size_t padded = static_cast<size_t>((hierarchy.Levels[l].CellCount + k_FloatLanes - 1)
                                                      / k_FloatLanes)
                * static_cast<size_t>(k_FloatLanes);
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

        for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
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

        for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
        {
            const math::DoubleVector va = math::DoubleVector::Load(a.data() + i);
            const math::DoubleVector vb = math::DoubleVector::Load(b.data() + i);
            const math::DoubleVector diff = vNegScale.MultiplyAdd(vb, va);
            diff.Store(out_dst.data() + i);
            acc = diff.MultiplyAdd(diff, acc);
        }

        std::array<double, k_DoubleLanes> lanes{};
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

        for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
        {
            const math::DoubleVector vt = math::DoubleVector::Load(t.data() + i);
            const math::DoubleVector vs = math::DoubleVector::Load(s.data() + i);
            accSelf = vt.MultiplyAdd(vt, accSelf);
            accOther = vt.MultiplyAdd(vs, accOther);
        }

        std::array<double, k_DoubleLanes> selfLanes{};
        std::array<double, k_DoubleLanes> otherLanes{};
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

        for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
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

    void ApplyScalarDouble(const ScalarLinearSystem& sys,
                           std::span<const double> x,
                           std::span<double> out_ax) noexcept
    {
        const size_t n = static_cast<size_t>(sys.CellCount);
        const size_t stencil = static_cast<size_t>(sys.StencilSize);
        const double* xPtr = x.data();
        size_t i = 0u;

        for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
        {
            math::DoubleVector ax = math::DoubleVector::LoadFloat(sys.Diag.data() + i)
                * math::DoubleVector::Load(xPtr + i);

            for (size_t e = 0u; e < stencil; ++e)
            {
                const math::DoubleVector off = math::DoubleVector::LoadFloat(sys.Off[e].data() + i);
                ax = off.MultiplyAdd(GatherDouble(xPtr, sys.Nbr[e].data() + i), ax);
            }

            ax.Store(out_ax.data() + i);
        }

        for (; i < n; ++i)
        {
            double ax = static_cast<double>(sys.Diag[i]) * x[i];

            for (size_t e = 0u; e < stencil; ++e)
            {
                ax += static_cast<double>(sys.Off[e][i]) * x[static_cast<size_t>(sys.Nbr[e][i])];
            }

            out_ax[i] = ax;
        }
    }

    void ApplyBlock2Double(const Block2LinearSystem& sys,
                           std::span<const double> x0,
                           std::span<const double> x1,
                           std::span<double> out_ax0,
                           std::span<double> out_ax1) noexcept
    {
        const size_t n = static_cast<size_t>(sys.CellCount);
        const size_t stencil = static_cast<size_t>(sys.StencilSize);
        const bool sharedOff = sys.SharedOffDiagonal;
        size_t i = 0u;

        if (sharedOff)
        {
            for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
            {
                const math::DoubleVector vx0 = math::DoubleVector::Load(x0.data() + i);
                const math::DoubleVector vx1 = math::DoubleVector::Load(x1.data() + i);
                math::DoubleVector ax0 = math::DoubleVector::LoadFloat(sys.D00.data() + i) * vx0;
                math::DoubleVector ax1 = math::DoubleVector::LoadFloat(sys.D10.data() + i) * vx0;
                ax0 = math::DoubleVector::LoadFloat(sys.D01.data() + i).MultiplyAdd(vx1, ax0);
                ax1 = math::DoubleVector::LoadFloat(sys.D11.data() + i).MultiplyAdd(vx1, ax1);

                for (size_t e = 0u; e < stencil; ++e)
                {
                    const int32_t* nbr = sys.Nbr[e].data() + i;
                    const math::DoubleVector off = math::DoubleVector::LoadFloat(sys.Off00[e].data() + i);
                    ax0 = off.MultiplyAdd(GatherDouble(x0.data(), nbr), ax0);
                    ax1 = off.MultiplyAdd(GatherDouble(x1.data(), nbr), ax1);
                }

                ax0.Store(out_ax0.data() + i);
                ax1.Store(out_ax1.data() + i);
            }
        }
        else
        {
            for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
            {
                const math::DoubleVector vx0 = math::DoubleVector::Load(x0.data() + i);
                const math::DoubleVector vx1 = math::DoubleVector::Load(x1.data() + i);
                math::DoubleVector ax0 = math::DoubleVector::LoadFloat(sys.D00.data() + i) * vx0;
                math::DoubleVector ax1 = math::DoubleVector::LoadFloat(sys.D10.data() + i) * vx0;
                ax0 = math::DoubleVector::LoadFloat(sys.D01.data() + i).MultiplyAdd(vx1, ax0);
                ax1 = math::DoubleVector::LoadFloat(sys.D11.data() + i).MultiplyAdd(vx1, ax1);

                for (size_t e = 0u; e < stencil; ++e)
                {
                    const int32_t* nbr = sys.Nbr[e].data() + i;
                    ax0 = math::DoubleVector::LoadFloat(sys.Off00[e].data() + i)
                              .MultiplyAdd(GatherDouble(x0.data(), nbr), ax0);
                    ax1 = math::DoubleVector::LoadFloat(sys.Off11[e].data() + i)
                              .MultiplyAdd(GatherDouble(x1.data(), nbr), ax1);
                }

                ax0.Store(out_ax0.data() + i);
                ax1.Store(out_ax1.data() + i);
            }
        }

        for (; i < n; ++i)
        {
            double ax0 = static_cast<double>(sys.D00[i]) * x0[i] + static_cast<double>(sys.D01[i]) * x1[i];
            double ax1 = static_cast<double>(sys.D10[i]) * x0[i] + static_cast<double>(sys.D11[i]) * x1[i];

            for (size_t e = 0u; e < stencil; ++e)
            {
                const size_t nb = static_cast<size_t>(sys.Nbr[e][i]);
                const double o00 = static_cast<double>(sys.Off00[e][i]);
                const double o11 = sharedOff ? o00 : static_cast<double>(sys.Off11[e][i]);
                ax0 += o00 * x0[nb];
                ax1 += o11 * x1[nb];
            }

            out_ax0[i] = ax0;
            out_ax1[i] = ax1;
        }
    }

    void ApplyScalarDoublePacked(const PackedScalarLevel& lv,
                                 std::span<const double> x,
                                 std::span<double> out_ax,
                                 SolverTeam& team) noexcept
    {
        struct ApplyScalarCtx
        {
            const PackedScalarLevel* Lv;
            const double* X;
            double* OutAx;
        };

        const auto runRange = [](const void* raw_ctx, int32_t begin_block, int32_t end_block) noexcept
        {
            const auto* ctx = static_cast<const ApplyScalarCtx*>(raw_ctx);
            const PackedScalarLevel& level = *ctx->Lv;
            const int32_t n = level.CellCount;
            const int32_t stencil = level.StencilSize;
            const size_t diagStride = static_cast<size_t>(k_FloatLanes * 2);
            const size_t edgeStride = static_cast<size_t>(stencil) * static_cast<size_t>(k_FloatLanes);
            const double* xPtr = ctx->X;
            double* outPtr = ctx->OutAx;

            for (int32_t b = begin_block; b < end_block; ++b)
            {
                const int32_t baseCell = b * k_FloatLanes;
                const float* diagPtr = level.DiagAndInv.data() + static_cast<size_t>(b) * diagStride;
                const int32_t* nbrPtr = level.Nbr.data() + static_cast<size_t>(b) * edgeStride;
                const float* offPtr = level.Off.data() + static_cast<size_t>(b) * edgeStride;

                if (baseCell + k_FloatLanes <= n)
                {
                    math::DoubleVector axLo = math::DoubleVector::LoadFloat(diagPtr)
                        * math::DoubleVector::Load(xPtr + baseCell);
                    math::DoubleVector axHi = math::DoubleVector::LoadFloat(diagPtr + k_DoubleLanes)
                        * math::DoubleVector::Load(xPtr + baseCell + k_DoubleLanes);

                    for (int32_t e = 0; e < stencil; ++e)
                    {
                        const math::DoubleVector offLo = math::DoubleVector::LoadFloat(offPtr);
                        const math::DoubleVector offHi = math::DoubleVector::LoadFloat(offPtr + k_DoubleLanes);
                        axLo = offLo.MultiplyAdd(GatherDouble(xPtr, nbrPtr), axLo);
                        axHi = offHi.MultiplyAdd(GatherDouble(xPtr, nbrPtr + k_DoubleLanes), axHi);
                        nbrPtr += k_FloatLanes;
                        offPtr += k_FloatLanes;
                    }

                    axLo.Store(outPtr + baseCell);
                    axHi.Store(outPtr + baseCell + k_DoubleLanes);
                }
                else
                {
                    for (int32_t lane = 0; lane < k_FloatLanes && (baseCell + lane) < n; ++lane)
                    {
                        const int32_t cell = baseCell + lane;
                        double ax = static_cast<double>(diagPtr[lane]) * xPtr[cell];

                        for (int32_t e = 0; e < stencil; ++e)
                        {
                            const size_t offset = static_cast<size_t>(e) * static_cast<size_t>(k_FloatLanes)
                                + static_cast<size_t>(lane);
                            ax += static_cast<double>(offPtr[offset]) * xPtr[nbrPtr[offset]];
                        }

                        outPtr[cell] = ax;
                    }
                }
            }
        };

        const int32_t blockCount = (lv.CellCount + k_FloatLanes - 1) / k_FloatLanes;
        const ApplyScalarCtx ctx{ &lv, x.data(), out_ax.data() };
        team.RunBlocks(blockCount, runRange, &ctx);
    }

    void ApplyBlock2DoublePacked(const PackedBlock2Level& lv,
                                 std::span<const double> x0,
                                 std::span<const double> x1,
                                 std::span<double> out_ax0,
                                 std::span<double> out_ax1,
                                 SolverTeam& team) noexcept
    {
        struct ApplyBlock2Ctx
        {
            const PackedBlock2Level* Lv;
            const double* X0;
            const double* X1;
            double* OutAx0;
            double* OutAx1;
        };

        const auto runRange = [](const void* raw_ctx, int32_t begin_block, int32_t end_block) noexcept
        {
            const auto* ctx = static_cast<const ApplyBlock2Ctx*>(raw_ctx);
            const PackedBlock2Level& level = *ctx->Lv;
            const int32_t n = level.CellCount;
            const int32_t stencil = level.StencilSize;
            const bool sharedOff = level.SharedOffDiagonal;
            const size_t diagStride = static_cast<size_t>(k_FloatLanes * 8);
            const size_t nbrStride = static_cast<size_t>(stencil) * static_cast<size_t>(k_FloatLanes);
            const size_t offStride = nbrStride * (sharedOff ? 1u : 2u);
            const double* x0Ptr = ctx->X0;
            const double* x1Ptr = ctx->X1;
            double* out0Ptr = ctx->OutAx0;
            double* out1Ptr = ctx->OutAx1;

            for (int32_t b = begin_block; b < end_block; ++b)
            {
                const int32_t baseCell = b * k_FloatLanes;
                const float* d00Ptr = level.DiagAndInv.data() + static_cast<size_t>(b) * diagStride;
                const float* d01Ptr = d00Ptr + k_FloatLanes;
                const float* d10Ptr = d01Ptr + k_FloatLanes;
                const float* d11Ptr = d10Ptr + k_FloatLanes;
                const int32_t* nbrPtr = level.Nbr.data() + static_cast<size_t>(b) * nbrStride;
                const float* offPtr = level.Off.data() + static_cast<size_t>(b) * offStride;

                if (baseCell + k_FloatLanes <= n)
                {
                    const math::DoubleVector vx0Lo = math::DoubleVector::Load(x0Ptr + baseCell);
                    const math::DoubleVector vx1Lo = math::DoubleVector::Load(x1Ptr + baseCell);
                    const math::DoubleVector vx0Hi = math::DoubleVector::Load(x0Ptr + baseCell + k_DoubleLanes);
                    const math::DoubleVector vx1Hi = math::DoubleVector::Load(x1Ptr + baseCell + k_DoubleLanes);

                    math::DoubleVector ax0Lo = math::DoubleVector::LoadFloat(d00Ptr) * vx0Lo;
                    math::DoubleVector ax1Lo = math::DoubleVector::LoadFloat(d10Ptr) * vx0Lo;
                    ax0Lo = math::DoubleVector::LoadFloat(d01Ptr).MultiplyAdd(vx1Lo, ax0Lo);
                    ax1Lo = math::DoubleVector::LoadFloat(d11Ptr).MultiplyAdd(vx1Lo, ax1Lo);

                    math::DoubleVector ax0Hi = math::DoubleVector::LoadFloat(d00Ptr + k_DoubleLanes) * vx0Hi;
                    math::DoubleVector ax1Hi = math::DoubleVector::LoadFloat(d10Ptr + k_DoubleLanes) * vx0Hi;
                    ax0Hi = math::DoubleVector::LoadFloat(d01Ptr + k_DoubleLanes).MultiplyAdd(vx1Hi, ax0Hi);
                    ax1Hi = math::DoubleVector::LoadFloat(d11Ptr + k_DoubleLanes).MultiplyAdd(vx1Hi, ax1Hi);

                    if (sharedOff)
                    {
                        for (int32_t e = 0; e < stencil; ++e)
                        {
                            const math::DoubleVector offLo = math::DoubleVector::LoadFloat(offPtr);
                            const math::DoubleVector offHi = math::DoubleVector::LoadFloat(offPtr + k_DoubleLanes);
                            ax0Lo = offLo.MultiplyAdd(GatherDouble(x0Ptr, nbrPtr), ax0Lo);
                            ax1Lo = offLo.MultiplyAdd(GatherDouble(x1Ptr, nbrPtr), ax1Lo);
                            ax0Hi = offHi.MultiplyAdd(GatherDouble(x0Ptr, nbrPtr + k_DoubleLanes), ax0Hi);
                            ax1Hi = offHi.MultiplyAdd(GatherDouble(x1Ptr, nbrPtr + k_DoubleLanes), ax1Hi);
                            nbrPtr += k_FloatLanes;
                            offPtr += k_FloatLanes;
                        }
                    }
                    else
                    {
                        for (int32_t e = 0; e < stencil; ++e)
                        {
                            const math::DoubleVector o00Lo = math::DoubleVector::LoadFloat(offPtr);
                            const math::DoubleVector o00Hi = math::DoubleVector::LoadFloat(offPtr + k_DoubleLanes);
                            const math::DoubleVector o11Lo = math::DoubleVector::LoadFloat(offPtr + k_FloatLanes);
                            const math::DoubleVector o11Hi = math::DoubleVector::LoadFloat(offPtr + k_FloatLanes + k_DoubleLanes);
                            ax0Lo = o00Lo.MultiplyAdd(GatherDouble(x0Ptr, nbrPtr), ax0Lo);
                            ax1Lo = o11Lo.MultiplyAdd(GatherDouble(x1Ptr, nbrPtr), ax1Lo);
                            ax0Hi = o00Hi.MultiplyAdd(GatherDouble(x0Ptr, nbrPtr + k_DoubleLanes), ax0Hi);
                            ax1Hi = o11Hi.MultiplyAdd(GatherDouble(x1Ptr, nbrPtr + k_DoubleLanes), ax1Hi);
                            nbrPtr += k_FloatLanes;
                            offPtr += k_FloatLanes * 2;
                        }
                    }

                    ax0Lo.Store(out0Ptr + baseCell);
                    ax1Lo.Store(out1Ptr + baseCell);
                    ax0Hi.Store(out0Ptr + baseCell + k_DoubleLanes);
                    ax1Hi.Store(out1Ptr + baseCell + k_DoubleLanes);
                }
                else
                {
                    for (int32_t lane = 0; lane < k_FloatLanes && (baseCell + lane) < n; ++lane)
                    {
                        const int32_t cell = baseCell + lane;
                        double ax0 = static_cast<double>(d00Ptr[lane]) * x0Ptr[cell]
                            + static_cast<double>(d01Ptr[lane]) * x1Ptr[cell];
                        double ax1 = static_cast<double>(d10Ptr[lane]) * x0Ptr[cell]
                            + static_cast<double>(d11Ptr[lane]) * x1Ptr[cell];

                        for (int32_t e = 0; e < stencil; ++e)
                        {
                            const size_t nOff = static_cast<size_t>(e) * static_cast<size_t>(k_FloatLanes)
                                + static_cast<size_t>(lane);
                            const size_t oOff = sharedOff
                                ? nOff
                                : (static_cast<size_t>(e) * static_cast<size_t>(k_FloatLanes * 2)
                                   + static_cast<size_t>(lane));
                            const int32_t nb = nbrPtr[nOff];
                            const double o00 = static_cast<double>(offPtr[oOff]);
                            const double o11 = sharedOff
                                ? o00
                                : static_cast<double>(offPtr[oOff + static_cast<size_t>(k_FloatLanes)]);
                            ax0 += o00 * x0Ptr[nb];
                            ax1 += o11 * x1Ptr[nb];
                        }

                        out0Ptr[cell] = ax0;
                        out1Ptr[cell] = ax1;
                    }
                }
            }
        };

        const int32_t blockCount = (lv.CellCount + k_FloatLanes - 1) / k_FloatLanes;
        const ApplyBlock2Ctx ctx{ &lv, x0.data(), x1.data(), out_ax0.data(), out_ax1.data() };
        team.RunBlocks(blockCount, runRange, &ctx);
    }

    ScalarLinearSystem BuildCoarseScalarSystem(const ScalarLinearSystem& fine)
    {
        const int32_t coarseCount = fine.CellCount / 4;
        const size_t cn = static_cast<size_t>(coarseCount);
        const int32_t stencil = fine.StencilSize;

        ScalarLinearSystem coarse{};
        coarse.Order = fine.Order - 1u;
        coarse.CellCount = coarseCount;
        coarse.StencilSize = stencil;
        coarse.CoarseOffScale = fine.CoarseOffScale;
        coarse.Diag.assign(cn, 0.0f);

        for (int32_t e = 0; e < stencil; ++e)
        {
            coarse.Nbr[static_cast<size_t>(e)].assign(cn, -1);
            coarse.Off[static_cast<size_t>(e)].assign(cn, 0.0f);
        }

        constexpr float k_Quarter = 0.25f;

        for (int32_t c = 0; c < coarseCount; ++c)
        {
            const size_t cs = static_cast<size_t>(c);
            std::array<int32_t, k_MaxStencilSize> parentNbrs{ -1, -1, -1, -1, -1, -1, -1, -1 };
            std::array<float, k_MaxStencilSize> parentOff{};
            int32_t nbrUsed = 0;
            float diagSum = 0.0f;

            for (int32_t k = 0; k < 4; ++k)
            {
                const size_t fs = static_cast<size_t>((c * 4) + k);
                diagSum += k_Quarter * fine.Diag[fs];

                for (int32_t e = 0; e < stencil; ++e)
                {
                    const size_t eIdx = static_cast<size_t>(e);
                    const int32_t nb = fine.Nbr[eIdx][fs];
                    const float off = k_Quarter * fine.Off[eIdx][fs];

                    if (off == 0.0f)
                    {
                        continue;
                    }

                    const int32_t p = nb >> 2;

                    if (p == c)
                    {
                        diagSum += off;
                    }
                    else
                    {
                        int32_t slot = -1;

                        for (int32_t s = 0; s < nbrUsed; ++s)
                        {
                            if (parentNbrs[static_cast<size_t>(s)] == p)
                            {
                                slot = s;
                                break;
                            }
                        }

                        if (slot < 0)
                        {
                            if (nbrUsed >= stencil)
                            {
                                diagSum += off;
                                continue;
                            }

                            slot = nbrUsed++;
                            parentNbrs[static_cast<size_t>(slot)] = p;
                        }

                        parentOff[static_cast<size_t>(slot)] += off;
                    }
                }
            }

            const float offScale = fine.CoarseOffScale;

            if (offScale < 0.999f)
            {
                float offSum = 0.0f;

                for (int32_t s = 0; s < stencil; ++s)
                {
                    offSum += parentOff[static_cast<size_t>(s)];
                }

                const float massPart = diagSum + offSum;
                coarse.Diag[cs] = massPart - offScale * offSum;
            }
            else
            {
                coarse.Diag[cs] = diagSum;
            }

            for (int32_t s = 0; s < stencil; ++s)
            {
                const size_t ss = static_cast<size_t>(s);
                coarse.Nbr[ss][cs] = (parentNbrs[ss] >= 0) ? parentNbrs[ss] : c;
                coarse.Off[ss][cs] = offScale * parentOff[ss];
            }
        }

        return coarse;
    }

    Block2LinearSystem BuildCoarseBlock2System(const Block2LinearSystem& fine)
    {
        const int32_t coarseCount = fine.CellCount / 4;
        const size_t cn = static_cast<size_t>(coarseCount);
        const int32_t stencil = fine.StencilSize;
        const bool sharedOff = fine.SharedOffDiagonal;

        Block2LinearSystem coarse{};
        coarse.Order = fine.Order - 1u;
        coarse.CellCount = coarseCount;
        coarse.StencilSize = stencil;
        coarse.CoarseOffScale = fine.CoarseOffScale;
        coarse.SharedOffDiagonal = sharedOff;
        coarse.D00.assign(cn, 0.0f);
        coarse.D01.assign(cn, 0.0f);
        coarse.D10.assign(cn, 0.0f);
        coarse.D11.assign(cn, 0.0f);

        for (int32_t e = 0; e < stencil; ++e)
        {
            const size_t eIdx = static_cast<size_t>(e);
            coarse.Nbr[eIdx].assign(cn, -1);
            coarse.Off00[eIdx].assign(cn, 0.0f);

            if (!sharedOff)
            {
                coarse.Off11[eIdx].assign(cn, 0.0f);
            }
        }

        constexpr float k_Quarter = 0.25f;

        for (int32_t c = 0; c < coarseCount; ++c)
        {
            const size_t cs = static_cast<size_t>(c);
            std::array<int32_t, k_MaxStencilSize> parentNbrs{ -1, -1, -1, -1, -1, -1, -1, -1 };
            std::array<float, k_MaxStencilSize> pOff00{};
            std::array<float, k_MaxStencilSize> pOff11{};
            int32_t nbrUsed = 0;
            float d00 = 0.0f;
            float d01 = 0.0f;
            float d10 = 0.0f;
            float d11 = 0.0f;

            for (int32_t k = 0; k < 4; ++k)
            {
                const size_t fs = static_cast<size_t>(c * 4 + k);
                d00 += k_Quarter * fine.D00[fs];
                d01 += k_Quarter * fine.D01[fs];
                d10 += k_Quarter * fine.D10[fs];
                d11 += k_Quarter * fine.D11[fs];

                for (int32_t e = 0; e < stencil; ++e)
                {
                    const size_t eIdx = static_cast<size_t>(e);
                    const int32_t nb = fine.Nbr[eIdx][fs];
                    const float o00 = k_Quarter * fine.Off00[eIdx][fs];
                    const float o11 = sharedOff ? o00 : (k_Quarter * fine.Off11[eIdx][fs]);

                    if (o00 == 0.0f && o11 == 0.0f)
                    {
                        continue;
                    }

                    const int32_t p = nb >> 2;

                    if (p == c)
                    {
                        d00 += o00;
                        d11 += o11;
                    }
                    else
                    {
                        int32_t slot = -1;

                        for (int32_t s = 0; s < nbrUsed; ++s)
                        {
                            if (parentNbrs[static_cast<size_t>(s)] == p)
                            {
                                slot = s;
                                break;
                            }
                        }

                        if (slot < 0)
                        {
                            if (nbrUsed >= stencil)
                            {
                                d00 += o00;
                                d11 += o11;
                                continue;
                            }

                            slot = nbrUsed++;
                            parentNbrs[static_cast<size_t>(slot)] = p;
                        }

                        const size_t ss = static_cast<size_t>(slot);
                        pOff00[ss] += o00;
                        pOff11[ss] += o11;
                    }
                }
            }

            const float offScale = fine.CoarseOffScale;

            if (offScale < 0.999f)
            {
                float offSum00 = 0.0f;
                float offSum11 = 0.0f;

                for (int32_t s = 0; s < stencil; ++s)
                {
                    const size_t ss = static_cast<size_t>(s);
                    offSum00 += pOff00[ss];
                    offSum11 += pOff11[ss];
                }

                coarse.D00[cs] = (d00 + offSum00) - offScale * offSum00;
                coarse.D01[cs] = d01;
                coarse.D10[cs] = d10;
                coarse.D11[cs] = (d11 + offSum11) - offScale * offSum11;
            }
            else
            {
                coarse.D00[cs] = d00;
                coarse.D01[cs] = d01;
                coarse.D10[cs] = d10;
                coarse.D11[cs] = d11;
            }

            for (int32_t s = 0; s < stencil; ++s)
            {
                const size_t ss = static_cast<size_t>(s);
                coarse.Nbr[ss][cs] = (parentNbrs[ss] >= 0) ? parentNbrs[ss] : c;
                coarse.Off00[ss][cs] = offScale * pOff00[ss];

                if (!sharedOff)
                {
                    coarse.Off11[ss][cs] = offScale * pOff11[ss];
                }
            }
        }

        return coarse;
    }

    void DampedJacobiScalar(const PackedScalarLevel& lv,
                            std::span<const float> rhs,
                            std::vector<float>& io_x,
                            std::vector<float>& io_scratch,
                            int32_t sweeps,
                            float omega,
                            bool zero_initial,
                            SolverTeam& team) noexcept
    {
        if (sweeps <= 0)
        {
            return;
        }

        struct JacobiScalarCtx
        {
            const PackedScalarLevel* Lv;
            const float* Rhs;
            const float* X;
            float* Next;
            float Omega;
        };

        const auto runZeroInitRange = [](const void* raw_ctx, int32_t begin_block, int32_t end_block) noexcept
        {
            const auto* ctx = static_cast<const JacobiScalarCtx*>(raw_ctx);
            const PackedScalarLevel& level = *ctx->Lv;
            const size_t diagStride = static_cast<size_t>(k_FloatLanes * 2);
            const float* rhsPtr = ctx->Rhs;
            float* outPtr = ctx->Next;
            const math::FloatVector8 vOmega = math::FloatVector8::Replicate(ctx->Omega);

            for (int32_t b = begin_block; b < end_block; ++b)
            {
                const int32_t i = b * k_FloatLanes;
                const float* invDiagPtr = level.DiagAndInv.data() + static_cast<size_t>(b) * diagStride + k_FloatLanes;
                const math::FloatVector8 step = vOmega * math::FloatVector8::Load(invDiagPtr);
                (step * math::FloatVector8::Load(rhsPtr + i)).Store(outPtr + i);
            }
        };

        const auto runRange = [](const void* raw_ctx, int32_t begin_block, int32_t end_block) noexcept
        {
            const auto* ctx = static_cast<const JacobiScalarCtx*>(raw_ctx);
            const PackedScalarLevel& level = *ctx->Lv;
            const int32_t stencil = level.StencilSize;
            const size_t diagStride = static_cast<size_t>(k_FloatLanes * 2);
            const size_t edgeStride = static_cast<size_t>(stencil) * static_cast<size_t>(k_FloatLanes);
            const float* xPtr = ctx->X;
            const float* rhsPtr = ctx->Rhs;
            float* nextPtr = ctx->Next;
            const math::FloatVector8 vOmega = math::FloatVector8::Replicate(ctx->Omega);

            for (int32_t b = begin_block; b < end_block; ++b)
            {
                const int32_t i = b * k_FloatLanes;
                const float* diagPtr = level.DiagAndInv.data() + static_cast<size_t>(b) * diagStride;
                const int32_t* nbrPtr = level.Nbr.data() + static_cast<size_t>(b) * edgeStride;
                const float* offPtr = level.Off.data() + static_cast<size_t>(b) * edgeStride;

                const math::FloatVector8 vx = math::FloatVector8::Load(xPtr + i);
                math::FloatVector8 ax = math::FloatVector8::Load(diagPtr) * vx;

                for (int32_t e = 0; e < stencil; ++e)
                {
                    const math::IntVector8 idx = math::IntVector8::Load(nbrPtr);
                    const math::FloatVector8 off = math::FloatVector8::Load(offPtr);
                    ax = off.MultiplyAdd(math::FloatVector8::Gather(xPtr, idx), ax);
                    nbrPtr += k_FloatLanes;
                    offPtr += k_FloatLanes;
                }

                const math::FloatVector8 res = math::FloatVector8::Load(rhsPtr + i) - ax;
                const math::FloatVector8 step = vOmega * math::FloatVector8::Load(diagPtr + k_FloatLanes);
                step.MultiplyAdd(res, vx).Store(nextPtr + i);
            }
        };

        const int32_t blockCount = (lv.CellCount + k_FloatLanes - 1) / k_FloatLanes;
        int32_t startSweep = 0;

        if (zero_initial)
        {
            const JacobiScalarCtx zeroCtx{ &lv, rhs.data(), nullptr, io_x.data(), omega };
            team.RunBlocks(blockCount, runZeroInitRange, &zeroCtx);
            startSweep = 1;
        }

        for (int32_t sw = startSweep; sw < sweeps; ++sw)
        {
            const JacobiScalarCtx ctx{ &lv, rhs.data(), io_x.data(), io_scratch.data(), omega };
            team.RunBlocks(blockCount, runRange, &ctx);
            io_x.swap(io_scratch);
        }
    }

    void ResidualAndRestrictScalar(const PackedScalarLevel& lv,
                                   std::span<const float> rhs,
                                   std::span<const float> x,
                                   std::span<float> out_coarse_rhs,
                                   SolverTeam& team) noexcept
    {
        struct ResRestrictScalarCtx
        {
            const PackedScalarLevel* Lv;
            const float* Rhs;
            const float* X;
            float* CoarseRhs;
            int32_t CoarseCount;
        };

        const auto runRange = [](const void* raw_ctx, int32_t begin_block, int32_t end_block) noexcept
        {
            const auto* ctx = static_cast<const ResRestrictScalarCtx*>(raw_ctx);
            const PackedScalarLevel& level = *ctx->Lv;
            const int32_t stencil = level.StencilSize;
            const int32_t coarseCount = ctx->CoarseCount;
            const size_t diagStride = static_cast<size_t>(k_FloatLanes * 2);
            const size_t edgeStride = static_cast<size_t>(stencil) * static_cast<size_t>(k_FloatLanes);
            const float* xPtr = ctx->X;
            const float* rhsPtr = ctx->Rhs;
            float* coarsePtr = ctx->CoarseRhs;

            alignas(32) std::array<float, k_FloatLanes> resBuf{};

            for (int32_t b = begin_block; b < end_block; ++b)
            {
                const int32_t i = b * k_FloatLanes;
                const float* diagPtr = level.DiagAndInv.data() + static_cast<size_t>(b) * diagStride;
                const int32_t* nbrPtr = level.Nbr.data() + static_cast<size_t>(b) * edgeStride;
                const float* offPtr = level.Off.data() + static_cast<size_t>(b) * edgeStride;

                math::FloatVector8 ax = math::FloatVector8::Load(diagPtr) * math::FloatVector8::Load(xPtr + i);

                for (int32_t e = 0; e < stencil; ++e)
                {
                    const math::IntVector8 idx = math::IntVector8::Load(nbrPtr);
                    const math::FloatVector8 off = math::FloatVector8::Load(offPtr);
                    ax = off.MultiplyAdd(math::FloatVector8::Gather(xPtr, idx), ax);
                    nbrPtr += k_FloatLanes;
                    offPtr += k_FloatLanes;
                }

                (math::FloatVector8::Load(rhsPtr + i) - ax).Store(resBuf.data());

                const int32_t c0 = b * 2;
                coarsePtr[c0] = 0.25f * (resBuf[0] + resBuf[1] + resBuf[2] + resBuf[3]);

                if (c0 + 1 < coarseCount)
                {
                    coarsePtr[c0 + 1] = 0.25f * (resBuf[4] + resBuf[5] + resBuf[6] + resBuf[7]);
                }
            }
        };

        const int32_t blockCount = (lv.CellCount + k_FloatLanes - 1) / k_FloatLanes;
        const int32_t coarseCount = lv.CellCount / 4;
        const ResRestrictScalarCtx ctx{ &lv, rhs.data(), x.data(), out_coarse_rhs.data(), coarseCount };
        team.RunBlocks(blockCount, runRange, &ctx);
    }

    void ProlongAdd(std::span<const float> coarse, std::span<float> fine) noexcept
    {
        constexpr std::array<int32_t, k_FloatLanes> k_PairRepeat{ 0, 0, 0, 0, 1, 1, 1, 1 };
        const math::IntVector8 repeat = math::IntVector8::Load(k_PairRepeat.data());
        const size_t cn = coarse.size();
        size_t c = 0u;

        for (; c + 2u <= cn; c += 2u)
        {
            float* fineBase = fine.data() + c * 4u;
            const math::FloatVector8 value = math::FloatVector8::Gather(coarse.data() + c, repeat);

            (math::FloatVector8::Load(fineBase) + value).Store(fineBase);
        }

        for (; c < cn; ++c)
        {
            const size_t base = c * 4u;

            for (size_t k = 0u; k < 4u; ++k)
            {
                fine[base + k] += coarse[c];
            }
        }
    }

    void ProlongAddInterleaved(std::span<const float> coarse01, std::span<float> fine01) noexcept
    {
        const size_t cn = coarse01.size() / 2u;
        const float* cPtr = coarse01.data();
        float* fPtr = fine01.data();

        for (size_t c = 0u; c < cn; ++c)
        {
            const float cx0 = cPtr[c * 2u];
            const float cx1 = cPtr[c * 2u + 1u];
            float* dst = fPtr + c * 8u;
            dst[0] += cx0;
            dst[1] += cx1;
            dst[2] += cx0;
            dst[3] += cx1;
            dst[4] += cx0;
            dst[5] += cx1;
            dst[6] += cx0;
            dst[7] += cx1;
        }
    }

    void WidenInterleavedToDouble(std::span<const float> src01,
                                  std::span<double> out0,
                                  std::span<double> out1) noexcept
    {
        const size_t n = out0.size();
        const float* srcPtr = src01.data();
        double* dst0 = out0.data();
        double* dst1 = out1.data();

        for (size_t i = 0u; i < n; ++i)
        {
            dst0[i] = static_cast<double>(srcPtr[i * 2u]);
            dst1[i] = static_cast<double>(srcPtr[i * 2u + 1u]);
        }
    }

    void VCycleScalar(const ScalarMgHierarchy& hierarchy,
                      ScalarSolverWorkspace& ws,
                      int32_t level_idx,
                      const SolverParams& params,
                      SolverTeam& team) noexcept
    {
        const size_t lv = static_cast<size_t>(level_idx);
        const PackedScalarLevel& lvSys = hierarchy.Levels[lv];
        const float omega = static_cast<float>(params.JacobiOmega);

        if (lv + 1u == hierarchy.Levels.size())
        {
            if (params.CoarseSweeps <= 0)
            {
                std::ranges::fill(ws.X[lv], 0.0f);
            }
            else
            {
                DampedJacobiScalar(lvSys, ws.Rhs[lv], ws.X[lv], ws.Scratch[lv], params.CoarseSweeps, omega, true, team);
            }

            return;
        }

        if (params.PreSmoothSweeps <= 0)
        {
            std::ranges::fill(ws.X[lv], 0.0f);
        }
        else
        {
            DampedJacobiScalar(lvSys, ws.Rhs[lv], ws.X[lv], ws.Scratch[lv], params.PreSmoothSweeps, omega, true, team);
        }

        const size_t nextLv = lv + 1u;
        ResidualAndRestrictScalar(lvSys, ws.Rhs[lv], ws.X[lv], ws.Rhs[nextLv], team);

        VCycleScalar(hierarchy, ws, level_idx + 1, params, team);

        const size_t nextCellCount = static_cast<size_t>(hierarchy.Levels[nextLv].CellCount);
        ProlongAdd(std::span<const float>(ws.X[nextLv].data(), nextCellCount), ws.X[lv]);

        if (params.UseWCycle && level_idx > 0)
        {
            ResidualAndRestrictScalar(lvSys, ws.Rhs[lv], ws.X[lv], ws.Rhs[nextLv], team);
            VCycleScalar(hierarchy, ws, level_idx + 1, params, team);
            ProlongAdd(std::span<const float>(ws.X[nextLv].data(), nextCellCount), ws.X[lv]);
        }

        DampedJacobiScalar(lvSys, ws.Rhs[lv], ws.X[lv], ws.Scratch[lv], params.PostSmoothSweeps, omega, false, team);
    }

    void PrecondScalar(const ScalarMgHierarchy& hierarchy,
                       ScalarSolverWorkspace& ws,
                       const SolverParams& params,
                       std::span<const double> in,
                       std::span<double> out,
                       SolverTeam& team) noexcept
    {
        NarrowToFloat(in, std::span<float>(ws.Rhs[0].data(), in.size()));
        VCycleScalar(hierarchy, ws, 0, params, team);
        WidenToDouble(std::span<const float>(ws.X[0].data(), out.size()), out);
    }

    void DampedJacobiBlock2(const PackedBlock2Level& lv,
                            std::span<const float> rhs0,
                            std::span<const float> rhs1,
                            std::vector<float>& io_x01,
                            std::vector<float>& io_scratch01,
                            int32_t sweeps,
                            float omega,
                            bool zero_initial,
                            SolverTeam& team) noexcept
    {
        if (sweeps <= 0)
        {
            return;
        }

        struct JacobiBlock2Ctx
        {
            const PackedBlock2Level* Lv;
            const float* Rhs0;
            const float* Rhs1;
            const float* X01;
            float* Next01;
            float Omega;
        };

        const auto runZeroInitRange = [](const void* raw_ctx, int32_t begin_block, int32_t end_block) noexcept
        {
            const auto* ctx = static_cast<const JacobiBlock2Ctx*>(raw_ctx);
            const PackedBlock2Level& level = *ctx->Lv;
            const size_t diagStride = static_cast<size_t>(k_FloatLanes * 8);
            const float* rhs0Ptr = ctx->Rhs0;
            const float* rhs1Ptr = ctx->Rhs1;
            float* out01Ptr = ctx->Next01;
            const math::FloatVector8 vOmega = math::FloatVector8::Replicate(ctx->Omega);

            alignas(32) std::array<float, k_FloatLanes> out0Buf{};
            alignas(32) std::array<float, k_FloatLanes> out1Buf{};

            for (int32_t b = begin_block; b < end_block; ++b)
            {
                const int32_t i = b * k_FloatLanes;
                const float* id00Ptr = level.DiagAndInv.data() + static_cast<size_t>(b) * diagStride
                    + static_cast<size_t>(k_FloatLanes * 4);
                const float* id01Ptr = id00Ptr + k_FloatLanes;
                const float* id10Ptr = id01Ptr + k_FloatLanes;
                const float* id11Ptr = id10Ptr + k_FloatLanes;

                const math::FloatVector8 r0 = math::FloatVector8::Load(rhs0Ptr + i);
                const math::FloatVector8 r1 = math::FloatVector8::Load(rhs1Ptr + i);
                const math::FloatVector8 dx0 = math::FloatVector8::Load(id00Ptr) * r0
                    + math::FloatVector8::Load(id01Ptr) * r1;
                const math::FloatVector8 dx1 = math::FloatVector8::Load(id10Ptr) * r0
                    + math::FloatVector8::Load(id11Ptr) * r1;

                (vOmega * dx0).Store(out0Buf.data());
                (vOmega * dx1).Store(out1Buf.data());

                float* outPair = out01Ptr + static_cast<size_t>(i) * 2u;

                for (int32_t k = 0; k < k_FloatLanes; ++k)
                {
                    outPair[static_cast<size_t>(k) * 2u] = out0Buf[static_cast<size_t>(k)];
                    outPair[static_cast<size_t>(k) * 2u + 1u] = out1Buf[static_cast<size_t>(k)];
                }
            }
        };

        const auto runRange = [](const void* raw_ctx, int32_t begin_block, int32_t end_block) noexcept
        {
            const auto* ctx = static_cast<const JacobiBlock2Ctx*>(raw_ctx);
            const PackedBlock2Level& level = *ctx->Lv;
            const int32_t stencil = level.StencilSize;
            const bool sharedOff = level.SharedOffDiagonal;
            const size_t diagStride = static_cast<size_t>(k_FloatLanes * 8);
            const size_t nbrStride = static_cast<size_t>(stencil) * static_cast<size_t>(k_FloatLanes);
            const size_t offStride = nbrStride * (sharedOff ? 1u : 2u);
            const float* x01Ptr = ctx->X01;
            const float* rhs0Ptr = ctx->Rhs0;
            const float* rhs1Ptr = ctx->Rhs1;
            float* next01Ptr = ctx->Next01;
            const math::FloatVector8 vOmega = math::FloatVector8::Replicate(ctx->Omega);

            alignas(32) std::array<float, k_FloatLanes> x0Buf{};
            alignas(32) std::array<float, k_FloatLanes> x1Buf{};
            alignas(32) std::array<float, k_FloatLanes> out0Buf{};
            alignas(32) std::array<float, k_FloatLanes> out1Buf{};

            for (int32_t b = begin_block; b < end_block; ++b)
            {
                const int32_t i = b * k_FloatLanes;
                const float* d00Ptr = level.DiagAndInv.data() + static_cast<size_t>(b) * diagStride;
                const float* d01Ptr = d00Ptr + k_FloatLanes;
                const float* d10Ptr = d01Ptr + k_FloatLanes;
                const float* d11Ptr = d10Ptr + k_FloatLanes;
                const float* id00Ptr = d11Ptr + k_FloatLanes;
                const float* id01Ptr = id00Ptr + k_FloatLanes;
                const float* id10Ptr = id01Ptr + k_FloatLanes;
                const float* id11Ptr = id10Ptr + k_FloatLanes;
                const int32_t* nbrPtr = level.Nbr.data() + static_cast<size_t>(b) * nbrStride;
                const float* offPtr = level.Off.data() + static_cast<size_t>(b) * offStride;

                const float* pairPtr = x01Ptr + static_cast<size_t>(i) * 2u;

                for (int32_t k = 0; k < k_FloatLanes; ++k)
                {
                    x0Buf[static_cast<size_t>(k)] = pairPtr[static_cast<size_t>(k) * 2u];
                    x1Buf[static_cast<size_t>(k)] = pairPtr[static_cast<size_t>(k) * 2u + 1u];
                }

                const math::FloatVector8 vx0 = math::FloatVector8::Load(x0Buf.data());
                const math::FloatVector8 vx1 = math::FloatVector8::Load(x1Buf.data());

                math::FloatVector8 ax0 = math::FloatVector8::Load(d00Ptr) * vx0;
                ax0 = math::FloatVector8::Load(d01Ptr).MultiplyAdd(vx1, ax0);

                math::FloatVector8 ax1 = math::FloatVector8::Load(d10Ptr) * vx0;
                ax1 = math::FloatVector8::Load(d11Ptr).MultiplyAdd(vx1, ax1);

                // todo-ship: Off loads dominate o8 DRAM bandwidth (85% BW bound); if row-scaled by D^-1,
                // unpacking fp16 Off via AVX2 F16C (_mm256_cvtph_ps) cuts off-diagonal bandwidth by 50%.
                if (sharedOff)
                {
                    for (int32_t e = 0; e < stencil; ++e)
                    {
                        const math::IntVector8 nb = math::IntVector8::Load(nbrPtr);
                        const math::IntVector8 nb2 = nb + nb;
                        const math::FloatVector8 off = math::FloatVector8::Load(offPtr);
                        ax0 = off.MultiplyAdd(math::FloatVector8::Gather(x01Ptr, nb2), ax0);
                        ax1 = off.MultiplyAdd(math::FloatVector8::Gather(x01Ptr + 1, nb2), ax1);
                        nbrPtr += k_FloatLanes;
                        offPtr += k_FloatLanes;
                    }
                }
                else
                {
                    for (int32_t e = 0; e < stencil; ++e)
                    {
                        const math::IntVector8 nb = math::IntVector8::Load(nbrPtr);
                        const math::IntVector8 nb2 = nb + nb;
                        const math::FloatVector8 off00 = math::FloatVector8::Load(offPtr);
                        const math::FloatVector8 off11 = math::FloatVector8::Load(offPtr + k_FloatLanes);
                        ax0 = off00.MultiplyAdd(math::FloatVector8::Gather(x01Ptr, nb2), ax0);
                        ax1 = off11.MultiplyAdd(math::FloatVector8::Gather(x01Ptr + 1, nb2), ax1);
                        nbrPtr += k_FloatLanes;
                        offPtr += k_FloatLanes * 2;
                    }
                }

                const math::FloatVector8 r0 = math::FloatVector8::Load(rhs0Ptr + i) - ax0;
                const math::FloatVector8 r1 = math::FloatVector8::Load(rhs1Ptr + i) - ax1;
                const math::FloatVector8 dx0 = math::FloatVector8::Load(id00Ptr) * r0
                    + math::FloatVector8::Load(id01Ptr) * r1;
                const math::FloatVector8 dx1 = math::FloatVector8::Load(id10Ptr) * r0
                    + math::FloatVector8::Load(id11Ptr) * r1;

                vOmega.MultiplyAdd(dx0, vx0).Store(out0Buf.data());
                vOmega.MultiplyAdd(dx1, vx1).Store(out1Buf.data());

                float* outPair = next01Ptr + static_cast<size_t>(i) * 2u;

                for (int32_t k = 0; k < k_FloatLanes; ++k)
                {
                    outPair[static_cast<size_t>(k) * 2u] = out0Buf[static_cast<size_t>(k)];
                    outPair[static_cast<size_t>(k) * 2u + 1u] = out1Buf[static_cast<size_t>(k)];
                }
            }
        };

        const int32_t blockCount = (lv.CellCount + k_FloatLanes - 1) / k_FloatLanes;
        int32_t startSweep = 0;

        if (zero_initial)
        {
            const JacobiBlock2Ctx zeroCtx{ &lv, rhs0.data(), rhs1.data(), nullptr, io_x01.data(), omega };
            team.RunBlocks(blockCount, runZeroInitRange, &zeroCtx);
            startSweep = 1;
        }

        for (int32_t sw = startSweep; sw < sweeps; ++sw)
        {
            const JacobiBlock2Ctx ctx{ &lv, rhs0.data(), rhs1.data(), io_x01.data(), io_scratch01.data(), omega };
            team.RunBlocks(blockCount, runRange, &ctx);
            io_x01.swap(io_scratch01);
        }
    }

    void ResidualAndRestrictBlock2(const PackedBlock2Level& lv,
                                   std::span<const float> rhs0,
                                   std::span<const float> rhs1,
                                   std::span<const float> x01,
                                   std::span<float> out_coarse_rhs0,
                                   std::span<float> out_coarse_rhs1,
                                   SolverTeam& team) noexcept
    {
        struct ResRestrictBlock2Ctx
        {
            const PackedBlock2Level* Lv;
            const float* Rhs0;
            const float* Rhs1;
            const float* X01;
            float* CoarseRhs0;
            float* CoarseRhs1;
            int32_t CoarseCount;
        };

        const auto runRange = [](const void* raw_ctx, int32_t begin_block, int32_t end_block) noexcept
        {
            const auto* ctx = static_cast<const ResRestrictBlock2Ctx*>(raw_ctx);
            const PackedBlock2Level& level = *ctx->Lv;
            const int32_t stencil = level.StencilSize;
            const bool sharedOff = level.SharedOffDiagonal;
            const int32_t coarseCount = ctx->CoarseCount;
            const size_t diagStride = static_cast<size_t>(k_FloatLanes * 8);
            const size_t nbrStride = static_cast<size_t>(stencil) * static_cast<size_t>(k_FloatLanes);
            const size_t offStride = nbrStride * (sharedOff ? 1u : 2u);
            const float* x01Ptr = ctx->X01;
            const float* rhs0Ptr = ctx->Rhs0;
            const float* rhs1Ptr = ctx->Rhs1;
            float* c0Ptr = ctx->CoarseRhs0;
            float* c1Ptr = ctx->CoarseRhs1;

            alignas(32) std::array<float, k_FloatLanes> x0Buf{};
            alignas(32) std::array<float, k_FloatLanes> x1Buf{};
            alignas(32) std::array<float, k_FloatLanes> r0Buf{};
            alignas(32) std::array<float, k_FloatLanes> r1Buf{};

            for (int32_t b = begin_block; b < end_block; ++b)
            {
                const int32_t i = b * k_FloatLanes;
                const float* d00Ptr = level.DiagAndInv.data() + static_cast<size_t>(b) * diagStride;
                const float* d01Ptr = d00Ptr + k_FloatLanes;
                const float* d10Ptr = d01Ptr + k_FloatLanes;
                const float* d11Ptr = d10Ptr + k_FloatLanes;
                const int32_t* nbrPtr = level.Nbr.data() + static_cast<size_t>(b) * nbrStride;
                const float* offPtr = level.Off.data() + static_cast<size_t>(b) * offStride;

                const float* pairPtr = x01Ptr + static_cast<size_t>(i) * 2u;

                for (int32_t k = 0; k < k_FloatLanes; ++k)
                {
                    x0Buf[static_cast<size_t>(k)] = pairPtr[static_cast<size_t>(k) * 2u];
                    x1Buf[static_cast<size_t>(k)] = pairPtr[static_cast<size_t>(k) * 2u + 1u];
                }

                const math::FloatVector8 vx0 = math::FloatVector8::Load(x0Buf.data());
                const math::FloatVector8 vx1 = math::FloatVector8::Load(x1Buf.data());

                math::FloatVector8 ax0 = math::FloatVector8::Load(d00Ptr) * vx0;
                ax0 = math::FloatVector8::Load(d01Ptr).MultiplyAdd(vx1, ax0);

                math::FloatVector8 ax1 = math::FloatVector8::Load(d10Ptr) * vx0;
                ax1 = math::FloatVector8::Load(d11Ptr).MultiplyAdd(vx1, ax1);

                if (sharedOff)
                {
                    for (int32_t e = 0; e < stencil; ++e)
                    {
                        const math::IntVector8 nb = math::IntVector8::Load(nbrPtr);
                        const math::IntVector8 nb2 = nb + nb;
                        const math::FloatVector8 off = math::FloatVector8::Load(offPtr);
                        ax0 = off.MultiplyAdd(math::FloatVector8::Gather(x01Ptr, nb2), ax0);
                        ax1 = off.MultiplyAdd(math::FloatVector8::Gather(x01Ptr + 1, nb2), ax1);
                        nbrPtr += k_FloatLanes;
                        offPtr += k_FloatLanes;
                    }
                }
                else
                {
                    for (int32_t e = 0; e < stencil; ++e)
                    {
                        const math::IntVector8 nb = math::IntVector8::Load(nbrPtr);
                        const math::IntVector8 nb2 = nb + nb;
                        const math::FloatVector8 off00 = math::FloatVector8::Load(offPtr);
                        const math::FloatVector8 off11 = math::FloatVector8::Load(offPtr + k_FloatLanes);
                        ax0 = off00.MultiplyAdd(math::FloatVector8::Gather(x01Ptr, nb2), ax0);
                        ax1 = off11.MultiplyAdd(math::FloatVector8::Gather(x01Ptr + 1, nb2), ax1);
                        nbrPtr += k_FloatLanes;
                        offPtr += k_FloatLanes * 2;
                    }
                }

                (math::FloatVector8::Load(rhs0Ptr + i) - ax0).Store(r0Buf.data());
                (math::FloatVector8::Load(rhs1Ptr + i) - ax1).Store(r1Buf.data());

                const int32_t c0 = b * 2;
                c0Ptr[c0] = 0.25f * (r0Buf[0] + r0Buf[1] + r0Buf[2] + r0Buf[3]);
                c1Ptr[c0] = 0.25f * (r1Buf[0] + r1Buf[1] + r1Buf[2] + r1Buf[3]);

                if (c0 + 1 < coarseCount)
                {
                    c0Ptr[c0 + 1] = 0.25f * (r0Buf[4] + r0Buf[5] + r0Buf[6] + r0Buf[7]);
                    c1Ptr[c0 + 1] = 0.25f * (r1Buf[4] + r1Buf[5] + r1Buf[6] + r1Buf[7]);
                }
            }
        };

        const int32_t blockCount = (lv.CellCount + k_FloatLanes - 1) / k_FloatLanes;
        const int32_t coarseCount = lv.CellCount / 4;
        const ResRestrictBlock2Ctx ctx
        {
            &lv,
            rhs0.data(),
            rhs1.data(),
            x01.data(),
            out_coarse_rhs0.data(),
            out_coarse_rhs1.data(),
            coarseCount,
        };
        team.RunBlocks(blockCount, runRange, &ctx);
    }

    void VCycleBlock2(const Block2MgHierarchy& hierarchy,
                      Block2SolverWorkspace& ws,
                      int32_t level_idx,
                      const SolverParams& params,
                      SolverTeam& team) noexcept
    {
        const size_t lv = static_cast<size_t>(level_idx);
        const PackedBlock2Level& lvSys = hierarchy.Levels[lv];
        const float omega = static_cast<float>(params.JacobiOmega);

        if (lv + 1u == hierarchy.Levels.size())
        {
            if (params.CoarseSweeps <= 0)
            {
                std::ranges::fill(ws.X01[lv], 0.0f);
            }
            else
            {
                DampedJacobiBlock2(lvSys,
                                   ws.Rhs0[lv],
                                   ws.Rhs1[lv],
                                   ws.X01[lv],
                                   ws.Scratch01[lv],
                                   params.CoarseSweeps,
                                   omega,
                                   true,
                                   team);
            }

            return;
        }

        if (params.PreSmoothSweeps <= 0)
        {
            std::ranges::fill(ws.X01[lv], 0.0f);
        }
        else
        {
            DampedJacobiBlock2(lvSys,
                               ws.Rhs0[lv],
                               ws.Rhs1[lv],
                               ws.X01[lv],
                               ws.Scratch01[lv],
                               params.PreSmoothSweeps,
                               omega,
                               true,
                               team);
        }

        const size_t nextLv = lv + 1u;
        ResidualAndRestrictBlock2(lvSys,
                                  ws.Rhs0[lv],
                                  ws.Rhs1[lv],
                                  ws.X01[lv],
                                  ws.Rhs0[nextLv],
                                  ws.Rhs1[nextLv],
                                  team);

        VCycleBlock2(hierarchy, ws, level_idx + 1, params, team);

        const size_t nextCellCount = static_cast<size_t>(hierarchy.Levels[nextLv].CellCount);
        ProlongAddInterleaved(std::span<const float>(ws.X01[nextLv].data(), nextCellCount * 2u), ws.X01[lv]);
        DampedJacobiBlock2(lvSys,
                           ws.Rhs0[lv],
                           ws.Rhs1[lv],
                           ws.X01[lv],
                           ws.Scratch01[lv],
                           params.PostSmoothSweeps,
                           omega,
                           false,
                           team);
    }

    void PrecondBlock2(const Block2MgHierarchy& hierarchy,
                       Block2SolverWorkspace& ws,
                       const SolverParams& params,
                       std::span<const double> in0,
                       std::span<const double> in1,
                       std::span<double> out0,
                       std::span<double> out1,
                       SolverTeam& team) noexcept
    {
        NarrowToFloat(in0, std::span<float>(ws.Rhs0[0].data(), in0.size()));
        NarrowToFloat(in1, std::span<float>(ws.Rhs1[0].data(), in1.size()));
        VCycleBlock2(hierarchy, ws, 0, params, team);
        WidenInterleavedToDouble(ws.X01[0], out0, out1);
    }

} // end anon namespace

}
//NOLINTEND(readability-identifier-length)
