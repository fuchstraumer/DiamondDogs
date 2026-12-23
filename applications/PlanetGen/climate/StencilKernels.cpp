#include "StencilSystem.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace planet::climate
{
    namespace
    {
    math::DoubleVector GatherDouble(const double* base, const int32_t* indices) noexcept;
    void InterleavePair8(const math::FloatVector8& v0,
                         const math::FloatVector8& v1,
                         float* dst) noexcept;
    void DeinterleavePair8(const float* src,
                           math::FloatVector8& out_v0,
                           math::FloatVector8& out_v1) noexcept;
    }

void ApplyScalarDoubleUnpacked(const ScalarLinearSystem& sys,
                               std::span<const double> x,
                               std::span<double> out_ax) noexcept
{
    const size_t n = static_cast<size_t>(sys.CellCount);
    const size_t stencil = static_cast<size_t>(sys.StencilSize);
    const double* xPtr = x.data();
    size_t i = 0u;

    for (; i + static_cast<size_t>(k_SolverDoubleLanes) <= n; i += static_cast<size_t>(k_SolverDoubleLanes))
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

void ApplyBlock2DoubleUnpacked(const Block2LinearSystem& sys,
                               std::span<const double> x0,
                               std::span<const double> x1,
                               std::span<double> out_ax0,
                               std::span<double> out_ax1) noexcept
{
    const size_t n = static_cast<size_t>(sys.CellCount);
    const size_t stencil = static_cast<size_t>(sys.StencilSize);
    const bool sharedOff = sys.SharedOffDiagonal;
    size_t i = 0u;

    for (; i + static_cast<size_t>(k_SolverDoubleLanes) <= n; i += static_cast<size_t>(k_SolverDoubleLanes))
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
            const math::DoubleVector off00 = math::DoubleVector::LoadFloat(sys.Off00[e].data() + i);
            const math::DoubleVector off11 = sharedOff
                ? off00
                : math::DoubleVector::LoadFloat(sys.Off11[e].data() + i);
            ax0 = off00.MultiplyAdd(GatherDouble(x0.data(), nbr), ax0);
            ax1 = off11.MultiplyAdd(GatherDouble(x1.data(), nbr), ax1);
        }

        ax0.Store(out_ax0.data() + i);
        ax1.Store(out_ax1.data() + i);
    }

    for (; i < n; ++i)
    {
        double ax0 = static_cast<double>(sys.D00[i]) * x0[i] + static_cast<double>(sys.D01[i]) * x1[i];
        double ax1 = static_cast<double>(sys.D10[i]) * x0[i] + static_cast<double>(sys.D11[i]) * x1[i];

        for (size_t e = 0u; e < stencil; ++e)
        {
            const size_t nb = static_cast<size_t>(sys.Nbr[e][i]);
            const double off00 = static_cast<double>(sys.Off00[e][i]);
            const double off11 = sharedOff ? off00 : static_cast<double>(sys.Off11[e][i]);
            ax0 += off00 * x0[nb];
            ax1 += off11 * x1[nb];
        }

        out_ax0[i] = ax0;
        out_ax1[i] = ax1;
    }
}

template<typename Traits>
void ApplyDoublePacked(const PackedStencilLevel& lv,
                       std::array<std::span<const double>, Traits::k_Components> x,
                       std::array<std::span<double>, Traits::k_Components> out_ax,
                       SolverTeam& team) noexcept
{
    struct ApplyCtx
    {
        const PackedStencilLevel* Lv;
        std::array<const double*, Traits::k_Components> X;
        std::array<double*, Traits::k_Components> OutAx;
    };

    const auto runRange = [](const void* raw_ctx, int32_t begin_block, int32_t end_block) noexcept
    {
        const auto* ctx = static_cast<const ApplyCtx*>(raw_ctx);
        const PackedStencilLevel& level = *ctx->Lv;
        const int32_t n = level.CellCount;
        const int32_t stencil = level.StencilSize;
        const size_t diagStride = static_cast<size_t>(k_SolverFloatLanes * Traits::k_DiagFloatsPerLane);
        const size_t nbrStride = static_cast<size_t>(stencil) * static_cast<size_t>(k_SolverFloatLanes);
        const size_t offStride = nbrStride * static_cast<size_t>(Traits::k_OffMultiplier);

        for (int32_t b = begin_block; b < end_block; ++b)
        {
            const int32_t baseCell = b * k_SolverFloatLanes;
            const float* diagPtr = level.DiagAndInv.data() + static_cast<size_t>(b) * diagStride;
            const int32_t* nbrPtr = level.Nbr.data() + static_cast<size_t>(b) * nbrStride;
            const float* offPtr = level.Off.data() + static_cast<size_t>(b) * offStride;

            if constexpr (Traits::k_Components == 1)
            {
                const double* xPtr = ctx->X[0];
                double* outPtr = ctx->OutAx[0];

                if (baseCell + k_SolverFloatLanes <= n)
                {
                    math::DoubleVector axLo = math::DoubleVector::LoadFloat(diagPtr)
                        * math::DoubleVector::Load(xPtr + baseCell);
                    math::DoubleVector axHi = math::DoubleVector::LoadFloat(diagPtr + k_SolverDoubleLanes)
                        * math::DoubleVector::Load(xPtr + baseCell + k_SolverDoubleLanes);

                    for (int32_t e = 0; e < stencil; ++e)
                    {
                        const math::DoubleVector offLo = math::DoubleVector::LoadFloat(offPtr);
                        const math::DoubleVector offHi = math::DoubleVector::LoadFloat(offPtr + k_SolverDoubleLanes);
                        axLo = offLo.MultiplyAdd(GatherDouble(xPtr, nbrPtr), axLo);
                        axHi = offHi.MultiplyAdd(GatherDouble(xPtr, nbrPtr + k_SolverDoubleLanes), axHi);
                        nbrPtr += k_SolverFloatLanes;
                        offPtr += k_SolverFloatLanes;
                    }

                    axLo.Store(outPtr + baseCell);
                    axHi.Store(outPtr + baseCell + k_SolverDoubleLanes);
                }
                else
                {
                    for (int32_t lane = 0; lane < k_SolverFloatLanes && (baseCell + lane) < n; ++lane)
                    {
                        const int32_t cell = baseCell + lane;
                        double ax = static_cast<double>(diagPtr[lane]) * xPtr[cell];

                        for (int32_t e = 0; e < stencil; ++e)
                        {
                            const size_t offset = static_cast<size_t>(e) * static_cast<size_t>(k_SolverFloatLanes)
                                + static_cast<size_t>(lane);
                            ax += static_cast<double>(offPtr[offset]) * xPtr[nbrPtr[offset]];
                        }

                        outPtr[cell] = ax;
                    }
                }
            }
            else
            {
                const float* d00Ptr = diagPtr;
                const float* d01Ptr = d00Ptr + k_SolverFloatLanes;
                const float* d10Ptr = d01Ptr + k_SolverFloatLanes;
                const float* d11Ptr = d10Ptr + k_SolverFloatLanes;
                const double* x0Ptr = ctx->X[0];
                const double* x1Ptr = ctx->X[1];
                double* out0Ptr = ctx->OutAx[0];
                double* out1Ptr = ctx->OutAx[1];

                if (baseCell + k_SolverFloatLanes <= n)
                {
                    const math::DoubleVector vx0Lo = math::DoubleVector::Load(x0Ptr + baseCell);
                    const math::DoubleVector vx1Lo = math::DoubleVector::Load(x1Ptr + baseCell);
                    const math::DoubleVector vx0Hi = math::DoubleVector::Load(x0Ptr + baseCell + k_SolverDoubleLanes);
                    const math::DoubleVector vx1Hi = math::DoubleVector::Load(x1Ptr + baseCell + k_SolverDoubleLanes);

                    math::DoubleVector ax0Lo = math::DoubleVector::LoadFloat(d00Ptr) * vx0Lo;
                    math::DoubleVector ax1Lo = math::DoubleVector::LoadFloat(d10Ptr) * vx0Lo;
                    ax0Lo = math::DoubleVector::LoadFloat(d01Ptr).MultiplyAdd(vx1Lo, ax0Lo);
                    ax1Lo = math::DoubleVector::LoadFloat(d11Ptr).MultiplyAdd(vx1Lo, ax1Lo);

                    math::DoubleVector ax0Hi = math::DoubleVector::LoadFloat(d00Ptr + k_SolverDoubleLanes) * vx0Hi;
                    math::DoubleVector ax1Hi = math::DoubleVector::LoadFloat(d10Ptr + k_SolverDoubleLanes) * vx0Hi;
                    ax0Hi = math::DoubleVector::LoadFloat(d01Ptr + k_SolverDoubleLanes).MultiplyAdd(vx1Hi, ax0Hi);
                    ax1Hi = math::DoubleVector::LoadFloat(d11Ptr + k_SolverDoubleLanes).MultiplyAdd(vx1Hi, ax1Hi);

                    for (int32_t e = 0; e < stencil; ++e)
                    {
                        const math::DoubleVector o00Lo = math::DoubleVector::LoadFloat(offPtr);
                        const math::DoubleVector o00Hi = math::DoubleVector::LoadFloat(offPtr + k_SolverDoubleLanes);

                        if constexpr (Traits::k_SharedOff)
                        {
                            ax0Lo = o00Lo.MultiplyAdd(GatherDouble(x0Ptr, nbrPtr), ax0Lo);
                            ax1Lo = o00Lo.MultiplyAdd(GatherDouble(x1Ptr, nbrPtr), ax1Lo);
                            ax0Hi = o00Hi.MultiplyAdd(GatherDouble(x0Ptr, nbrPtr + k_SolverDoubleLanes), ax0Hi);
                            ax1Hi = o00Hi.MultiplyAdd(GatherDouble(x1Ptr, nbrPtr + k_SolverDoubleLanes), ax1Hi);
                        }
                        else
                        {
                            const math::DoubleVector o11Lo = math::DoubleVector::LoadFloat(offPtr + k_SolverFloatLanes);
                            const math::DoubleVector o11Hi = math::DoubleVector::LoadFloat(
                                offPtr + k_SolverFloatLanes + k_SolverDoubleLanes);
                            ax0Lo = o00Lo.MultiplyAdd(GatherDouble(x0Ptr, nbrPtr), ax0Lo);
                            ax1Lo = o11Lo.MultiplyAdd(GatherDouble(x1Ptr, nbrPtr), ax1Lo);
                            ax0Hi = o00Hi.MultiplyAdd(GatherDouble(x0Ptr, nbrPtr + k_SolverDoubleLanes), ax0Hi);
                            ax1Hi = o11Hi.MultiplyAdd(GatherDouble(x1Ptr, nbrPtr + k_SolverDoubleLanes), ax1Hi);
                        }

                        nbrPtr += k_SolverFloatLanes;
                        offPtr += k_SolverFloatLanes * Traits::k_OffMultiplier;
                    }

                    ax0Lo.Store(out0Ptr + baseCell);
                    ax1Lo.Store(out1Ptr + baseCell);
                    ax0Hi.Store(out0Ptr + baseCell + k_SolverDoubleLanes);
                    ax1Hi.Store(out1Ptr + baseCell + k_SolverDoubleLanes);
                }
                else
                {
                    for (int32_t lane = 0; lane < k_SolverFloatLanes && (baseCell + lane) < n; ++lane)
                    {
                        const int32_t cell = baseCell + lane;
                        double ax0 = static_cast<double>(d00Ptr[lane]) * x0Ptr[cell]
                            + static_cast<double>(d01Ptr[lane]) * x1Ptr[cell];
                        double ax1 = static_cast<double>(d10Ptr[lane]) * x0Ptr[cell]
                            + static_cast<double>(d11Ptr[lane]) * x1Ptr[cell];

                        for (int32_t e = 0; e < stencil; ++e)
                        {
                            const size_t nOff = static_cast<size_t>(e) * static_cast<size_t>(k_SolverFloatLanes)
                                + static_cast<size_t>(lane);
                            const size_t oOff = Traits::k_SharedOff
                                ? nOff
                                : (static_cast<size_t>(e) * static_cast<size_t>(k_SolverFloatLanes * 2)
                                   + static_cast<size_t>(lane));
                            const int32_t nb = nbrPtr[nOff];
                            const double o00 = static_cast<double>(offPtr[oOff]);
                            const double o11 = Traits::k_SharedOff
                                ? o00
                                : static_cast<double>(offPtr[oOff + static_cast<size_t>(k_SolverFloatLanes)]);
                            ax0 += o00 * x0Ptr[nb];
                            ax1 += o11 * x1Ptr[nb];
                        }

                        out0Ptr[cell] = ax0;
                        out1Ptr[cell] = ax1;
                    }
                }
            }
        }
    };

    ApplyCtx ctx{};
    ctx.Lv = &lv;

    for (int32_t c = 0; c < Traits::k_Components; ++c)
    {
        ctx.X[static_cast<size_t>(c)] = x[static_cast<size_t>(c)].data();
        ctx.OutAx[static_cast<size_t>(c)] = out_ax[static_cast<size_t>(c)].data();
    }

    const int32_t blockCount = (lv.CellCount + k_SolverFloatLanes - 1) / k_SolverFloatLanes;
    team.RunBlocks(blockCount, runRange, &ctx);
}

template<typename Traits>
void DampedJacobiPacked(const PackedStencilLevel& lv,
                        std::array<std::span<const float>, Traits::k_Components> rhs,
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

    struct JacobiCtx
    {
        const PackedStencilLevel* Lv;
        std::array<const float*, Traits::k_Components> Rhs;
        const float* X;
        float* Next;
        float Omega;
    };

    const auto runZeroInitRange = [](const void* raw_ctx, int32_t begin_block, int32_t end_block) noexcept
    {
        const auto* ctx = static_cast<const JacobiCtx*>(raw_ctx);
        const PackedStencilLevel& level = *ctx->Lv;
        const size_t diagStride = static_cast<size_t>(k_SolverFloatLanes * Traits::k_DiagFloatsPerLane);
        const math::FloatVector8 vOmega = math::FloatVector8::Replicate(ctx->Omega);

        for (int32_t b = begin_block; b < end_block; ++b)
        {
            const int32_t i = b * k_SolverFloatLanes;

            if constexpr (Traits::k_Components == 1)
            {
                const float* invDiagPtr = level.DiagAndInv.data()
                    + static_cast<size_t>(b) * diagStride
                    + k_SolverFloatLanes;
                const math::FloatVector8 step = vOmega * math::FloatVector8::Load(invDiagPtr);
                (step * math::FloatVector8::Load(ctx->Rhs[0] + i)).Store(ctx->Next + i);
            }
            else
            {
                const float* id00Ptr = level.DiagAndInv.data()
                    + static_cast<size_t>(b) * diagStride
                    + static_cast<size_t>(k_SolverFloatLanes * 4);
                const float* id01Ptr = id00Ptr + k_SolverFloatLanes;
                const float* id10Ptr = id01Ptr + k_SolverFloatLanes;
                const float* id11Ptr = id10Ptr + k_SolverFloatLanes;

                const math::FloatVector8 r0 = math::FloatVector8::Load(ctx->Rhs[0] + i);
                const math::FloatVector8 r1 = math::FloatVector8::Load(ctx->Rhs[1] + i);
                const math::FloatVector8 dx0 = math::FloatVector8::Load(id00Ptr) * r0
                    + math::FloatVector8::Load(id01Ptr) * r1;
                const math::FloatVector8 dx1 = math::FloatVector8::Load(id10Ptr) * r0
                    + math::FloatVector8::Load(id11Ptr) * r1;

                InterleavePair8(vOmega * dx0, vOmega * dx1, ctx->Next + static_cast<size_t>(i) * 2u);
            }
        }
    };

    const auto runRange = [](const void* raw_ctx, int32_t begin_block, int32_t end_block) noexcept
    {
        const auto* ctx = static_cast<const JacobiCtx*>(raw_ctx);
        const PackedStencilLevel& level = *ctx->Lv;
        const int32_t stencil = level.StencilSize;
        const size_t diagStride = static_cast<size_t>(k_SolverFloatLanes * Traits::k_DiagFloatsPerLane);
        const size_t nbrStride = static_cast<size_t>(stencil) * static_cast<size_t>(k_SolverFloatLanes);
        const size_t offStride = nbrStride * static_cast<size_t>(Traits::k_OffMultiplier);
        const float* xPtr = ctx->X;
        float* nextPtr = ctx->Next;
        const math::FloatVector8 vOmega = math::FloatVector8::Replicate(ctx->Omega);

        for (int32_t b = begin_block; b < end_block; ++b)
        {
            const int32_t i = b * k_SolverFloatLanes;
            const float* diagPtr = level.DiagAndInv.data() + static_cast<size_t>(b) * diagStride;
            const int32_t* nbrPtr = level.Nbr.data() + static_cast<size_t>(b) * nbrStride;
            const float* offPtr = level.Off.data() + static_cast<size_t>(b) * offStride;

            if constexpr (Traits::k_Components == 1)
            {
                const math::FloatVector8 vx = math::FloatVector8::Load(xPtr + i);
                math::FloatVector8 ax = math::FloatVector8::Load(diagPtr) * vx;

                for (int32_t e = 0; e < stencil; ++e)
                {
                    const math::IntVector8 idx = math::IntVector8::Load(nbrPtr);
                    const math::FloatVector8 off = math::FloatVector8::Load(offPtr);
                    ax = off.MultiplyAdd(math::FloatVector8::Gather(xPtr, idx), ax);
                    nbrPtr += k_SolverFloatLanes;
                    offPtr += k_SolverFloatLanes;
                }

                const math::FloatVector8 res = math::FloatVector8::Load(ctx->Rhs[0] + i) - ax;
                const math::FloatVector8 step = vOmega * math::FloatVector8::Load(diagPtr + k_SolverFloatLanes);
                step.MultiplyAdd(res, vx).Store(nextPtr + i);
            }
            else
            {
                const float* d00Ptr = diagPtr;
                const float* d01Ptr = d00Ptr + k_SolverFloatLanes;
                const float* d10Ptr = d01Ptr + k_SolverFloatLanes;
                const float* d11Ptr = d10Ptr + k_SolverFloatLanes;
                const float* id00Ptr = d11Ptr + k_SolverFloatLanes;
                const float* id01Ptr = id00Ptr + k_SolverFloatLanes;
                const float* id10Ptr = id01Ptr + k_SolverFloatLanes;
                const float* id11Ptr = id10Ptr + k_SolverFloatLanes;

                math::FloatVector8 vx0;
                math::FloatVector8 vx1;
                DeinterleavePair8(xPtr + static_cast<size_t>(i) * 2u, vx0, vx1);

                math::FloatVector8 ax0 = math::FloatVector8::Load(d00Ptr) * vx0;
                ax0 = math::FloatVector8::Load(d01Ptr).MultiplyAdd(vx1, ax0);

                math::FloatVector8 ax1 = math::FloatVector8::Load(d10Ptr) * vx0;
                ax1 = math::FloatVector8::Load(d11Ptr).MultiplyAdd(vx1, ax1);

                for (int32_t e = 0; e < stencil; ++e)
                {
                    const math::IntVector8 nb = math::IntVector8::Load(nbrPtr);
                    const math::IntVector8 nb2 = nb + nb;
                    const math::FloatVector8 off00 = math::FloatVector8::Load(offPtr);
                    const math::FloatVector8 off11 = Traits::k_SharedOff
                        ? off00
                        : math::FloatVector8::Load(offPtr + k_SolverFloatLanes);
                    ax0 = off00.MultiplyAdd(math::FloatVector8::Gather(xPtr, nb2), ax0);
                    ax1 = off11.MultiplyAdd(math::FloatVector8::Gather(xPtr + 1, nb2), ax1);
                    nbrPtr += k_SolverFloatLanes;
                    offPtr += k_SolverFloatLanes * Traits::k_OffMultiplier;
                }

                const math::FloatVector8 r0 = math::FloatVector8::Load(ctx->Rhs[0] + i) - ax0;
                const math::FloatVector8 r1 = math::FloatVector8::Load(ctx->Rhs[1] + i) - ax1;
                const math::FloatVector8 dx0 = math::FloatVector8::Load(id00Ptr) * r0
                    + math::FloatVector8::Load(id01Ptr) * r1;
                const math::FloatVector8 dx1 = math::FloatVector8::Load(id10Ptr) * r0
                    + math::FloatVector8::Load(id11Ptr) * r1;

                InterleavePair8(vOmega.MultiplyAdd(dx0, vx0),
                                vOmega.MultiplyAdd(dx1, vx1),
                                nextPtr + static_cast<size_t>(i) * 2u);
            }
        }
    };

    const int32_t blockCount = (lv.CellCount + k_SolverFloatLanes - 1) / k_SolverFloatLanes;
    int32_t startSweep = 0;
    JacobiCtx ctx{};
    ctx.Lv = &lv;
    ctx.Omega = omega;

    for (int32_t c = 0; c < Traits::k_Components; ++c)
    {
        ctx.Rhs[static_cast<size_t>(c)] = rhs[static_cast<size_t>(c)].data();
    }

    if (zero_initial)
    {
        ctx.X = nullptr;
        ctx.Next = io_x.data();
        team.RunBlocks(blockCount, runZeroInitRange, &ctx);
        startSweep = 1;
    }

    for (int32_t sw = startSweep; sw < sweeps; ++sw)
    {
        ctx.X = io_x.data();
        ctx.Next = io_scratch.data();
        team.RunBlocks(blockCount, runRange, &ctx);
        io_x.swap(io_scratch);
    }
}

template<typename Traits>
void ResidualAndRestrictPacked(const PackedStencilLevel& lv,
                               std::array<std::span<const float>, Traits::k_Components> rhs,
                               std::span<const float> x,
                               std::array<std::span<float>, Traits::k_Components> out_coarse_rhs,
                               SolverTeam& team) noexcept
{
    struct ResRestrictCtx
    {
        const PackedStencilLevel* Lv;
        std::array<const float*, Traits::k_Components> Rhs;
        const float* X;
        std::array<float*, Traits::k_Components> CoarseRhs;
        int32_t CoarseCount;
    };

    const auto runRange = [](const void* raw_ctx, int32_t begin_block, int32_t end_block) noexcept
    {
        const auto* ctx = static_cast<const ResRestrictCtx*>(raw_ctx);
        const PackedStencilLevel& level = *ctx->Lv;
        const int32_t stencil = level.StencilSize;
        const int32_t coarseCount = ctx->CoarseCount;
        const size_t diagStride = static_cast<size_t>(k_SolverFloatLanes * Traits::k_DiagFloatsPerLane);
        const size_t nbrStride = static_cast<size_t>(stencil) * static_cast<size_t>(k_SolverFloatLanes);
        const size_t offStride = nbrStride * static_cast<size_t>(Traits::k_OffMultiplier);
        const float* xPtr = ctx->X;

        alignas(32) std::array<float, k_SolverFloatLanes> r0Buf{};
        alignas(32) std::array<float, k_SolverFloatLanes> r1Buf{};

        for (int32_t b = begin_block; b < end_block; ++b)
        {
            const int32_t i = b * k_SolverFloatLanes;
            const float* diagPtr = level.DiagAndInv.data() + static_cast<size_t>(b) * diagStride;
            const int32_t* nbrPtr = level.Nbr.data() + static_cast<size_t>(b) * nbrStride;
            const float* offPtr = level.Off.data() + static_cast<size_t>(b) * offStride;
            const int32_t c0 = b * 2;

            if constexpr (Traits::k_Components == 1)
            {
                math::FloatVector8 ax = math::FloatVector8::Load(diagPtr) * math::FloatVector8::Load(xPtr + i);

                for (int32_t e = 0; e < stencil; ++e)
                {
                    const math::IntVector8 idx = math::IntVector8::Load(nbrPtr);
                    const math::FloatVector8 off = math::FloatVector8::Load(offPtr);
                    ax = off.MultiplyAdd(math::FloatVector8::Gather(xPtr, idx), ax);
                    nbrPtr += k_SolverFloatLanes;
                    offPtr += k_SolverFloatLanes;
                }

                (math::FloatVector8::Load(ctx->Rhs[0] + i) - ax).Store(r0Buf.data());

                if (!level.ActiveMask.empty())
                {
                    const int32_t n = level.CellCount;

                    for (int32_t lane = 0; lane < k_SolverFloatLanes; ++lane)
                    {
                        const int32_t cell = i + lane;

                        if (cell >= n || level.ActiveMask[static_cast<size_t>(cell)] == 0u)
                        {
                            r0Buf[static_cast<size_t>(lane)] = 0.0f;
                        }
                    }
                }

                ctx->CoarseRhs[0][c0] = 0.25f * (r0Buf[0] + r0Buf[1] + r0Buf[2] + r0Buf[3]);

                if (c0 + 1 < coarseCount)
                {
                    ctx->CoarseRhs[0][c0 + 1] = 0.25f * (r0Buf[4] + r0Buf[5] + r0Buf[6] + r0Buf[7]);
                }
            }
            else
            {
                const float* d00Ptr = diagPtr;
                const float* d01Ptr = d00Ptr + k_SolverFloatLanes;
                const float* d10Ptr = d01Ptr + k_SolverFloatLanes;
                const float* d11Ptr = d10Ptr + k_SolverFloatLanes;

                math::FloatVector8 vx0;
                math::FloatVector8 vx1;
                DeinterleavePair8(xPtr + static_cast<size_t>(i) * 2u, vx0, vx1);

                math::FloatVector8 ax0 = math::FloatVector8::Load(d00Ptr) * vx0;
                ax0 = math::FloatVector8::Load(d01Ptr).MultiplyAdd(vx1, ax0);

                math::FloatVector8 ax1 = math::FloatVector8::Load(d10Ptr) * vx0;
                ax1 = math::FloatVector8::Load(d11Ptr).MultiplyAdd(vx1, ax1);

                for (int32_t e = 0; e < stencil; ++e)
                {
                    const math::IntVector8 nb = math::IntVector8::Load(nbrPtr);
                    const math::IntVector8 nb2 = nb + nb;
                    const math::FloatVector8 off00 = math::FloatVector8::Load(offPtr);
                    const math::FloatVector8 off11 = Traits::k_SharedOff
                        ? off00
                        : math::FloatVector8::Load(offPtr + k_SolverFloatLanes);
                    ax0 = off00.MultiplyAdd(math::FloatVector8::Gather(xPtr, nb2), ax0);
                    ax1 = off11.MultiplyAdd(math::FloatVector8::Gather(xPtr + 1, nb2), ax1);
                    nbrPtr += k_SolverFloatLanes;
                    offPtr += k_SolverFloatLanes * Traits::k_OffMultiplier;
                }

                (math::FloatVector8::Load(ctx->Rhs[0] + i) - ax0).Store(r0Buf.data());
                (math::FloatVector8::Load(ctx->Rhs[1] + i) - ax1).Store(r1Buf.data());

                ctx->CoarseRhs[0][c0] = 0.25f * (r0Buf[0] + r0Buf[1] + r0Buf[2] + r0Buf[3]);
                ctx->CoarseRhs[1][c0] = 0.25f * (r1Buf[0] + r1Buf[1] + r1Buf[2] + r1Buf[3]);

                if (c0 + 1 < coarseCount)
                {
                    ctx->CoarseRhs[0][c0 + 1] = 0.25f * (r0Buf[4] + r0Buf[5] + r0Buf[6] + r0Buf[7]);
                    ctx->CoarseRhs[1][c0 + 1] = 0.25f * (r1Buf[4] + r1Buf[5] + r1Buf[6] + r1Buf[7]);
                }
            }
        }
    };

    ResRestrictCtx ctx{};
    ctx.Lv = &lv;
    ctx.X = x.data();
    ctx.CoarseCount = lv.CellCount / 4;

    for (int32_t c = 0; c < Traits::k_Components; ++c)
    {
        ctx.Rhs[static_cast<size_t>(c)] = rhs[static_cast<size_t>(c)].data();
        ctx.CoarseRhs[static_cast<size_t>(c)] = out_coarse_rhs[static_cast<size_t>(c)].data();
    }

    const int32_t blockCount = (lv.CellCount + k_SolverFloatLanes - 1) / k_SolverFloatLanes;
    team.RunBlocks(blockCount, runRange, &ctx);
}

template<typename Traits>
void ProlongAddPacked(std::span<const float> coarse,
                      std::span<float> fine,
                      std::span<const uint8_t> fine_active_mask) noexcept
{
    if constexpr (Traits::k_Components == 1)
    {
        const size_t cn = coarse.size();

        if (!fine_active_mask.empty())
        {
            const size_t fineLimit = fine_active_mask.size();

            for (size_t c = 0u; c < cn; ++c)
            {
                const float value = coarse[c];
                const size_t base = c * 4u;

                for (size_t k = 0u; k < 4u && (base + k) < fineLimit; ++k)
                {
                    if (fine_active_mask[base + k] != 0u)
                    {
                        fine[base + k] += value;
                    }
                }
            }

            return;
        }

        constexpr std::array<int32_t, k_SolverFloatLanes> k_PairRepeat{ 0, 0, 0, 0, 1, 1, 1, 1 };
        const math::IntVector8 repeat = math::IntVector8::Load(k_PairRepeat.data());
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
    else
    {
        const size_t cn = coarse.size() / 2u;
        const float* cPtr = coarse.data();
        float* fPtr = fine.data();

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

template void ApplyDoublePacked<ScalarTraits>(const PackedStencilLevel&,
                                              std::array<std::span<const double>, 1>,
                                              std::array<std::span<double>, 1>,
                                              SolverTeam&) noexcept;
template void ApplyDoublePacked<Block2SharedTraits>(const PackedStencilLevel&,
                                                    std::array<std::span<const double>, 2>,
                                                    std::array<std::span<double>, 2>,
                                                    SolverTeam&) noexcept;
template void ApplyDoublePacked<Block2SeparateTraits>(const PackedStencilLevel&,
                                                      std::array<std::span<const double>, 2>,
                                                      std::array<std::span<double>, 2>,
                                                      SolverTeam&) noexcept;

template void DampedJacobiPacked<ScalarTraits>(const PackedStencilLevel&,
                                               std::array<std::span<const float>, 1>,
                                               std::vector<float>&,
                                               std::vector<float>&,
                                               int32_t,
                                               float,
                                               bool,
                                               SolverTeam&) noexcept;
template void DampedJacobiPacked<Block2SharedTraits>(const PackedStencilLevel&,
                                                     std::array<std::span<const float>, 2>,
                                                     std::vector<float>&,
                                                     std::vector<float>&,
                                                     int32_t,
                                                     float,
                                                     bool,
                                                     SolverTeam&) noexcept;
template void DampedJacobiPacked<Block2SeparateTraits>(const PackedStencilLevel&,
                                                       std::array<std::span<const float>, 2>,
                                                       std::vector<float>&,
                                                       std::vector<float>&,
                                                       int32_t,
                                                       float,
                                                       bool,
                                                       SolverTeam&) noexcept;

template void ResidualAndRestrictPacked<ScalarTraits>(const PackedStencilLevel&,
                                                      std::array<std::span<const float>, 1>,
                                                      std::span<const float>,
                                                      std::array<std::span<float>, 1>,
                                                      SolverTeam&) noexcept;
template void ResidualAndRestrictPacked<Block2SharedTraits>(const PackedStencilLevel&,
                                                            std::array<std::span<const float>, 2>,
                                                            std::span<const float>,
                                                            std::array<std::span<float>, 2>,
                                                            SolverTeam&) noexcept;
template void ResidualAndRestrictPacked<Block2SeparateTraits>(const PackedStencilLevel&,
                                                              std::array<std::span<const float>, 2>,
                                                              std::span<const float>,
                                                              std::array<std::span<float>, 2>,
                                                              SolverTeam&) noexcept;

template void ProlongAddPacked<ScalarTraits>(std::span<const float>,
                                             std::span<float>,
                                             std::span<const uint8_t>) noexcept;
template void ProlongAddPacked<Block2SharedTraits>(std::span<const float>,
                                                   std::span<float>,
                                                   std::span<const uint8_t>) noexcept;
template void ProlongAddPacked<Block2SeparateTraits>(std::span<const float>,
                                                     std::span<float>,
                                                     std::span<const uint8_t>) noexcept;

    namespace
    {
    math::DoubleVector GatherDouble(const double* base, const int32_t* indices) noexcept
    {
        return math::DoubleVector(base[indices[0]], base[indices[1]], base[indices[2]], base[indices[3]]);
    }

    void InterleavePair8(const math::FloatVector8& v0,
                         const math::FloatVector8& v1,
                         float* dst) noexcept
    {
        alignas(32) std::array<float, k_SolverFloatLanes> buf0{};
        alignas(32) std::array<float, k_SolverFloatLanes> buf1{};
        v0.Store(buf0.data());
        v1.Store(buf1.data());

        for (int32_t k = 0; k < k_SolverFloatLanes; ++k)
        {
            dst[static_cast<size_t>(k) * 2u] = buf0[static_cast<size_t>(k)];
            dst[static_cast<size_t>(k) * 2u + 1u] = buf1[static_cast<size_t>(k)];
        }
    }

    void DeinterleavePair8(const float* src,
                           math::FloatVector8& out_v0,
                           math::FloatVector8& out_v1) noexcept
    {
        alignas(32) std::array<float, k_SolverFloatLanes> buf0{};
        alignas(32) std::array<float, k_SolverFloatLanes> buf1{};

        for (int32_t k = 0; k < k_SolverFloatLanes; ++k)
        {
            buf0[static_cast<size_t>(k)] = src[static_cast<size_t>(k) * 2u];
            buf1[static_cast<size_t>(k)] = src[static_cast<size_t>(k) * 2u + 1u];
        }

        out_v0 = math::FloatVector8::Load(buf0.data());
        out_v1 = math::FloatVector8::Load(buf1.data());
    }
    }
}
