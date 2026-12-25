#include "StencilSystem.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace planet::climate
{
namespace
{
    constexpr float k_Quarter = 0.25f;

    ScalarLinearSystem BuildCoarseScalarSystem(const ScalarLinearSystem& fine);
    Block2LinearSystem BuildCoarseBlock2System(const Block2LinearSystem& fine);
    int32_t FindOrInsertParentSlot(std::array<int32_t, k_MaxStencilSize>& parent_nbrs,
                                   int32_t& io_nbr_used,
                                   int32_t stencil,
                                   int32_t parent) noexcept;
}

template<>
PackedStencilLevel PackLevel<ScalarTraits>(const ScalarLinearSystem& sys)
{
    const int32_t n = sys.CellCount;
    const int32_t stencil = sys.StencilSize;
    const int32_t blockCount = (n + k_SolverFloatLanes - 1) / k_SolverFloatLanes;
    const size_t diagStride = static_cast<size_t>(k_SolverFloatLanes * ScalarTraits::k_DiagFloatsPerLane);
    const size_t edgeStride = static_cast<size_t>(stencil) * static_cast<size_t>(k_SolverFloatLanes);

    PackedStencilLevel lv{};
    lv.CellCount = n;
    lv.StencilSize = stencil;
    lv.SharedOffDiagonal = true;
    lv.DiagAndInv.assign(static_cast<size_t>(blockCount) * diagStride, 0.0f);
    lv.Nbr.assign(static_cast<size_t>(blockCount) * edgeStride, 0);
    lv.Off.assign(static_cast<size_t>(blockCount) * edgeStride, 0.0f);
    lv.ActiveMask = sys.ActiveMask;

    for (int32_t b = 0; b < blockCount; ++b)
    {
        const int32_t baseCell = b * k_SolverFloatLanes;
        float* diagDst = lv.DiagAndInv.data() + static_cast<size_t>(b) * diagStride;
        float* invDst = diagDst + k_SolverFloatLanes;

        for (int32_t lane = 0; lane < k_SolverFloatLanes; ++lane)
        {
            const int32_t cell = baseCell + lane;

            if (cell < n)
            {
                const float diag = sys.Diag[static_cast<size_t>(cell)];
                diagDst[lane] = diag;
                invDst[lane] = (std::abs(diag) > 1e-30f) ? (1.0f / diag) : 0.0f;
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

            for (int32_t lane = 0; lane < k_SolverFloatLanes; ++lane)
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

            nbrDst += k_SolverFloatLanes;
            offDst += k_SolverFloatLanes;
        }
    }

    return lv;
}

template<typename Traits>
PackedStencilLevel PackBlock2LevelImpl(const Block2LinearSystem& sys)
{
    const int32_t n = sys.CellCount;
    const int32_t stencil = sys.StencilSize;
    const int32_t blockCount = (n + k_SolverFloatLanes - 1) / k_SolverFloatLanes;
    const size_t diagStride = static_cast<size_t>(k_SolverFloatLanes * Traits::k_DiagFloatsPerLane);
    const size_t nbrStride = static_cast<size_t>(stencil) * static_cast<size_t>(k_SolverFloatLanes);
    const size_t offStride = nbrStride * static_cast<size_t>(Traits::k_OffMultiplier);

    PackedStencilLevel lv{};
    lv.CellCount = n;
    lv.StencilSize = stencil;
    lv.SharedOffDiagonal = Traits::k_SharedOff;
    lv.DiagAndInv.assign(static_cast<size_t>(blockCount) * diagStride, 0.0f);
    lv.Nbr.assign(static_cast<size_t>(blockCount) * nbrStride, 0);
    lv.Off.assign(static_cast<size_t>(blockCount) * offStride, 0.0f);

    for (int32_t b = 0; b < blockCount; ++b)
    {
        const int32_t baseCell = b * k_SolverFloatLanes;
        float* d00Dst = lv.DiagAndInv.data() + static_cast<size_t>(b) * diagStride;
        float* d01Dst = d00Dst + k_SolverFloatLanes;
        float* d10Dst = d01Dst + k_SolverFloatLanes;
        float* d11Dst = d10Dst + k_SolverFloatLanes;
        float* id00Dst = d11Dst + k_SolverFloatLanes;
        float* id01Dst = id00Dst + k_SolverFloatLanes;
        float* id10Dst = id01Dst + k_SolverFloatLanes;
        float* id11Dst = id10Dst + k_SolverFloatLanes;

        for (int32_t lane = 0; lane < k_SolverFloatLanes; ++lane)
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

                if (std::abs(det) > k_SolverTiny)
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
            const float* srcOff11 = Traits::k_SharedOff ? nullptr : sys.Off11[eIdx].data();

            for (int32_t lane = 0; lane < k_SolverFloatLanes; ++lane)
            {
                const int32_t cell = baseCell + lane;

                if (cell < n)
                {
                    nbrDst[lane] = srcNbr[cell];
                    offDst[lane] = srcOff00[cell];

                    if constexpr (!Traits::k_SharedOff)
                    {
                        offDst[lane + k_SolverFloatLanes] = srcOff11[cell];
                    }
                }
            }

            nbrDst += k_SolverFloatLanes;
            offDst += k_SolverFloatLanes * Traits::k_OffMultiplier;
        }
    }

    return lv;
}

ScalarMgHierarchy BuildScalarHierarchyImpl(const ScalarLinearSystem& sys, const SolverParams& params)
{
    const int32_t maxOrder = static_cast<int32_t>(sys.Order);
    const int32_t coarsestOrder = std::max(1, std::min(params.CoarsestOrder, maxOrder));
    const size_t levelCount = static_cast<size_t>(maxOrder - coarsestOrder + 1);

    ScalarMgHierarchy hierarchy{};
    hierarchy.Finest = &sys;
    hierarchy.Levels.reserve(levelCount);
    hierarchy.Levels.push_back(PackLevel<ScalarTraits>(sys));

    ScalarLinearSystem prevCoarse{};

    for (size_t l = 1u; l < levelCount; ++l)
    {
        const ScalarLinearSystem& prev = (l == 1u) ? sys : prevCoarse;
        ScalarLinearSystem nextCoarse = BuildCoarseScalarSystem(prev);
        hierarchy.Levels.push_back(PackLevel<ScalarTraits>(nextCoarse));
        prevCoarse = std::move(nextCoarse);
    }

    return hierarchy;
}

Block2MgHierarchy BuildBlock2HierarchyImpl(const Block2LinearSystem& sys, const SolverParams& params)
{
    const int32_t maxOrder = static_cast<int32_t>(sys.Order);
    const int32_t coarsestOrder = std::max(1, std::min(params.CoarsestOrder, maxOrder));
    const size_t levelCount = static_cast<size_t>(maxOrder - coarsestOrder + 1);

    Block2MgHierarchy hierarchy{};
    hierarchy.Finest = &sys;
    hierarchy.Levels.reserve(levelCount);

    if (sys.SharedOffDiagonal)
    {
        hierarchy.Levels.push_back(PackBlock2LevelImpl<Block2SharedTraits>(sys));
    }
    else
    {
        hierarchy.Levels.push_back(PackBlock2LevelImpl<Block2SeparateTraits>(sys));
    }

    Block2LinearSystem prevCoarse{};

    for (size_t l = 1u; l < levelCount; ++l)
    {
        const Block2LinearSystem& prev = (l == 1u) ? sys : prevCoarse;
        Block2LinearSystem nextCoarse = BuildCoarseBlock2System(prev);

        if (sys.SharedOffDiagonal)
        {
            hierarchy.Levels.push_back(PackBlock2LevelImpl<Block2SharedTraits>(nextCoarse));
        }
        else
        {
            hierarchy.Levels.push_back(PackBlock2LevelImpl<Block2SeparateTraits>(nextCoarse));
        }

        prevCoarse = std::move(nextCoarse);
    }

    return hierarchy;
}

template PackedStencilLevel PackBlock2LevelImpl<Block2SharedTraits>(const Block2LinearSystem&);
template PackedStencilLevel PackBlock2LevelImpl<Block2SeparateTraits>(const Block2LinearSystem&);

namespace
{
    int32_t FindOrInsertParentSlot(std::array<int32_t, k_MaxStencilSize>& parent_nbrs,
                                   int32_t& io_nbr_used,
                                   int32_t stencil,
                                   int32_t parent) noexcept
    {
        for (int32_t s = 0; s < io_nbr_used; ++s)
        {
            if (parent_nbrs[static_cast<size_t>(s)] == parent)
            {
                return s;
            }
        }

        if (io_nbr_used >= stencil)
        {
            return -1;
        }

        const int32_t slot = io_nbr_used++;
        parent_nbrs[static_cast<size_t>(slot)] = parent;
        return slot;
    }

    ScalarLinearSystem BuildCoarseScalarSystem(const ScalarLinearSystem& fine)
    {
        const int32_t coarseCount = fine.CellCount / 4;
        const size_t cn = static_cast<size_t>(coarseCount);
        const int32_t stencil = fine.StencilSize;
        const bool hasMask = !fine.ActiveMask.empty();

        ScalarLinearSystem coarse{};
        coarse.Order = fine.Order - 1u;
        coarse.CellCount = coarseCount;
        coarse.StencilSize = stencil;
        coarse.CoarseOffScale = fine.CoarseOffScale;
        coarse.Diag.assign(cn, 0.0f);

        if (hasMask)
        {
            coarse.ActiveMask.assign(cn, 0u);
        }

        for (int32_t e = 0; e < stencil; ++e)
        {
            coarse.Nbr[static_cast<size_t>(e)].assign(cn, -1);
            coarse.Off[static_cast<size_t>(e)].assign(cn, 0.0f);
        }

        for (int32_t c = 0; c < coarseCount; ++c)
        {
            const size_t cs = static_cast<size_t>(c);
            std::array<int32_t, k_MaxStencilSize> parentNbrs{ -1, -1, -1, -1, -1, -1, -1, -1 };
            std::array<float, k_MaxStencilSize> parentOff{};
            int32_t nbrUsed = 0;
            int32_t activeCount = 0;
            float diagSum = 0.0f;

            for (int32_t k = 0; k < 4; ++k)
            {
                const size_t fs = static_cast<size_t>(c * 4 + k);

                // Exclude Dirichlet land children from coarse rows so ocean/coastline rows stay unpolluted.
                if (hasMask && fine.ActiveMask[fs] == 0u)
                {
                    continue;
                }

                ++activeCount;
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

                    // A Dirichlet neighbor is fixed to 0 in masked prolongation, so its coupling drops out.
                    if (hasMask && fine.ActiveMask[static_cast<size_t>(nb)] == 0u)
                    {
                        continue;
                    }

                    const int32_t parent = nb >> 2;

                    if (parent == c)
                    {
                        diagSum += off;
                    }
                    else
                    {
                        const int32_t slot = FindOrInsertParentSlot(parentNbrs, nbrUsed, stencil, parent);

                        if (slot < 0)
                        {
                            diagSum += off;
                            continue;
                        }

                        parentOff[static_cast<size_t>(slot)] += off;
                    }
                }
            }

            if (hasMask && activeCount == 0)
            {
                coarse.Diag[cs] = 1.0f;
                coarse.ActiveMask[cs] = 0u;

                for (int32_t s = 0; s < stencil; ++s)
                {
                    coarse.Nbr[static_cast<size_t>(s)][cs] = c;
                }

                continue;
            }

            if (hasMask)
            {
                coarse.ActiveMask[cs] = 1u;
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

                    const int32_t parent = nb >> 2;

                    if (parent == c)
                    {
                        d00 += o00;
                        d11 += o11;
                    }
                    else
                    {
                        const int32_t slot = FindOrInsertParentSlot(parentNbrs, nbrUsed, stencil, parent);

                        if (slot < 0)
                        {
                            d00 += o00;
                            d11 += o11;
                            continue;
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

}

}
