#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_BICGSTAB_HPP
#define DIAMOND_DOGS_PLANET_GEN_BICGSTAB_HPP
#include "ClimateMath.hpp"
#include "ClimateTypes.hpp"
#include "StencilSystem.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace planet::climate::detail
{
struct DotPair
{
    double Self;
    double Other;
};

[[nodiscard]] double ElapsedMs(std::chrono::steady_clock::time_point start) noexcept;
[[nodiscard]] double RelativeResidualFromSquares(double res_sq, double rhs_sq) noexcept;
[[nodiscard]] bool AllFiniteDouble(std::span<const double> values) noexcept;
void UpdateDirectionP(std::span<double> p,
                      std::span<const double> r,
                      std::span<const double> v,
                      double beta,
                      double omega) noexcept;
[[nodiscard]] double ComputeSubAndNormSq(std::span<double> out_dst,
                                         std::span<const double> a,
                                         std::span<const double> b,
                                         double scale) noexcept;
[[nodiscard]] DotPair DotSelfAndOther(std::span<const double> t,
                                      std::span<const double> s) noexcept;
void UpdateSolutionX(std::span<double> x,
                     std::span<const double> p_hat,
                     std::span<const double> s_hat,
                     double alpha,
                     double omega) noexcept;
void LogSolveStats(const SolverParams& params,
                   int32_t components,
                   int32_t cell_count,
                   const SolveStats& stats);

template<int32_t Components>
struct BiCgStabBuffers
{
    std::array<std::vector<double>*, Components> B;
    std::array<std::vector<double>*, Components> R;
    std::array<std::vector<double>*, Components> RHat;
    std::array<std::vector<double>*, Components> P;
    std::array<std::vector<double>*, Components> V;
    std::array<std::vector<double>*, Components> S;
    std::array<std::vector<double>*, Components> T;
    std::array<std::vector<double>*, Components> PHat;
    std::array<std::vector<double>*, Components> SHat;
};

template<int32_t Components, typename ApplyFn, typename PrecondFn>
[[nodiscard]] SolveStats RunBiCgStab(std::array<std::span<const float>, Components> rhs,
                                     std::array<std::span<double>, Components> x,
                                     const BiCgStabBuffers<Components>& bufs,
                                     const SolverParams& params,
                                     ApplyFn&& apply_op,
                                     PrecondFn&& precond_op)
{
    const auto tStart = std::chrono::steady_clock::now();
    SolveStats stats{};
    const size_t nSize = rhs[0].size();
    const int32_t cellCount = static_cast<int32_t>(nSize);

    double rhsSq = 0.0;

    for (int32_t c = 0; c < Components; ++c)
    {
        const size_t cs = static_cast<size_t>(c);
        rhsSq += DotDouble(rhs[cs], rhs[cs]);
    }

    const double rhsNorm = std::sqrt(rhsSq);

    if (rhsNorm <= 0.0)
    {
        for (int32_t c = 0; c < Components; ++c)
        {
            std::ranges::fill(x[static_cast<size_t>(c)], 0.0);
        }

        stats.Status = ClimateError::Success;
        stats.TrueRelResidual = 0.0;
        stats.SolveTimeMs = ElapsedMs(tStart);
        LogSolveStats(params, Components, cellCount, stats);
        return stats;
    }

    std::array<std::span<const double>, Components> xConst{};
    std::array<std::span<const double>, Components> pConst{};
    std::array<std::span<const double>, Components> pHatConst{};
    std::array<std::span<const double>, Components> sConst{};
    std::array<std::span<const double>, Components> sHatConst{};
    std::array<std::span<double>, Components> rSpan{};
    std::array<std::span<double>, Components> vSpan{};
    std::array<std::span<double>, Components> tSpan{};
    std::array<std::span<double>, Components> pHatSpan{};
    std::array<std::span<double>, Components> sHatSpan{};

    for (int32_t c = 0; c < Components; ++c)
    {
        const size_t cs = static_cast<size_t>(c);
        WidenToDouble(rhs[cs], *bufs.B[cs]);
        xConst[cs] = x[cs];
        pConst[cs] = *bufs.P[cs];
        pHatConst[cs] = *bufs.PHat[cs];
        sConst[cs] = *bufs.S[cs];
        sHatConst[cs] = *bufs.SHat[cs];
        rSpan[cs] = *bufs.R[cs];
        vSpan[cs] = *bufs.V[cs];
        tSpan[cs] = *bufs.T[cs];
        pHatSpan[cs] = *bufs.PHat[cs];
        sHatSpan[cs] = *bufs.SHat[cs];
    }

    apply_op(xConst, rSpan);

    for (int32_t c = 0; c < Components; ++c)
    {
        const size_t cs = static_cast<size_t>(c);
        ScaleAddDouble(*bufs.R[cs], -1.0, *bufs.B[cs]);
        std::ranges::copy(*bufs.R[cs], bufs.RHat[cs]->begin());
    }

    const double tinySq = (Components == 1) ? k_SolverTiny : (k_SolverTiny * rhsSq);
    double rho = 1.0;
    double alpha = 1.0;
    double omega = 1.0;

    for (int32_t iter = 1; iter <= params.MaxIterations; ++iter)
    {
        stats.Iterations = iter;
        double rhoNew = 0.0;

        for (int32_t c = 0; c < Components; ++c)
        {
            const size_t cs = static_cast<size_t>(c);
            rhoNew += DotDouble(*bufs.RHat[cs], *bufs.R[cs]);
        }

        if (std::abs(rhoNew) <= tinySq)
        {
            break;
        }

        if (iter == 1)
        {
            for (int32_t c = 0; c < Components; ++c)
            {
                const size_t cs = static_cast<size_t>(c);
                std::ranges::copy(*bufs.R[cs], bufs.P[cs]->begin());
            }
        }
        else
        {
            const double beta = (rhoNew / rho) * (alpha / omega);

            for (int32_t c = 0; c < Components; ++c)
            {
                const size_t cs = static_cast<size_t>(c);
                UpdateDirectionP(*bufs.P[cs], *bufs.R[cs], *bufs.V[cs], beta, omega);
            }
        }

        rho = rhoNew;
        precond_op(pConst, pHatSpan);
        apply_op(pHatConst, vSpan);

        double rHatDotV = 0.0;

        for (int32_t c = 0; c < Components; ++c)
        {
            const size_t cs = static_cast<size_t>(c);
            rHatDotV += DotDouble(*bufs.RHat[cs], *bufs.V[cs]);
        }

        if (std::abs(rHatDotV) <= tinySq)
        {
            break;
        }

        alpha = rho / rHatDotV;
        double sNormSq = 0.0;

        for (int32_t c = 0; c < Components; ++c)
        {
            const size_t cs = static_cast<size_t>(c);
            sNormSq += ComputeSubAndNormSq(*bufs.S[cs], *bufs.R[cs], *bufs.V[cs], alpha);
        }

        if (std::sqrt(sNormSq) / rhsNorm <= params.RelativeTolerance)
        {
            for (int32_t c = 0; c < Components; ++c)
            {
                const size_t cs = static_cast<size_t>(c);
                AxpyDouble(x[cs], alpha, *bufs.PHat[cs]);
            }

            break;
        }

        precond_op(sConst, sHatSpan);
        apply_op(sHatConst, tSpan);

        double tDotT = 0.0;
        double tDotS = 0.0;

        for (int32_t c = 0; c < Components; ++c)
        {
            const size_t cs = static_cast<size_t>(c);
            const DotPair dots = DotSelfAndOther(*bufs.T[cs], *bufs.S[cs]);
            tDotT += dots.Self;
            tDotS += dots.Other;
        }

        if (tDotT <= tinySq)
        {
            for (int32_t c = 0; c < Components; ++c)
            {
                const size_t cs = static_cast<size_t>(c);
                AxpyDouble(x[cs], alpha, *bufs.PHat[cs]);
            }

            break;
        }

        omega = tDotS / tDotT;
        double rNormSq = 0.0;

        for (int32_t c = 0; c < Components; ++c)
        {
            const size_t cs = static_cast<size_t>(c);
            UpdateSolutionX(x[cs], *bufs.PHat[cs], *bufs.SHat[cs], alpha, omega);
            rNormSq += ComputeSubAndNormSq(*bufs.R[cs], *bufs.S[cs], *bufs.T[cs], omega);
        }

        if (std::sqrt(rNormSq) / rhsNorm <= params.RelativeTolerance || std::abs(omega) <= k_SolverTiny)
        {
            break;
        }
    }

    stats.SolveTimeMs = ElapsedMs(tStart);

    for (int32_t c = 0; c < Components; ++c)
    {
        if (!AllFiniteDouble(x[static_cast<size_t>(c)]))
        {
            stats.Status = ClimateError::NonFiniteResult;
            stats.TrueRelResidual = std::numeric_limits<double>::infinity();
            LogSolveStats(params, Components, cellCount, stats);
            return stats;
        }
    }

    // Always verify the true relative residual in double precision using workspace buffers.
    apply_op(xConst, rSpan);
    double trueResSq = 0.0;

    for (int32_t c = 0; c < Components; ++c)
    {
        const size_t cs = static_cast<size_t>(c);
        trueResSq += ComputeSubAndNormSq(*bufs.R[cs], *bufs.B[cs], *bufs.R[cs], 1.0);
    }

    stats.TrueRelResidual = RelativeResidualFromSquares(trueResSq, rhsSq);
    stats.Status = (stats.TrueRelResidual <= params.RelativeTolerance)
        ? ClimateError::Success
        : ClimateError::DidNotConverge;
    LogSolveStats(params, Components, cellCount, stats);

    return stats;
}
}

#endif // !DIAMOND_DOGS_PLANET_GEN_BICGSTAB_HPP
