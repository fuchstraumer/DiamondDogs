#include "SphereSolver.hpp"
#include "ClimateMath.hpp"
#include "ClimateTypes.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>
#include <vector>

//NOLINTBEGIN(readability-identifier-length)
namespace planet::climate
{
    namespace
    {
    constexpr int32_t k_FloatLanes = 8;
    constexpr int32_t k_DoubleLanes = 4;
    constexpr double k_Tiny = 1e-30;

    struct DotPair
    {
        double Self;
        double Other;
    };

    double ElapsedMs(std::chrono::steady_clock::time_point start) noexcept;
    bool IsFiniteDouble(double value) noexcept;
    bool AllFiniteD(std::span<const double> v) noexcept;
    math::DoubleVector GatherDouble(const double* base, const int32_t* indices) noexcept;
    double RelativeResidualFromSquares(double res_sq, double rhs_sq) noexcept;
    const ScalarLinearSystem& GetScalarLevelSys(const ScalarMgHierarchy& hierarchy,
                                                size_t level_idx) noexcept;
    const Block2LinearSystem& GetBlock2LevelSys(const Block2MgHierarchy& hierarchy,
                                                size_t level_idx) noexcept;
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
    ScalarLinearSystem BuildCoarseScalarSystem(const ScalarLinearSystem& fine);
    Block2LinearSystem BuildCoarseBlock2System(const Block2LinearSystem& fine);
    void DampedJacobiScalar(const ScalarLinearSystem& sys,
                            std::span<const float> inv_diag,
                            std::span<const float> rhs,
                            std::vector<float>& io_x,
                            std::vector<float>& io_scratch,
                            int32_t sweeps,
                            float omega) noexcept;
    void ResidualScalar(const ScalarLinearSystem& sys,
                        std::span<const float> rhs,
                        std::span<const float> x,
                        std::span<float> out_res) noexcept;
    void Restrict(std::span<const float> fine, std::span<float> coarse) noexcept;
    void ProlongAdd(std::span<const float> coarse, std::span<float> fine) noexcept;
    void VCycleScalar(const ScalarMgHierarchy& hierarchy,
                      ScalarSolverWorkspace& ws,
                      int32_t level_idx,
                      const SolverParams& params) noexcept;
    void PrecondScalar(const ScalarMgHierarchy& hierarchy,
                       ScalarSolverWorkspace& ws,
                       const SolverParams& params,
                       std::span<const double> in,
                       std::span<double> out) noexcept;
    void DampedJacobiBlock2(const Block2LinearSystem& sys,
                            std::span<const float> inv_d00,
                            std::span<const float> inv_d01,
                            std::span<const float> inv_d10,
                            std::span<const float> inv_d11,
                            std::span<const float> rhs0,
                            std::span<const float> rhs1,
                            std::vector<float>& io_x0,
                            std::vector<float>& io_x1,
                            std::vector<float>& io_scratch0,
                            std::vector<float>& io_scratch1,
                            int32_t sweeps,
                            float omega) noexcept;
    void ResidualBlock2(const Block2LinearSystem& sys,
                        std::span<const float> rhs0,
                        std::span<const float> rhs1,
                        std::span<const float> x0,
                        std::span<const float> x1,
                        std::span<float> out_res0,
                        std::span<float> out_res1) noexcept;
    void VCycleBlock2(const Block2MgHierarchy& hierarchy,
                      Block2SolverWorkspace& ws,
                      int32_t level_idx,
                      const SolverParams& params) noexcept;
    void PrecondBlock2(const Block2MgHierarchy& hierarchy,
                       Block2SolverWorkspace& ws,
                       const SolverParams& params,
                       std::span<const double> in0,
                       std::span<const double> in1,
                       std::span<double> out0,
                       std::span<double> out1) noexcept;
    }

ScalarMgHierarchy BuildScalarMgHierarchy(const ScalarLinearSystem& sys, const SolverParams& params)
{
    const int32_t maxOrder = static_cast<int32_t>(sys.Order);
    const int32_t coarsestOrder = std::max(1, std::min(params.CoarsestOrder, maxOrder));
    const size_t levelCount = static_cast<size_t>(maxOrder - coarsestOrder + 1);

    ScalarMgHierarchy hierarchy{};
    hierarchy.Finest = &sys;
    hierarchy.CoarseSys.reserve(levelCount > 0u ? levelCount - 1u : 0u);
    hierarchy.InvDiag.resize(levelCount);

    for (size_t l = 1u; l < levelCount; ++l)
    {
        const ScalarLinearSystem& prev = (l == 1u) ? sys : hierarchy.CoarseSys[l - 2u];
        hierarchy.CoarseSys.push_back(BuildCoarseScalarSystem(prev));
    }

    for (size_t l = 0u; l < levelCount; ++l)
    {
        const ScalarLinearSystem& lvSys = GetScalarLevelSys(hierarchy, l);
        const size_t count = static_cast<size_t>(lvSys.CellCount);
        std::vector<float>& invD = hierarchy.InvDiag[l];
        invD.resize(count);

        for (size_t i = 0u; i < count; ++i)
        {
            const float d = lvSys.Diag[i];
            invD[i] = (std::abs(d) > 1e-30f) ? (1.0f / d) : 0.0f;
        }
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
    hierarchy.CoarseSys.reserve(levelCount > 0u ? levelCount - 1u : 0u);
    hierarchy.InvD00.resize(levelCount);
    hierarchy.InvD01.resize(levelCount);
    hierarchy.InvD10.resize(levelCount);
    hierarchy.InvD11.resize(levelCount);

    for (size_t l = 1u; l < levelCount; ++l)
    {
        const Block2LinearSystem& prev = (l == 1u) ? sys : hierarchy.CoarseSys[l - 2u];
        hierarchy.CoarseSys.push_back(BuildCoarseBlock2System(prev));
    }

    for (size_t l = 0u; l < levelCount; ++l)
    {
        const Block2LinearSystem& lvSys = GetBlock2LevelSys(hierarchy, l);
        const size_t count = static_cast<size_t>(lvSys.CellCount);
        hierarchy.InvD00[l].assign(count, 0.0f);
        hierarchy.InvD01[l].assign(count, 0.0f);
        hierarchy.InvD10[l].assign(count, 0.0f);
        hierarchy.InvD11[l].assign(count, 0.0f);

        for (size_t i = 0u; i < count; ++i)
        {
            const double d00 = static_cast<double>(lvSys.D00[i]);
            const double d01 = static_cast<double>(lvSys.D01[i]);
            const double d10 = static_cast<double>(lvSys.D10[i]);
            const double d11 = static_cast<double>(lvSys.D11[i]);
            const double det = d00 * d11 - d01 * d10;

            if (std::abs(det) <= k_Tiny)
            {
                continue;
            }

            const double invDet = 1.0 / det;
            hierarchy.InvD00[l][i] = static_cast<float>(d11 * invDet);
            hierarchy.InvD01[l][i] = static_cast<float>(-d01 * invDet);
            hierarchy.InvD10[l][i] = static_cast<float>(-d10 * invDet);
            hierarchy.InvD11[l][i] = static_cast<float>(d00 * invDet);
        }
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

    if (hierarchy.Finest == nullptr)
    {
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    const ScalarLinearSystem& sys = *hierarchy.Finest;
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
    ApplyScalarDouble(sys, x, r);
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
        PrecondScalar(hierarchy, workspace, params, p, pHat);
        ApplyScalarDouble(sys, pHat, v);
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

        PrecondScalar(hierarchy, workspace, params, s, sHat);
        ApplyScalarDouble(sys, sHat, t);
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
    ApplyScalarDouble(sys, x, r);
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

    if (hierarchy.Finest == nullptr)
    {
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    const Block2LinearSystem& sys = *hierarchy.Finest;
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
    ApplyBlock2Double(sys, x0, x1, r0, r1);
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
        PrecondBlock2(hierarchy, workspace, params, p0, p1, pHat0, pHat1);
        ApplyBlock2Double(sys, pHat0, pHat1, v0, v1);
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

        PrecondBlock2(hierarchy, workspace, params, s0, s1, sHat0, sHat1);
        ApplyBlock2Double(sys, sHat0, sHat1, t0, t1);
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

    ApplyBlock2Double(sys, x0, x1, r0, r1);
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

    const ScalarLinearSystem& GetScalarLevelSys(const ScalarMgHierarchy& hierarchy,
                                                size_t level_idx) noexcept
    {
        return (level_idx == 0u) ? *hierarchy.Finest : hierarchy.CoarseSys[level_idx - 1u];
    }

    const Block2LinearSystem& GetBlock2LevelSys(const Block2MgHierarchy& hierarchy,
                                                size_t level_idx) noexcept
    {
        return (level_idx == 0u) ? *hierarchy.Finest : hierarchy.CoarseSys[level_idx - 1u];
    }

    void PrepareScalarWorkspace(const ScalarMgHierarchy& hierarchy, ScalarSolverWorkspace& ws)
    {
        const size_t levelCount = hierarchy.InvDiag.size();
        ws.X.resize(levelCount);
        ws.Rhs.resize(levelCount);
        ws.Res.resize(levelCount);

        for (size_t l = 0u; l < levelCount; ++l)
        {
            const size_t count = static_cast<size_t>(GetScalarLevelSys(hierarchy, l).CellCount);
            ws.X[l].resize(count);
            ws.Rhs[l].resize(count);
            ws.Res[l].resize(count);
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
        const size_t levelCount = hierarchy.InvD00.size();
        ws.X0.resize(levelCount);
        ws.X1.resize(levelCount);
        ws.Rhs0.resize(levelCount);
        ws.Rhs1.resize(levelCount);
        ws.Res0.resize(levelCount);
        ws.Res1.resize(levelCount);

        for (size_t l = 0u; l < levelCount; ++l)
        {
            const size_t count = static_cast<size_t>(GetBlock2LevelSys(hierarchy, l).CellCount);
            ws.X0[l].resize(count);
            ws.X1[l].resize(count);
            ws.Rhs0[l].resize(count);
            ws.Rhs1[l].resize(count);
            ws.Res0[l].resize(count);
            ws.Res1[l].resize(count);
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

    void DampedJacobiScalar(const ScalarLinearSystem& sys,
                            std::span<const float> inv_diag,
                            std::span<const float> rhs,
                            std::vector<float>& io_x,
                            std::vector<float>& io_scratch,
                            int32_t sweeps,
                            float omega) noexcept
    {
        const int32_t n = sys.CellCount;
        const int32_t stencil = sys.StencilSize;
        const float* diagPtr = sys.Diag.data();
        const float* invDPtr = inv_diag.data();
        const float* rhsPtr = rhs.data();
        const math::FloatVector8 vOmega = math::FloatVector8::Replicate(omega);

        for (int32_t sw = 0; sw < sweeps; ++sw)
        {
            const float* xPtr = io_x.data();
            float* nextPtr = io_scratch.data();
            int32_t i = 0;

            for (; i + 8 <= n; i += 8)
            {
                const math::FloatVector8 vx = math::FloatVector8::Load(xPtr + i);
                math::FloatVector8 ax = math::FloatVector8::Load(diagPtr + i) * vx;

                for (int32_t e = 0; e < stencil; ++e)
                {
                    const size_t eIdx = static_cast<size_t>(e);
                    const math::IntVector8 idx = math::IntVector8::Load(sys.Nbr[eIdx].data() + i);
                    ax = math::FloatVector8::Load(sys.Off[eIdx].data() + i)
                             .MultiplyAdd(math::FloatVector8::Gather(xPtr, idx), ax);
                }

                const math::FloatVector8 res = math::FloatVector8::Load(rhsPtr + i) - ax;
                const math::FloatVector8 step = vOmega * math::FloatVector8::Load(invDPtr + i);
                step.MultiplyAdd(res, vx).Store(nextPtr + i);
            }

            for (; i < n; ++i)
            {
                const size_t s = static_cast<size_t>(i);
                float ax = diagPtr[s] * xPtr[s];

                for (int32_t e = 0; e < stencil; ++e)
                {
                    const size_t eIdx = static_cast<size_t>(e);
                    ax += sys.Off[eIdx][s] * xPtr[sys.Nbr[eIdx][s]];
                }

                nextPtr[s] = xPtr[s] + omega * invDPtr[s] * (rhsPtr[s] - ax);
            }

            io_x.swap(io_scratch);
        }
    }

    void ResidualScalar(const ScalarLinearSystem& sys,
                        std::span<const float> rhs,
                        std::span<const float> x,
                        std::span<float> out_res) noexcept
    {
        const int32_t n = sys.CellCount;
        const int32_t stencil = sys.StencilSize;
        const float* xPtr = x.data();
        const float* diagPtr = sys.Diag.data();
        const float* rhsPtr = rhs.data();
        float* outPtr = out_res.data();

        int32_t i = 0;

        for (; i + 8 <= n; i += 8)
        {
            math::FloatVector8 ax = math::FloatVector8::Load(diagPtr + i) * math::FloatVector8::Load(xPtr + i);

            for (int32_t e = 0; e < stencil; ++e)
            {
                const size_t eIdx = static_cast<size_t>(e);
                const math::IntVector8 idx = math::IntVector8::Load(sys.Nbr[eIdx].data() + i);
                ax = math::FloatVector8::Load(sys.Off[eIdx].data() + i)
                         .MultiplyAdd(math::FloatVector8::Gather(xPtr, idx), ax);
            }

            (math::FloatVector8::Load(rhsPtr + i) - ax).Store(outPtr + i);
        }

        for (; i < n; ++i)
        {
            const size_t s = static_cast<size_t>(i);
            float ax = diagPtr[s] * xPtr[s];

            for (int32_t e = 0; e < stencil; ++e)
            {
                const size_t eIdx = static_cast<size_t>(e);
                ax += sys.Off[eIdx][s] * xPtr[sys.Nbr[eIdx][s]];
            }

            outPtr[s] = rhsPtr[s] - ax;
        }
    }

    void Restrict(std::span<const float> fine, std::span<float> coarse) noexcept
    {
        constexpr std::array<int32_t, k_FloatLanes> k_QuadStride{ 0, 4, 8, 12, 16, 20, 24, 28 };
        const math::IntVector8 stride = math::IntVector8::Load(k_QuadStride.data());
        const math::FloatVector8 quarter = math::FloatVector8::Replicate(0.25f);
        const size_t cn = coarse.size();
        size_t c = 0u;

        for (; c + k_FloatLanes <= cn; c += k_FloatLanes)
        {
            const float* base = fine.data() + c * 4u;
            const math::FloatVector8 sum01 = math::FloatVector8::Gather(base, stride)
                + math::FloatVector8::Gather(base + 1, stride);
            const math::FloatVector8 sum012 = sum01 + math::FloatVector8::Gather(base + 2, stride);

            (quarter * (sum012 + math::FloatVector8::Gather(base + 3, stride))).Store(coarse.data() + c);
        }

        for (; c < cn; ++c)
        {
            const size_t base = c * 4u;
            coarse[c] = 0.25f * (fine[base + 0u] + fine[base + 1u] + fine[base + 2u] + fine[base + 3u]);
        }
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

    void VCycleScalar(const ScalarMgHierarchy& hierarchy,
                      ScalarSolverWorkspace& ws,
                      int32_t level_idx,
                      const SolverParams& params) noexcept
    {
        const size_t lv = static_cast<size_t>(level_idx);
        const ScalarLinearSystem& lvSys = GetScalarLevelSys(hierarchy, lv);
        const float omega = static_cast<float>(params.JacobiOmega);

        if (lv + 1u == hierarchy.InvDiag.size())
        {
            DampedJacobiScalar(lvSys, hierarchy.InvDiag[lv], ws.Rhs[lv], ws.X[lv], ws.Res[lv], params.CoarseSweeps, omega);
            return;
        }

        DampedJacobiScalar(lvSys, hierarchy.InvDiag[lv], ws.Rhs[lv], ws.X[lv], ws.Res[lv], params.PreSmoothSweeps, omega);
        ResidualScalar(lvSys, ws.Rhs[lv], ws.X[lv], ws.Res[lv]);

        const size_t nextLv = lv + 1u;
        Restrict(ws.Res[lv], ws.Rhs[nextLv]);
        std::ranges::fill(ws.X[nextLv], 0.0f);

        VCycleScalar(hierarchy, ws, level_idx + 1, params);

        ProlongAdd(ws.X[nextLv], ws.X[lv]);

        if (params.UseWCycle && level_idx > 0)
        {
            ResidualScalar(lvSys, ws.Rhs[lv], ws.X[lv], ws.Res[lv]);
            Restrict(ws.Res[lv], ws.Rhs[nextLv]);
            std::ranges::fill(ws.X[nextLv], 0.0f);
            VCycleScalar(hierarchy, ws, level_idx + 1, params);
            ProlongAdd(ws.X[nextLv], ws.X[lv]);
        }

        DampedJacobiScalar(lvSys, hierarchy.InvDiag[lv], ws.Rhs[lv], ws.X[lv], ws.Res[lv], params.PostSmoothSweeps, omega);
    }

    void PrecondScalar(const ScalarMgHierarchy& hierarchy,
                       ScalarSolverWorkspace& ws,
                       const SolverParams& params,
                       std::span<const double> in,
                       std::span<double> out) noexcept
    {
        NarrowToFloat(in, ws.Rhs[0]);
        std::ranges::fill(ws.X[0], 0.0f);
        VCycleScalar(hierarchy, ws, 0, params);
        WidenToDouble(ws.X[0], out);
    }

    void DampedJacobiBlock2(const Block2LinearSystem& sys,
                            std::span<const float> inv_d00,
                            std::span<const float> inv_d01,
                            std::span<const float> inv_d10,
                            std::span<const float> inv_d11,
                            std::span<const float> rhs0,
                            std::span<const float> rhs1,
                            std::vector<float>& io_x0,
                            std::vector<float>& io_x1,
                            std::vector<float>& io_scratch0,
                            std::vector<float>& io_scratch1,
                            int32_t sweeps,
                            float omega) noexcept
    {
        const int32_t n = sys.CellCount;
        const int32_t stencil = sys.StencilSize;
        const bool sharedOff = sys.SharedOffDiagonal;
        const float* d00Ptr = sys.D00.data();
        const float* d01Ptr = sys.D01.data();
        const float* d10Ptr = sys.D10.data();
        const float* d11Ptr = sys.D11.data();
        const float* id00Ptr = inv_d00.data();
        const float* id01Ptr = inv_d01.data();
        const float* id10Ptr = inv_d10.data();
        const float* id11Ptr = inv_d11.data();
        const float* rhs0Ptr = rhs0.data();
        const float* rhs1Ptr = rhs1.data();
        const math::FloatVector8 vOmega = math::FloatVector8::Replicate(omega);

        for (int32_t sw = 0; sw < sweeps; ++sw)
        {
            const float* x0Ptr = io_x0.data();
            const float* x1Ptr = io_x1.data();
            float* next0Ptr = io_scratch0.data();
            float* next1Ptr = io_scratch1.data();
            int32_t i = 0;

            if (sharedOff)
            {
                for (; i + 8 <= n; i += 8)
                {
                    const math::FloatVector8 vx0 = math::FloatVector8::Load(x0Ptr + i);
                    const math::FloatVector8 vx1 = math::FloatVector8::Load(x1Ptr + i);

                    math::FloatVector8 ax0 = math::FloatVector8::Load(d00Ptr + i) * vx0;
                    ax0 = math::FloatVector8::Load(d01Ptr + i).MultiplyAdd(vx1, ax0);

                    math::FloatVector8 ax1 = math::FloatVector8::Load(d10Ptr + i) * vx0;
                    ax1 = math::FloatVector8::Load(d11Ptr + i).MultiplyAdd(vx1, ax1);

                    for (int32_t e = 0; e < stencil; ++e)
                    {
                        const size_t eIdx = static_cast<size_t>(e);
                        const math::IntVector8 nb = math::IntVector8::Load(sys.Nbr[eIdx].data() + i);
                        const math::FloatVector8 off = math::FloatVector8::Load(sys.Off00[eIdx].data() + i);
                        ax0 = off.MultiplyAdd(math::FloatVector8::Gather(x0Ptr, nb), ax0);
                        ax1 = off.MultiplyAdd(math::FloatVector8::Gather(x1Ptr, nb), ax1);
                    }

                    const math::FloatVector8 r0 = math::FloatVector8::Load(rhs0Ptr + i) - ax0;
                    const math::FloatVector8 r1 = math::FloatVector8::Load(rhs1Ptr + i) - ax1;
                    const math::FloatVector8 dx0 = math::FloatVector8::Load(id00Ptr + i) * r0
                        + math::FloatVector8::Load(id01Ptr + i) * r1;
                    const math::FloatVector8 dx1 = math::FloatVector8::Load(id10Ptr + i) * r0
                        + math::FloatVector8::Load(id11Ptr + i) * r1;

                    vOmega.MultiplyAdd(dx0, vx0).Store(next0Ptr + i);
                    vOmega.MultiplyAdd(dx1, vx1).Store(next1Ptr + i);
                }
            }
            else
            {
                for (; i + 8 <= n; i += 8)
                {
                    const math::FloatVector8 vx0 = math::FloatVector8::Load(x0Ptr + i);
                    const math::FloatVector8 vx1 = math::FloatVector8::Load(x1Ptr + i);

                    math::FloatVector8 ax0 = math::FloatVector8::Load(d00Ptr + i) * vx0;
                    ax0 = math::FloatVector8::Load(d01Ptr + i).MultiplyAdd(vx1, ax0);

                    math::FloatVector8 ax1 = math::FloatVector8::Load(d10Ptr + i) * vx0;
                    ax1 = math::FloatVector8::Load(d11Ptr + i).MultiplyAdd(vx1, ax1);

                    for (int32_t e = 0; e < stencil; ++e)
                    {
                        const size_t eIdx = static_cast<size_t>(e);
                        const math::IntVector8 nb = math::IntVector8::Load(sys.Nbr[eIdx].data() + i);
                        ax0 = math::FloatVector8::Load(sys.Off00[eIdx].data() + i)
                                  .MultiplyAdd(math::FloatVector8::Gather(x0Ptr, nb), ax0);
                        ax1 = math::FloatVector8::Load(sys.Off11[eIdx].data() + i)
                                  .MultiplyAdd(math::FloatVector8::Gather(x1Ptr, nb), ax1);
                    }

                    const math::FloatVector8 r0 = math::FloatVector8::Load(rhs0Ptr + i) - ax0;
                    const math::FloatVector8 r1 = math::FloatVector8::Load(rhs1Ptr + i) - ax1;
                    const math::FloatVector8 dx0 = math::FloatVector8::Load(id00Ptr + i) * r0
                        + math::FloatVector8::Load(id01Ptr + i) * r1;
                    const math::FloatVector8 dx1 = math::FloatVector8::Load(id10Ptr + i) * r0
                        + math::FloatVector8::Load(id11Ptr + i) * r1;

                    vOmega.MultiplyAdd(dx0, vx0).Store(next0Ptr + i);
                    vOmega.MultiplyAdd(dx1, vx1).Store(next1Ptr + i);
                }
            }

            for (; i < n; ++i)
            {
                const size_t s = static_cast<size_t>(i);
                float ax0 = d00Ptr[s] * x0Ptr[s] + d01Ptr[s] * x1Ptr[s];
                float ax1 = d10Ptr[s] * x0Ptr[s] + d11Ptr[s] * x1Ptr[s];

                for (int32_t e = 0; e < stencil; ++e)
                {
                    const size_t eIdx = static_cast<size_t>(e);
                    const size_t nb = static_cast<size_t>(sys.Nbr[eIdx][s]);
                    const float o00 = sys.Off00[eIdx][s];
                    const float o11 = sharedOff ? o00 : sys.Off11[eIdx][s];
                    ax0 += o00 * x0Ptr[nb];
                    ax1 += o11 * x1Ptr[nb];
                }

                const float r0 = rhs0Ptr[s] - ax0;
                const float r1 = rhs1Ptr[s] - ax1;
                next0Ptr[s] = x0Ptr[s] + omega * ((id00Ptr[s] * r0) + (id01Ptr[s] * r1));
                next1Ptr[s] = x1Ptr[s] + omega * ((id10Ptr[s] * r0) + (id11Ptr[s] * r1));
            }

            io_x0.swap(io_scratch0);
            io_x1.swap(io_scratch1);
        }
    }

    void ResidualBlock2(const Block2LinearSystem& sys,
                        std::span<const float> rhs0,
                        std::span<const float> rhs1,
                        std::span<const float> x0,
                        std::span<const float> x1,
                        std::span<float> out_res0,
                        std::span<float> out_res1) noexcept
    {
        const int32_t n = sys.CellCount;
        const int32_t stencil = sys.StencilSize;
        const bool sharedOff = sys.SharedOffDiagonal;
        const float* x0Ptr = x0.data();
        const float* x1Ptr = x1.data();
        const float* rhs0Ptr = rhs0.data();
        const float* rhs1Ptr = rhs1.data();
        float* out0Ptr = out_res0.data();
        float* out1Ptr = out_res1.data();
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

                math::FloatVector8 ax0 = math::FloatVector8::Load(d00Ptr + i) * vx0;
                ax0 = math::FloatVector8::Load(d01Ptr + i).MultiplyAdd(vx1, ax0);

                math::FloatVector8 ax1 = math::FloatVector8::Load(d10Ptr + i) * vx0;
                ax1 = math::FloatVector8::Load(d11Ptr + i).MultiplyAdd(vx1, ax1);

                for (int32_t e = 0; e < stencil; ++e)
                {
                    const size_t eIdx = static_cast<size_t>(e);
                    const math::IntVector8 nb = math::IntVector8::Load(sys.Nbr[eIdx].data() + i);
                    const math::FloatVector8 off = math::FloatVector8::Load(sys.Off00[eIdx].data() + i);
                    ax0 = off.MultiplyAdd(math::FloatVector8::Gather(x0Ptr, nb), ax0);
                    ax1 = off.MultiplyAdd(math::FloatVector8::Gather(x1Ptr, nb), ax1);
                }

                (math::FloatVector8::Load(rhs0Ptr + i) - ax0).Store(out0Ptr + i);
                (math::FloatVector8::Load(rhs1Ptr + i) - ax1).Store(out1Ptr + i);
            }
        }
        else
        {
            for (; i + 8 <= n; i += 8)
            {
                const math::FloatVector8 vx0 = math::FloatVector8::Load(x0Ptr + i);
                const math::FloatVector8 vx1 = math::FloatVector8::Load(x1Ptr + i);

                math::FloatVector8 ax0 = math::FloatVector8::Load(d00Ptr + i) * vx0;
                ax0 = math::FloatVector8::Load(d01Ptr + i).MultiplyAdd(vx1, ax0);

                math::FloatVector8 ax1 = math::FloatVector8::Load(d10Ptr + i) * vx0;
                ax1 = math::FloatVector8::Load(d11Ptr + i).MultiplyAdd(vx1, ax1);

                for (int32_t e = 0; e < stencil; ++e)
                {
                    const size_t eIdx = static_cast<size_t>(e);
                    const math::IntVector8 nb = math::IntVector8::Load(sys.Nbr[eIdx].data() + i);
                    ax0 = math::FloatVector8::Load(sys.Off00[eIdx].data() + i)
                              .MultiplyAdd(math::FloatVector8::Gather(x0Ptr, nb), ax0);
                    ax1 = math::FloatVector8::Load(sys.Off11[eIdx].data() + i)
                              .MultiplyAdd(math::FloatVector8::Gather(x1Ptr, nb), ax1);
                }

                (math::FloatVector8::Load(rhs0Ptr + i) - ax0).Store(out0Ptr + i);
                (math::FloatVector8::Load(rhs1Ptr + i) - ax1).Store(out1Ptr + i);
            }
        }

        for (; i < n; ++i)
        {
            const size_t s = static_cast<size_t>(i);
            float ax0 = d00Ptr[s] * x0Ptr[s] + d01Ptr[s] * x1Ptr[s];
            float ax1 = d10Ptr[s] * x0Ptr[s] + d11Ptr[s] * x1Ptr[s];

            for (int32_t e = 0; e < stencil; ++e)
            {
                const size_t eIdx = static_cast<size_t>(e);
                const size_t nb = static_cast<size_t>(sys.Nbr[eIdx][s]);
                const float o00 = sys.Off00[eIdx][s];
                const float o11 = sharedOff ? o00 : sys.Off11[eIdx][s];
                ax0 += o00 * x0Ptr[nb];
                ax1 += o11 * x1Ptr[nb];
            }

            out0Ptr[s] = rhs0Ptr[s] - ax0;
            out1Ptr[s] = rhs1Ptr[s] - ax1;
        }
    }

    void VCycleBlock2(const Block2MgHierarchy& hierarchy,
                      Block2SolverWorkspace& ws,
                      int32_t level_idx,
                      const SolverParams& params) noexcept
    {
        const size_t lv = static_cast<size_t>(level_idx);
        const Block2LinearSystem& lvSys = GetBlock2LevelSys(hierarchy, lv);
        const float omega = static_cast<float>(params.JacobiOmega);

        if (lv + 1u == hierarchy.InvD00.size())
        {
            DampedJacobiBlock2(lvSys,
                               hierarchy.InvD00[lv],
                               hierarchy.InvD01[lv],
                               hierarchy.InvD10[lv],
                               hierarchy.InvD11[lv],
                               ws.Rhs0[lv],
                               ws.Rhs1[lv],
                               ws.X0[lv],
                               ws.X1[lv],
                               ws.Res0[lv],
                               ws.Res1[lv],
                               params.CoarseSweeps,
                               omega);
            return;
        }

        DampedJacobiBlock2(lvSys,
                           hierarchy.InvD00[lv],
                           hierarchy.InvD01[lv],
                           hierarchy.InvD10[lv],
                           hierarchy.InvD11[lv],
                           ws.Rhs0[lv],
                           ws.Rhs1[lv],
                           ws.X0[lv],
                           ws.X1[lv],
                           ws.Res0[lv],
                           ws.Res1[lv],
                           params.PreSmoothSweeps,
                           omega);
        ResidualBlock2(lvSys, ws.Rhs0[lv], ws.Rhs1[lv], ws.X0[lv], ws.X1[lv], ws.Res0[lv], ws.Res1[lv]);

        const size_t nextLv = lv + 1u;
        Restrict(ws.Res0[lv], ws.Rhs0[nextLv]);
        Restrict(ws.Res1[lv], ws.Rhs1[nextLv]);
        std::ranges::fill(ws.X0[nextLv], 0.0f);
        std::ranges::fill(ws.X1[nextLv], 0.0f);

        VCycleBlock2(hierarchy, ws, level_idx + 1, params);

        ProlongAdd(ws.X0[nextLv], ws.X0[lv]);
        ProlongAdd(ws.X1[nextLv], ws.X1[lv]);
        DampedJacobiBlock2(lvSys,
                           hierarchy.InvD00[lv],
                           hierarchy.InvD01[lv],
                           hierarchy.InvD10[lv],
                           hierarchy.InvD11[lv],
                           ws.Rhs0[lv],
                           ws.Rhs1[lv],
                           ws.X0[lv],
                           ws.X1[lv],
                           ws.Res0[lv],
                           ws.Res1[lv],
                           params.PostSmoothSweeps,
                           omega);
    }

    void PrecondBlock2(const Block2MgHierarchy& hierarchy,
                       Block2SolverWorkspace& ws,
                       const SolverParams& params,
                       std::span<const double> in0,
                       std::span<const double> in1,
                       std::span<double> out0,
                       std::span<double> out1) noexcept
    {
        NarrowToFloat(in0, ws.Rhs0[0]);
        NarrowToFloat(in1, ws.Rhs1[0]);
        std::ranges::fill(ws.X0[0], 0.0f);
        std::ranges::fill(ws.X1[0], 0.0f);
        VCycleBlock2(hierarchy, ws, 0, params);
        WidenToDouble(ws.X0[0], out0);
        WidenToDouble(ws.X1[0], out1);
    }
    }
}
//NOLINTEND(readability-identifier-length)
