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
#include <vector>

//NOLINTBEGIN(readability-identifier-length)
namespace planet::climate
{
    namespace
    {
    constexpr int32_t k_FloatLanes = 8;
    constexpr int32_t k_DoubleLanes = 4;
    constexpr double k_Tiny = 1e-30;

    struct ScalarMgLevel
    {
        ScalarLinearSystem Sys;
        std::vector<float> InvDiag;
        std::vector<float> X;
        std::vector<float> Rhs;
        std::vector<float> Res;
        std::vector<float> Tmp;
    };

    struct Block2MgLevel
    {
        Block2LinearSystem Sys;
        std::vector<float> InvD00;
        std::vector<float> InvD01;
        std::vector<float> InvD10;
        std::vector<float> InvD11;
        std::vector<float> X0;
        std::vector<float> X1;
        std::vector<float> Rhs0;
        std::vector<float> Rhs1;
        std::vector<float> Res0;
        std::vector<float> Res1;
        std::vector<float> Tmp0;
        std::vector<float> Tmp1;
    };

    double ElapsedMs(std::chrono::steady_clock::time_point start) noexcept;
    bool IsFiniteDouble(double value) noexcept;
    bool AllFiniteD(std::span<const double> v) noexcept;
    math::DoubleVector GatherDouble(const double* base, const int32_t* indices) noexcept;
    void ApplyScalarDouble(const ScalarLinearSystem& sys,
                           std::span<const double> x,
                           std::span<double> out_ax) noexcept;
    void ApplyBlock2Double(const Block2LinearSystem& sys,
                           std::span<const double> x0,
                           std::span<const double> x1,
                           std::span<double> out_ax0,
                           std::span<double> out_ax1) noexcept;
    double RelativeResidualFromSquares(double res_sq, double rhs_sq) noexcept;
    void BuildScalarLevels(const ScalarLinearSystem& sys,
                           const SolverParams& params,
                           std::vector<ScalarMgLevel>& out_levels);
    void BuildBlock2Levels(const Block2LinearSystem& sys,
                           const SolverParams& params,
                           std::vector<Block2MgLevel>& out_levels);
    void PrecondScalar(std::vector<ScalarMgLevel>& levels,
                       const SolverParams& params,
                       std::span<const double> in,
                       std::span<double> out) noexcept;
    void PrecondBlock2(std::vector<Block2MgLevel>& levels,
                       const SolverParams& params,
                       std::span<const double> in0,
                       std::span<const double> in1,
                       std::span<double> out0,
                       std::span<double> out1) noexcept;

    ScalarLinearSystem BuildCoarseScalarSystem(const ScalarLinearSystem& fine);
    Block2LinearSystem BuildCoarseBlock2System(const Block2LinearSystem& fine);

    void DampedJacobiScalar(ScalarMgLevel& level, int32_t sweeps, float omega) noexcept;
    void ResidualScalar(const ScalarLinearSystem& sys,
                        std::span<const float> rhs,
                        std::span<const float> x,
                        std::span<float> out_res) noexcept;
    void Restrict(std::span<const float> fine, std::span<float> coarse) noexcept;
    void ProlongAdd(std::span<const float> coarse, std::span<float> fine) noexcept;
    void VCycleScalar(std::vector<ScalarMgLevel>& levels,
                      int32_t level_idx,
                      const SolverParams& params) noexcept;

    void DampedJacobiBlock2(Block2MgLevel& level, int32_t sweeps, float omega) noexcept;
    void ResidualBlock2(const Block2LinearSystem& sys,
                        std::span<const float> rhs0,
                        std::span<const float> rhs1,
                        std::span<const float> x0,
                        std::span<const float> x1,
                        std::span<float> out_res0,
                        std::span<float> out_res1) noexcept;
    void VCycleBlock2(std::vector<Block2MgLevel>& levels,
                      int32_t level_idx,
                      const SolverParams& params) noexcept;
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
    const float* x0Ptr = x0.data();
    const float* x1Ptr = x1.data();
    float* out0Ptr = out_ax0.data();
    float* out1Ptr = out_ax1.data();

    const float* d00Ptr = sys.D00.data();
    const float* d01Ptr = sys.D01.data();
    const float* d10Ptr = sys.D10.data();
    const float* d11Ptr = sys.D11.data();

    int32_t i = 0;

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
            const math::FloatVector8 nx0 = math::FloatVector8::Gather(x0Ptr, nb);
            const math::FloatVector8 nx1 = math::FloatVector8::Gather(x1Ptr, nb);

            s0 = math::FloatVector8::Load(sys.Off00[eIdx].data() + i).MultiplyAdd(nx0, s0);
            s0 = math::FloatVector8::Load(sys.Off01[eIdx].data() + i).MultiplyAdd(nx1, s0);
            s1 = math::FloatVector8::Load(sys.Off10[eIdx].data() + i).MultiplyAdd(nx0, s1);
            s1 = math::FloatVector8::Load(sys.Off11[eIdx].data() + i).MultiplyAdd(nx1, s1);
        }

        s0.Store(out0Ptr + i);
        s1.Store(out1Ptr + i);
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
            s0 += sys.Off00[eIdx][s] * x0Ptr[nb] + sys.Off01[eIdx][s] * x1Ptr[nb];
            s1 += sys.Off10[eIdx][s] * x0Ptr[nb] + sys.Off11[eIdx][s] * x1Ptr[nb];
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

SolveStats SolveScalar(const ScalarLinearSystem& sys,
                       std::span<const float> rhs,
                       std::span<double> x,
                       const SolverParams& params)
{
    const auto tStart = std::chrono::steady_clock::now();
    SolveStats stats{};

    const size_t nSize = static_cast<size_t>(sys.CellCount);

    if (sys.CellCount <= 0 || rhs.size() != nSize || x.size() != nSize || params.MaxIterations <= 0)
    {
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    const double rhsNorm = std::sqrt(DotDouble(rhs, rhs));

    if (rhsNorm <= 0.0)
    {
        std::ranges::fill(x, 0.0);
        stats.Status = ClimateError::Success;
        stats.TrueRelResidual = 0.0;
        stats.SolveTimeMs = ElapsedMs(tStart);
        return stats;
    }

    std::vector<ScalarMgLevel> levels;
    BuildScalarLevels(sys, params, levels);

    std::vector<double> bVec(nSize);
    std::vector<double> r(nSize);
    std::vector<double> rHat(nSize);
    std::vector<double> p(nSize, 0.0);
    std::vector<double> v(nSize, 0.0);
    std::vector<double> s(nSize, 0.0);
    std::vector<double> t(nSize, 0.0);
    std::vector<double> pHat(nSize, 0.0);
    std::vector<double> sHat(nSize, 0.0);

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
            AxpyDouble(p, -omega, v);
            ScaleAddDouble(p, beta, r);
        }

        rho = rhoNew;
        PrecondScalar(levels, params, p, pHat);
        ApplyScalarDouble(sys, pHat, v);
        const double rHatDotV = DotDouble(rHat, v);

        if (std::abs(rHatDotV) <= k_Tiny)
        {
            break;
        }

        alpha = rho / rHatDotV;
        std::ranges::copy(r, s.begin());
        AxpyDouble(s, -alpha, v);

        if (Norm2Double(s) / rhsNorm <= params.RelativeTolerance)
        {
            AxpyDouble(x, alpha, pHat);
            break;
        }

        PrecondScalar(levels, params, s, sHat);
        ApplyScalarDouble(sys, sHat, t);
        const double tDotT = DotDouble(t, t);

        if (tDotT <= k_Tiny)
        {
            AxpyDouble(x, alpha, pHat);
            break;
        }

        omega = DotDouble(t, s) / tDotT;
        AxpyDouble(x, alpha, pHat);
        AxpyDouble(x, omega, sHat);
        std::ranges::copy(s, r.begin());
        AxpyDouble(r, -omega, t);

        if (Norm2Double(r) / rhsNorm <= params.RelativeTolerance || std::abs(omega) <= k_Tiny)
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

    // Always compute true relative residual rather than trusting BiCGStab's recursive residual.
    stats.TrueRelResidual = ComputeTrueRelativeResidualScalar(sys, x, rhs);
    stats.Status = (stats.TrueRelResidual <= params.RelativeTolerance)
        ? ClimateError::Success
        : ClimateError::DidNotConverge;

    return stats;
}

SolveStats SolveBlock2(const Block2LinearSystem& sys,
                       std::span<const float> rhs0,
                       std::span<const float> rhs1,
                       std::span<double> x0,
                       std::span<double> x1,
                       const SolverParams& params)
{
    const auto tStart = std::chrono::steady_clock::now();
    SolveStats stats{};

    const size_t nSize = static_cast<size_t>(sys.CellCount);
    const bool sizesMatch = rhs0.size() == nSize && rhs1.size() == nSize && x0.size() == nSize
        && x1.size() == nSize;

    if (sys.CellCount <= 0 || !sizesMatch || params.MaxIterations <= 0)
    {
        stats.Status = ClimateError::InvalidArguments;
        return stats;
    }

    const double rhsNorm = std::sqrt(DotDouble(rhs0, rhs0) + DotDouble(rhs1, rhs1));

    if (rhsNorm <= 0.0)
    {
        std::ranges::fill(x0, 0.0);
        std::ranges::fill(x1, 0.0);
        stats.Status = ClimateError::Success;
        stats.TrueRelResidual = 0.0;
        stats.SolveTimeMs = ElapsedMs(tStart);
        return stats;
    }

    std::vector<Block2MgLevel> levels;
    BuildBlock2Levels(sys, params, levels);

    std::vector<double> b0(nSize);
    std::vector<double> b1(nSize);
    std::vector<double> r0(nSize);
    std::vector<double> r1(nSize);
    std::vector<double> rHat0(nSize);
    std::vector<double> rHat1(nSize);
    std::vector<double> p0(nSize, 0.0);
    std::vector<double> p1(nSize, 0.0);
    std::vector<double> v0(nSize, 0.0);
    std::vector<double> v1(nSize, 0.0);
    std::vector<double> s0(nSize, 0.0);
    std::vector<double> s1(nSize, 0.0);
    std::vector<double> t0(nSize, 0.0);
    std::vector<double> t1(nSize, 0.0);
    std::vector<double> pHat0(nSize, 0.0);
    std::vector<double> pHat1(nSize, 0.0);
    std::vector<double> sHat0(nSize, 0.0);
    std::vector<double> sHat1(nSize, 0.0);

    WidenToDouble(rhs0, b0);
    WidenToDouble(rhs1, b1);
    ApplyBlock2Double(sys, x0, x1, r0, r1);
    ScaleAddDouble(r0, -1.0, b0);
    ScaleAddDouble(r1, -1.0, b1);
    std::ranges::copy(r0, rHat0.begin());
    std::ranges::copy(r1, rHat1.begin());

    const double tinySq = k_Tiny * rhsNorm * rhsNorm;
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
            AxpyDouble(p0, -omega, v0);
            AxpyDouble(p1, -omega, v1);
            ScaleAddDouble(p0, beta, r0);
            ScaleAddDouble(p1, beta, r1);
        }

        rho = rhoNew;
        PrecondBlock2(levels, params, p0, p1, pHat0, pHat1);
        ApplyBlock2Double(sys, pHat0, pHat1, v0, v1);
        const double rHatDotV = DotDouble(rHat0, v0) + DotDouble(rHat1, v1);

        if (std::abs(rHatDotV) <= tinySq)
        {
            break;
        }

        alpha = rho / rHatDotV;
        std::ranges::copy(r0, s0.begin());
        std::ranges::copy(r1, s1.begin());
        AxpyDouble(s0, -alpha, v0);
        AxpyDouble(s1, -alpha, v1);

        if (std::sqrt(DotDouble(s0, s0) + DotDouble(s1, s1)) / rhsNorm <= params.RelativeTolerance)
        {
            AxpyDouble(x0, alpha, pHat0);
            AxpyDouble(x1, alpha, pHat1);
            break;
        }

        PrecondBlock2(levels, params, s0, s1, sHat0, sHat1);
        ApplyBlock2Double(sys, sHat0, sHat1, t0, t1);
        const double tDotT = DotDouble(t0, t0) + DotDouble(t1, t1);

        if (tDotT <= tinySq)
        {
            AxpyDouble(x0, alpha, pHat0);
            AxpyDouble(x1, alpha, pHat1);
            break;
        }

        omega = (DotDouble(t0, s0) + DotDouble(t1, s1)) / tDotT;
        AxpyDouble(x0, alpha, pHat0);
        AxpyDouble(x1, alpha, pHat1);
        AxpyDouble(x0, omega, sHat0);
        AxpyDouble(x1, omega, sHat1);
        std::ranges::copy(s0, r0.begin());
        std::ranges::copy(s1, r1.begin());
        AxpyDouble(r0, -omega, t0);
        AxpyDouble(r1, -omega, t1);

        const double rRel = std::sqrt(DotDouble(r0, r0) + DotDouble(r1, r1)) / rhsNorm;

        if (rRel <= params.RelativeTolerance || std::abs(omega) <= k_Tiny)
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

    stats.TrueRelResidual = ComputeTrueRelativeResidualBlock2(sys, x0, x1, rhs0, rhs1);
    stats.Status = (stats.TrueRelResidual <= params.RelativeTolerance)
        ? ClimateError::Success
        : ClimateError::DidNotConverge;

    return stats;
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

    void ApplyScalarDouble(const ScalarLinearSystem& sys,
                           std::span<const double> x,
                           std::span<double> out_ax) noexcept
    {
        const size_t n = static_cast<size_t>(sys.CellCount);
        const size_t stencil = static_cast<size_t>(sys.StencilSize);
        const double* xPtr = x.data();
        size_t i = 0;

        for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
        {
            math::DoubleVector ax = math::DoubleVector::LoadFloat(sys.Diag.data() + i)
                * math::DoubleVector::Load(xPtr + i);

            for (size_t e = 0; e < stencil; ++e)
            {
                const math::DoubleVector off = math::DoubleVector::LoadFloat(sys.Off[e].data() + i);
                ax = off.MultiplyAdd(GatherDouble(xPtr, sys.Nbr[e].data() + i), ax);
            }

            ax.Store(out_ax.data() + i);
        }

        for (; i < n; ++i)
        {
            double ax = static_cast<double>(sys.Diag[i]) * x[i];

            for (size_t e = 0; e < stencil; ++e)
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
        size_t i = 0;

        for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
        {
            const math::DoubleVector vx0 = math::DoubleVector::Load(x0.data() + i);
            const math::DoubleVector vx1 = math::DoubleVector::Load(x1.data() + i);
            math::DoubleVector ax0 = math::DoubleVector::LoadFloat(sys.D00.data() + i) * vx0;
            math::DoubleVector ax1 = math::DoubleVector::LoadFloat(sys.D10.data() + i) * vx0;
            ax0 = math::DoubleVector::LoadFloat(sys.D01.data() + i).MultiplyAdd(vx1, ax0);
            ax1 = math::DoubleVector::LoadFloat(sys.D11.data() + i).MultiplyAdd(vx1, ax1);

            for (size_t e = 0; e < stencil; ++e)
            {
                const int32_t* nbr = sys.Nbr[e].data() + i;
                const math::DoubleVector nx0 = GatherDouble(x0.data(), nbr);
                const math::DoubleVector nx1 = GatherDouble(x1.data(), nbr);
                ax0 = math::DoubleVector::LoadFloat(sys.Off00[e].data() + i).MultiplyAdd(nx0, ax0);
                ax0 = math::DoubleVector::LoadFloat(sys.Off01[e].data() + i).MultiplyAdd(nx1, ax0);
                ax1 = math::DoubleVector::LoadFloat(sys.Off10[e].data() + i).MultiplyAdd(nx0, ax1);
                ax1 = math::DoubleVector::LoadFloat(sys.Off11[e].data() + i).MultiplyAdd(nx1, ax1);
            }

            ax0.Store(out_ax0.data() + i);
            ax1.Store(out_ax1.data() + i);
        }

        for (; i < n; ++i)
        {
            double ax0 = static_cast<double>(sys.D00[i]) * x0[i] + static_cast<double>(sys.D01[i]) * x1[i];
            double ax1 = static_cast<double>(sys.D10[i]) * x0[i] + static_cast<double>(sys.D11[i]) * x1[i];

            for (size_t e = 0; e < stencil; ++e)
            {
                const size_t nb = static_cast<size_t>(sys.Nbr[e][i]);
            ax0 += static_cast<double>(sys.Off00[e][i]) * x0[nb]
                + static_cast<double>(sys.Off01[e][i]) * x1[nb];
            ax1 += static_cast<double>(sys.Off10[e][i]) * x0[nb]
                + static_cast<double>(sys.Off11[e][i]) * x1[nb];
            }

            out_ax0[i] = ax0;
            out_ax1[i] = ax1;
        }
    }

    void BuildScalarLevels(const ScalarLinearSystem& sys,
                           const SolverParams& params,
                           std::vector<ScalarMgLevel>& out_levels)
    {
    const int32_t maxOrder = static_cast<int32_t>(sys.Order);
    const int32_t coarsestOrder = std::max(1, std::min(params.CoarsestOrder, maxOrder));
        const int32_t levelCount = static_cast<int32_t>(sys.Order) - coarsestOrder + 1;

        out_levels.resize(static_cast<size_t>(levelCount));
        out_levels[0].Sys = sys;

        for (size_t l = 1; l < out_levels.size(); ++l)
        {
            out_levels[l].Sys = BuildCoarseScalarSystem(out_levels[l - 1].Sys);
        }

        for (ScalarMgLevel& level : out_levels)
        {
            const size_t count = static_cast<size_t>(level.Sys.CellCount);
            level.InvDiag.resize(count);
            level.X.assign(count, 0.0f);
            level.Rhs.assign(count, 0.0f);
            level.Res.assign(count, 0.0f);
            level.Tmp.assign(count, 0.0f);

            for (size_t i = 0; i < count; ++i)
            {
                const float d = level.Sys.Diag[i];
                level.InvDiag[i] = (std::abs(d) > 1e-30f) ? (1.0f / d) : 0.0f;
            }
        }
    }

    void BuildBlock2Levels(const Block2LinearSystem& sys,
                           const SolverParams& params,
                           std::vector<Block2MgLevel>& out_levels)
    {
    const int32_t maxOrder = static_cast<int32_t>(sys.Order);
    const int32_t coarsestOrder = std::max(1, std::min(params.CoarsestOrder, maxOrder));
        const int32_t levelCount = static_cast<int32_t>(sys.Order) - coarsestOrder + 1;

        out_levels.resize(static_cast<size_t>(levelCount));
        out_levels[0].Sys = sys;

        for (size_t l = 1; l < out_levels.size(); ++l)
        {
            out_levels[l].Sys = BuildCoarseBlock2System(out_levels[l - 1].Sys);
        }

        for (Block2MgLevel& level : out_levels)
        {
            const size_t count = static_cast<size_t>(level.Sys.CellCount);

            for (std::vector<float>* field : { &level.InvD00, &level.InvD01, &level.InvD10, &level.InvD11 })
            {
                field->assign(count, 0.0f);
            }

            for (std::vector<float>* field : { &level.X0, &level.X1, &level.Rhs0, &level.Rhs1 })
            {
                field->assign(count, 0.0f);
            }

            for (std::vector<float>* field : { &level.Res0, &level.Res1, &level.Tmp0, &level.Tmp1 })
            {
                field->assign(count, 0.0f);
            }

            for (size_t i = 0; i < count; ++i)
            {
                const double d00 = static_cast<double>(level.Sys.D00[i]);
                const double d01 = static_cast<double>(level.Sys.D01[i]);
                const double d10 = static_cast<double>(level.Sys.D10[i]);
                const double d11 = static_cast<double>(level.Sys.D11[i]);
                const double det = d00 * d11 - d01 * d10;

                if (std::abs(det) <= k_Tiny)
                {
                    continue;
                }

                const double invDet = 1.0 / det;
                level.InvD00[i] = static_cast<float>(d11 * invDet);
                level.InvD01[i] = static_cast<float>(-d01 * invDet);
                level.InvD10[i] = static_cast<float>(-d10 * invDet);
                level.InvD11[i] = static_cast<float>(d00 * invDet);
            }
        }
    }

    void PrecondScalar(std::vector<ScalarMgLevel>& levels,
                       const SolverParams& params,
                       std::span<const double> in,
                       std::span<double> out) noexcept
    {
        ScalarMgLevel& finest = levels[0];

        NarrowToFloat(in, finest.Rhs);
        std::ranges::fill(finest.X, 0.0f);
        VCycleScalar(levels, 0, params);
        WidenToDouble(finest.X, out);
    }

    void PrecondBlock2(std::vector<Block2MgLevel>& levels,
                       const SolverParams& params,
                       std::span<const double> in0,
                       std::span<const double> in1,
                       std::span<double> out0,
                       std::span<double> out1) noexcept
    {
        Block2MgLevel& finest = levels[0];

        NarrowToFloat(in0, finest.Rhs0);
        NarrowToFloat(in1, finest.Rhs1);
        std::ranges::fill(finest.X0, 0.0f);
        std::ranges::fill(finest.X1, 0.0f);
        VCycleBlock2(levels, 0, params);
        WidenToDouble(finest.X0, out0);
        WidenToDouble(finest.X1, out1);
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

        Block2LinearSystem coarse{};
        coarse.Order = fine.Order - 1u;
        coarse.CellCount = coarseCount;
        coarse.StencilSize = stencil;
        coarse.CoarseOffScale = fine.CoarseOffScale;
        coarse.D00.assign(cn, 0.0f);
        coarse.D01.assign(cn, 0.0f);
        coarse.D10.assign(cn, 0.0f);
        coarse.D11.assign(cn, 0.0f);

        for (int32_t e = 0; e < stencil; ++e)
        {
            const size_t eIdx = static_cast<size_t>(e);
            coarse.Nbr[eIdx].assign(cn, -1);
            coarse.Off00[eIdx].assign(cn, 0.0f);
            coarse.Off01[eIdx].assign(cn, 0.0f);
            coarse.Off10[eIdx].assign(cn, 0.0f);
            coarse.Off11[eIdx].assign(cn, 0.0f);
        }

        constexpr float k_Quarter = 0.25f;

        for (int32_t c = 0; c < coarseCount; ++c)
        {
            const size_t cs = static_cast<size_t>(c);
            std::array<int32_t, k_MaxStencilSize> parentNbrs{ -1, -1, -1, -1, -1, -1, -1, -1 };
            std::array<float, k_MaxStencilSize> pOff00{};
            std::array<float, k_MaxStencilSize> pOff01{};
            std::array<float, k_MaxStencilSize> pOff10{};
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
                    const float o01 = k_Quarter * fine.Off01[eIdx][fs];
                    const float o10 = k_Quarter * fine.Off10[eIdx][fs];
                    const float o11 = k_Quarter * fine.Off11[eIdx][fs];

                    if (o00 == 0.0f && o01 == 0.0f && o10 == 0.0f && o11 == 0.0f)
                    {
                        continue;
                    }

                    const int32_t p = nb >> 2;

                    if (p == c)
                    {
                        d00 += o00;
                        d01 += o01;
                        d10 += o10;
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
                                d01 += o01;
                                d10 += o10;
                                d11 += o11;
                                continue;
                            }

                            slot = nbrUsed++;
                            parentNbrs[static_cast<size_t>(slot)] = p;
                        }

                        const size_t ss = static_cast<size_t>(slot);
                        pOff00[ss] += o00;
                        pOff01[ss] += o01;
                        pOff10[ss] += o10;
                        pOff11[ss] += o11;
                    }
                }
            }

            const float offScale = fine.CoarseOffScale;

            if (offScale < 0.999f)
            {
                float offSum00 = 0.0f;
                float offSum01 = 0.0f;
                float offSum10 = 0.0f;
                float offSum11 = 0.0f;

                for (int32_t s = 0; s < stencil; ++s)
                {
                    const size_t ss = static_cast<size_t>(s);
                    offSum00 += pOff00[ss];
                    offSum01 += pOff01[ss];
                    offSum10 += pOff10[ss];
                    offSum11 += pOff11[ss];
                }

                coarse.D00[cs] = (d00 + offSum00) - offScale * offSum00;
                coarse.D01[cs] = (d01 + offSum01) - offScale * offSum01;
                coarse.D10[cs] = (d10 + offSum10) - offScale * offSum10;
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
                coarse.Off01[ss][cs] = offScale * pOff01[ss];
                coarse.Off10[ss][cs] = offScale * pOff10[ss];
                coarse.Off11[ss][cs] = offScale * pOff11[ss];
            }
        }

        return coarse;
    }

    void DampedJacobiScalar(ScalarMgLevel& level, int32_t sweeps, float omega) noexcept
    {
        const int32_t n = level.Sys.CellCount;
        const math::FloatVector8 vOmega = math::FloatVector8::Replicate(omega);

        for (int32_t sw = 0; sw < sweeps; ++sw)
        {
            ResidualScalar(level.Sys, level.Rhs, level.X, level.Tmp);
            int32_t i = 0;

            for (; i + 8 <= n; i += 8)
            {
                const math::FloatVector8 vx = math::FloatVector8::Load(level.X.data() + i);
                const math::FloatVector8 vr = math::FloatVector8::Load(level.Tmp.data() + i);
                const math::FloatVector8 vInvD = math::FloatVector8::Load(level.InvDiag.data() + i);
                (vOmega * vInvD).MultiplyAdd(vr, vx).Store(level.X.data() + i);
            }

            for (; i < n; ++i)
            {
                const size_t s = static_cast<size_t>(i);
                level.X[s] += omega * level.InvDiag[s] * level.Tmp[s];
            }
        }
    }

    void ResidualScalar(const ScalarLinearSystem& sys,
                        std::span<const float> rhs,
                        std::span<const float> x,
                        std::span<float> out_res) noexcept
    {
        ApplyScalar(sys, x, out_res);
        const int32_t n = sys.CellCount;
        int32_t i = 0;

        for (; i + 8 <= n; i += 8)
        {
            const math::FloatVector8 vb = math::FloatVector8::Load(rhs.data() + i);
            const math::FloatVector8 vax = math::FloatVector8::Load(out_res.data() + i);
            (vb - vax).Store(out_res.data() + i);
        }

        for (; i < n; ++i)
        {
            const size_t s = static_cast<size_t>(i);
            out_res[s] = rhs[s] - out_res[s];
        }
    }

    void Restrict(std::span<const float> fine, std::span<float> coarse) noexcept
    {
        constexpr std::array<int32_t, k_FloatLanes> k_QuadStride{ 0, 4, 8, 12, 16, 20, 24, 28 };
        const math::IntVector8 stride = math::IntVector8::Load(k_QuadStride.data());
        const math::FloatVector8 quarter = math::FloatVector8::Replicate(0.25f);
        const size_t cn = coarse.size();
        size_t c = 0;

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
        size_t c = 0;

        for (; c + 2u <= cn; c += 2u)
        {
            float* fineBase = fine.data() + c * 4u;
            const math::FloatVector8 value = math::FloatVector8::Gather(coarse.data() + c, repeat);

            (math::FloatVector8::Load(fineBase) + value).Store(fineBase);
        }

        for (; c < cn; ++c)
        {
            const size_t base = c * 4u;

            for (size_t k = 0; k < 4u; ++k)
            {
                fine[base + k] += coarse[c];
            }
        }
    }

    void VCycleScalar(std::vector<ScalarMgLevel>& levels,
                      int32_t level_idx,
                      const SolverParams& params) noexcept
    {
        ScalarMgLevel& lv = levels[static_cast<size_t>(level_idx)];
        const float omega = static_cast<float>(params.JacobiOmega);

        if (level_idx + 1 == static_cast<int32_t>(levels.size()))
        {
            DampedJacobiScalar(lv, params.CoarseSweeps, omega);
            return;
        }

        DampedJacobiScalar(lv, params.PreSmoothSweeps, omega);
        ResidualScalar(lv.Sys, lv.Rhs, lv.X, lv.Res);

        ScalarMgLevel& coarse = levels[static_cast<size_t>(level_idx + 1)];
        Restrict(lv.Res, coarse.Rhs);
        std::ranges::fill(coarse.X, 0.0f);

        VCycleScalar(levels, level_idx + 1, params);

        ProlongAdd(coarse.X, lv.X);

        if (params.UseWCycle && level_idx > 0)
        {
            ResidualScalar(lv.Sys, lv.Rhs, lv.X, lv.Res);
            Restrict(lv.Res, coarse.Rhs);
            std::ranges::fill(coarse.X, 0.0f);
            VCycleScalar(levels, level_idx + 1, params);
            ProlongAdd(coarse.X, lv.X);
        }

        DampedJacobiScalar(lv, params.PostSmoothSweeps, omega);
    }

    void VCycleBlock2(std::vector<Block2MgLevel>& levels,
                      int32_t level_idx,
                      const SolverParams& params) noexcept
    {
        Block2MgLevel& lv = levels[static_cast<size_t>(level_idx)];
        const float omega = static_cast<float>(params.JacobiOmega);

        if (level_idx + 1 == static_cast<int32_t>(levels.size()))
        {
            DampedJacobiBlock2(lv, params.CoarseSweeps, omega);
            return;
        }

        DampedJacobiBlock2(lv, params.PreSmoothSweeps, omega);
        ResidualBlock2(lv.Sys, lv.Rhs0, lv.Rhs1, lv.X0, lv.X1, lv.Res0, lv.Res1);

        Block2MgLevel& coarse = levels[static_cast<size_t>(level_idx + 1)];
        Restrict(lv.Res0, coarse.Rhs0);
        Restrict(lv.Res1, coarse.Rhs1);
        std::ranges::fill(coarse.X0, 0.0f);
        std::ranges::fill(coarse.X1, 0.0f);

        VCycleBlock2(levels, level_idx + 1, params);

        ProlongAdd(coarse.X0, lv.X0);
        ProlongAdd(coarse.X1, lv.X1);
        DampedJacobiBlock2(lv, params.PostSmoothSweeps, omega);
    }

    void DampedJacobiBlock2(Block2MgLevel& level, int32_t sweeps, float omega) noexcept
    {
        const int32_t n = level.Sys.CellCount;
        const math::FloatVector8 vOmega = math::FloatVector8::Replicate(omega);

        for (int32_t sw = 0; sw < sweeps; ++sw)
        {
            ResidualBlock2(level.Sys, level.Rhs0, level.Rhs1, level.X0, level.X1, level.Tmp0, level.Tmp1);
            int32_t i = 0;

            for (; i + 8 <= n; i += 8)
            {
                const math::FloatVector8 r0 = math::FloatVector8::Load(level.Tmp0.data() + i);
                const math::FloatVector8 r1 = math::FloatVector8::Load(level.Tmp1.data() + i);
                const math::FloatVector8 id00 = math::FloatVector8::Load(level.InvD00.data() + i);
                const math::FloatVector8 id01 = math::FloatVector8::Load(level.InvD01.data() + i);
                const math::FloatVector8 id10 = math::FloatVector8::Load(level.InvD10.data() + i);
                const math::FloatVector8 id11 = math::FloatVector8::Load(level.InvD11.data() + i);

                const math::FloatVector8 dx0 = id00 * r0 + id01 * r1;
                const math::FloatVector8 dx1 = id10 * r0 + id11 * r1;

                const math::FloatVector8 vx0 = math::FloatVector8::Load(level.X0.data() + i);
                const math::FloatVector8 vx1 = math::FloatVector8::Load(level.X1.data() + i);
                vOmega.MultiplyAdd(dx0, vx0).Store(level.X0.data() + i);
                vOmega.MultiplyAdd(dx1, vx1).Store(level.X1.data() + i);
            }

            for (; i < n; ++i)
            {
                const size_t s = static_cast<size_t>(i);
                const float r0 = level.Tmp0[s];
                const float r1 = level.Tmp1[s];
                level.X0[s] += omega * ((level.InvD00[s] * r0) + (level.InvD01[s] * r1));
                level.X1[s] += omega * ((level.InvD10[s] * r0) + (level.InvD11[s] * r1));
            }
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
        ApplyBlock2(sys, x0, x1, out_res0, out_res1);
        const int32_t n = sys.CellCount;
        int32_t i = 0;

        for (; i + 8 <= n; i += 8)
        {
            const math::FloatVector8 vb0 = math::FloatVector8::Load(rhs0.data() + i);
            const math::FloatVector8 vb1 = math::FloatVector8::Load(rhs1.data() + i);
            const math::FloatVector8 vax0 = math::FloatVector8::Load(out_res0.data() + i);
            const math::FloatVector8 vax1 = math::FloatVector8::Load(out_res1.data() + i);
            (vb0 - vax0).Store(out_res0.data() + i);
            (vb1 - vax1).Store(out_res1.data() + i);
        }

        for (; i < n; ++i)
        {
            const size_t s = static_cast<size_t>(i);
            out_res0[s] = rhs0[s] - out_res0[s];
            out_res1[s] = rhs1[s] - out_res1[s];
        }
    }

    }
}
//NOLINTEND(readability-identifier-length)
