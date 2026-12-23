#include "ClimateMath.hpp"
#include "StencilSystem.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace planet::climate
{
    namespace
    {
    template<typename Traits>
    void CycleLevel(const std::vector<PackedStencilLevel>& levels,
                    std::vector<std::vector<float>>& x_vecs,
                    std::vector<std::vector<float>>& scratch_vecs,
                    std::array<std::vector<std::vector<float>>*, Traits::k_Components> rhs_vecs,
                    int32_t level_idx,
                    const SolverParams& params,
                    SolverTeam& team) noexcept;
    }

void PrecondScalarImpl(const ScalarMgHierarchy& hierarchy,
                       ScalarSolverWorkspace& ws,
                       const SolverParams& params,
                       std::span<const double> in,
                       std::span<double> out,
                       SolverTeam& team) noexcept
{
    NarrowToFloat(in, std::span<float>(ws.Rhs[0].data(), in.size()));
    std::array<std::vector<std::vector<float>>*, 1> rhsVecs{ &ws.Rhs };
    CycleLevel<ScalarTraits>(hierarchy.Levels, ws.X, ws.Scratch, rhsVecs, 0, params, team);
    WidenToDouble(std::span<const float>(ws.X[0].data(), out.size()), out);
}

void PrecondBlock2Impl(const Block2MgHierarchy& hierarchy,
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
    std::array<std::vector<std::vector<float>>*, 2> rhsVecs{ &ws.Rhs0, &ws.Rhs1 };

    if (hierarchy.Levels[0].SharedOffDiagonal)
    {
        CycleLevel<Block2SharedTraits>(hierarchy.Levels, ws.X01, ws.Scratch01, rhsVecs, 0, params, team);
    }
    else
    {
        CycleLevel<Block2SeparateTraits>(hierarchy.Levels, ws.X01, ws.Scratch01, rhsVecs, 0, params, team);
    }

    WidenInterleavedToDouble(ws.X01[0], out0, out1);
}

    namespace
    {
    template<typename Traits>
    void CycleLevel(const std::vector<PackedStencilLevel>& levels,
                    std::vector<std::vector<float>>& x_vecs,
                    std::vector<std::vector<float>>& scratch_vecs,
                    std::array<std::vector<std::vector<float>>*, Traits::k_Components> rhs_vecs,
                    int32_t level_idx,
                    const SolverParams& params,
                    SolverTeam& team) noexcept
    {
        const size_t lv = static_cast<size_t>(level_idx);
        const PackedStencilLevel& lvSys = levels[lv];
        const float omega = static_cast<float>(params.JacobiOmega);

        std::array<std::span<const float>, Traits::k_Components> curRhs{};

        for (int32_t c = 0; c < Traits::k_Components; ++c)
        {
            const size_t cs = static_cast<size_t>(c);
            curRhs[cs] = (*rhs_vecs[cs])[lv];
        }

        if (lv + 1u == levels.size())
        {
            if (params.CoarseSweeps <= 0)
            {
                std::ranges::fill(x_vecs[lv], 0.0f);
            }
            else
            {
                DampedJacobiPacked<Traits>(lvSys,
                                           curRhs,
                                           x_vecs[lv],
                                           scratch_vecs[lv],
                                           params.CoarseSweeps,
                                           omega,
                                           true,
                                           team);
            }

            return;
        }

        if (params.PreSmoothSweeps <= 0)
        {
            std::ranges::fill(x_vecs[lv], 0.0f);
        }
        else
        {
            DampedJacobiPacked<Traits>(lvSys,
                                       curRhs,
                                       x_vecs[lv],
                                       scratch_vecs[lv],
                                       params.PreSmoothSweeps,
                                       omega,
                                       true,
                                       team);
        }

        const size_t nextLv = lv + 1u;
        std::array<std::span<float>, Traits::k_Components> nextRhs{};

        for (int32_t c = 0; c < Traits::k_Components; ++c)
        {
            const size_t cs = static_cast<size_t>(c);
            nextRhs[cs] = (*rhs_vecs[cs])[nextLv];
        }

        const size_t nextCellCount = static_cast<size_t>(levels[nextLv].CellCount);
        const size_t nextXCount = nextCellCount * static_cast<size_t>(Traits::k_Components);

        ResidualAndRestrictPacked<Traits>(lvSys, curRhs, x_vecs[lv], nextRhs, team);
        CycleLevel<Traits>(levels, x_vecs, scratch_vecs, rhs_vecs, level_idx + 1, params, team);
        ProlongAddPacked<Traits>(std::span<const float>(x_vecs[nextLv].data(), nextXCount),
                                 x_vecs[lv],
                                 lvSys.ActiveMask);

        if (params.UseWCycle && level_idx > 0)
        {
            ResidualAndRestrictPacked<Traits>(lvSys, curRhs, x_vecs[lv], nextRhs, team);
            CycleLevel<Traits>(levels, x_vecs, scratch_vecs, rhs_vecs, level_idx + 1, params, team);
            ProlongAddPacked<Traits>(std::span<const float>(x_vecs[nextLv].data(), nextXCount),
                                     x_vecs[lv],
                                     lvSys.ActiveMask);
        }

        DampedJacobiPacked<Traits>(lvSys,
                                   curRhs,
                                   x_vecs[lv],
                                   scratch_vecs[lv],
                                   params.PostSmoothSweeps,
                                   omega,
                                   false,
                                   team);
    }
    }
}
