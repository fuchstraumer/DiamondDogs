#include "Declarations.hpp"
#include "Iteration.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "ShaderLibrary.host.hpp"
#include "SphereConstants.hpp"
#include "SphereGraphCommon.hpp"
#include "SphereMgBicg.hpp"
#include "SphereTypes.hpp"
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>

namespace continuum::sphere::detail
{
    namespace
    {
        // Block Jacobi sweeps on one level. Level 0 is matrix-free: gradient, tractions, update. Coarse levels
        // are Galerkin: residual, update.
        void AddSweeps(const MgBuildContext& ctx, loom::PassKey pass_key, int32_t level, uint32_t sweeps)
        {
            namespace sc = planet_continuum_shaders::ContinuumSphere;
            const int32_t cells = ctx.CellsOf(level);
            const int32_t edges = ctx.EdgesOf(level);

            const auto fineSweep = [cells, edges](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
            {
                switch (iteration.Index % 3u)
                {
                case 0u:
                    EmitPtCellGrad(pass, cells);
                    break;
                case 1u:
                    EmitPtEdgeTraction(pass, edges);
                    break;
                default:
                    pass.Shader("ContinuumSphere", "GalJacobiFineCS");
                    pass.BindByName(sc::GalJacobiFineCS::Bindings);
                    pass.StaticParams(GalJacobiFineParams{ .omega = k_GalJacobiOmega });
                    pass.DispatchThreads(cells, 1, 1);
                    break;
                }
            };

            const auto coarseSweep = [cells](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
            {
                switch (iteration.Index % 2u)
                {
                case 0u:
                    pass.Shader("ContinuumSphere", "GalToFrameCS");
                    pass.BindByName(sc::GalToFrameCS::Bindings);
                    pass.DispatchThreads(cells, 1, 1);
                    break;
                default:
                    pass.Shader("ContinuumSphere", "GalSweepCS");
                    pass.BindByName(sc::GalSweepCS::Bindings);
                    pass.StaticParams(GalSweepParams{ .omega = k_GalJacobiOmega });
                    pass.DispatchThreads(cells * k_GalRowLanes, 1, 1);
                    break;
                }
            };

            if (level == 0 && ctx.Cfg.FineSmoother == FineSmootherKind::MatrixFree)
            {
                ctx.Seq.AddIterated(pass_key, sweeps * 3u, k_Trigger, k_Queue, fineSweep);
            }
            else
            {
                ctx.Seq.AddIterated(pass_key, sweeps * 2u, k_Trigger, k_Queue, coarseSweep);
            }
        }
    }

    // Binds the shader's "<side><root>In" slots (side "Fine" or "Coarse") to "<level prefix><root>" of
    // `level`. BindByName finds no key for these names, so a pass that skips this fails with LM103.
    void BindOtherLevel(const MgBuildContext& ctx,
                        loom::DispatchBuilder& pass,
                        std::span<const std::string_view> names,
                        std::string_view side,
                        const MgLevelKeys& level)
    {
        for (const std::string_view name : names)
        {
            if (!name.starts_with(side) || !name.ends_with("In"))
            {
                continue;
            }

            const std::string_view rootName = name.substr(side.size(), name.size() - side.size() - 2u);
            pass.Bind(name, ctx.RuntimeBufferKey(level.Prefix + std::string(rootName)));
        }
    }

    // Gradient and edge tractions of a level 0 vector (the BiCGStab products and the final velocity)
    void AddTractionsOf(const MgBuildContext& ctx,
                        loom::PassKey grad_key,
                        loom::PassKey traction_key,
                        loom::ResourceKey<loom::Buffer> vec)
    {
        const int32_t cellCount = ctx.Cfg.CellCount;
        const int32_t edgeCount = ctx.Cfg.EdgeCount;

        ctx.Seq.AddDispatch(grad_key, k_Trigger, k_Queue, [cellCount, vec](loom::DispatchBuilder& pass)
        {
            EmitPtCellGrad(pass, cellCount, vec);
        });
        ctx.Seq.AddDispatch(traction_key, k_Trigger, k_Queue, [edgeCount, vec](loom::DispatchBuilder& pass)
        {
            EmitPtEdgeTraction(pass, edgeCount, vec);
        });
    }

    void AddVecCopy(const MgBuildContext& ctx,
                    loom::PassKey pass_key,
                    loom::ResourceKey<loom::Buffer> src,
                    loom::ResourceKey<loom::Buffer> dst,
                    int32_t cells)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        ctx.Seq.AddDispatch(pass_key, k_Trigger, k_Queue, [src, dst, cells](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "VecCopyCS");
            pass.BindByName(sc::VecCopyCS::Bindings);
            pass.Bind("VecSrcIn", src);
            pass.Bind("VecDstOut", dst, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1, 1);
        });
    }

    void AddMgZero(const MgBuildContext& ctx,
                   loom::PassKey pass_key,
                   loom::ResourceKey<loom::Buffer> vec)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        const int32_t cellCount = ctx.Cfg.CellCount;
        ctx.Seq.AddDispatch(pass_key, k_Trigger, k_Queue, [vec, cellCount](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "MgZeroCS");
            pass.BindByName(sc::MgZeroCS::Bindings);
            pass.Bind("MgX", vec);
            pass.DispatchThreads(cellCount, 1, 1);
        });
    }

    void AddApplyOp(const MgBuildContext& ctx,
                    loom::PassKey grad_key,
                    loom::PassKey traction_key,
                    loom::PassKey apply_key,
                    loom::ResourceKey<loom::Buffer> x,
                    loom::ResourceKey<loom::Buffer> y)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        AddTractionsOf(ctx, grad_key, traction_key, x);

        const int32_t cellCount = ctx.Cfg.CellCount;
        ctx.Seq.AddDispatch(apply_key, k_Trigger, k_Queue, [x, y, cellCount](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "ApplyOpCS");
            pass.BindByName(sc::ApplyOpCS::Bindings);
            pass.Bind("OpXIn", x);
            pass.Bind("OpOut", y, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cellCount, 1, 1);
        });
    }

    void AddDotProduct(const MgBuildContext& ctx,
                       loom::PassKey partial_key,
                       loom::PassKey finish_key,
                       loom::ResourceKey<loom::Buffer> a,
                       loom::ResourceKey<loom::Buffer> b,
                       uint32_t slot)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        const int32_t cellCount = ctx.Cfg.CellCount;
        const uint32_t partialCount = static_cast<uint32_t>(ctx.Cfg.PartialCount);

        ctx.Seq.AddDispatch(partial_key, k_Trigger, k_Queue, [a, b, cellCount](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "DotPartialCS");
            pass.BindByName(sc::DotPartialCS::Bindings);
            pass.Bind("DotAIn", a);
            pass.Bind("DotBIn", b);
            pass.DispatchThreads(cellCount, 1, 1);
        });

        ctx.Seq.AddDispatch(finish_key, k_Trigger, k_Queue, [partialCount, slot](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "DotFinishCS");
            pass.BindByName(sc::DotFinishCS::Bindings);
            pass.StaticParams(DotFinishParams{ .partialCount = partialCount, .slot = slot });
            pass.DispatchThreads(k_ReduceThreads, 1, 1);
        });
    }

    void AddBicgScalars(const MgBuildContext& ctx,
                        loom::PassKey pass_key,
                        uint32_t mode)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        ctx.Seq.AddDispatch(pass_key, k_Trigger, k_Queue, [mode](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "BicgScalarsCS");
            pass.BindByName(sc::BicgScalarsCS::Bindings);
            pass.StaticParams(BicgScalarsParams{ .mode = mode });
            pass.DispatchThreads(1, 1, 1);
        });
    }

    // z = M^-1 b: one V-cycle, b in level 0's MgB, z in level 0's MgX
    void AddVCycle(const MgBuildContext& ctx, std::string_view tag)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        const int32_t levelCount = ctx.Cfg.LevelCount;
        const bool debugCopies = !ctx.DebugKeys.empty();

        for (int32_t level = 0; level + 1 < levelCount; ++level)
        {
            const std::string at = std::format("Sphere.{}L{}", tag, level);
            const MgLevelKeys& fine = ctx.Level(level);
            const bool copies = debugCopies && tag == "VcB" && level == k_DebugCopyLevel;
            const int32_t cells = ctx.CellsOf(level);
            ctx.SetLevel(level);

            if (copies)
            {
                AddVecCopy(ctx, ctx.RuntimePassKey(at + "DbgInB"), fine.MgB, ctx.DebugKeys[0u], cells);
            }

            AddSphereDispatch(ctx.Seq, ctx.RuntimePassKey(at + "Zero"), "MgZeroCS", sc::MgZeroCS::Bindings, cells);

            if (copies)
            {
                AddVecCopy(ctx, ctx.RuntimePassKey(at + "DbgAfterZeroX"), fine.MgX, ctx.DebugKeys[1u], cells);
            }

            AddSweeps(ctx, ctx.RuntimePassKey(at + "Pre"), level, k_MgPreSweeps);

            if (copies)
            {
                AddVecCopy(ctx, ctx.RuntimePassKey(at + "DbgAfterPreX"), fine.MgX, ctx.DebugKeys[2u], cells);
                AddVecCopy(ctx, ctx.RuntimePassKey(at + "DbgAfterPreR"), fine.MgR, ctx.DebugKeys[3u], cells);
            }

            if (level == 0 && ctx.Cfg.FineSmoother == FineSmootherKind::MatrixFree)
            {
                AddSphereDispatch(ctx.Seq, ctx.RuntimePassKey(at + "ResGrad"), "PtCellGradCS", sc::PtCellGradCS::Bindings, cells);
                AddSphereDispatch(ctx.Seq, ctx.RuntimePassKey(at + "ResTraction"), "PtEdgeTractionCS", sc::PtEdgeTractionCS::Bindings, ctx.EdgesOf(level));
                AddSphereDispatch(ctx.Seq, ctx.RuntimePassKey(at + "Residual"), "MgResidualCS", sc::MgResidualCS::Bindings, cells);
            }
            else
            {
                AddSphereDispatch(ctx.Seq, ctx.RuntimePassKey(at + "ToFrame"), "GalToFrameCS", sc::GalToFrameCS::Bindings, cells);
                AddSphereDispatch(ctx.Seq, ctx.RuntimePassKey(at + "Residual"), "GalResidualCS", sc::GalResidualCS::Bindings, cells * k_GalRowLanes);
            }

            if (copies)
            {
                AddVecCopy(ctx, ctx.RuntimePassKey(at + "DbgAfterResidualR"), fine.MgR, ctx.DebugKeys[4u], cells);
            }

            ctx.SetLevel(level + 1);
            const int32_t coarseCells = ctx.CellsOf(level + 1);
            const auto restrictPass = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "MgRestrictCS");
                pass.BindByName(sc::MgRestrictCS::Bindings);
                BindOtherLevel(ctx, pass, sc::MgRestrictCS::Bindings, "Fine", fine);
                pass.DispatchThreads(coarseCells, 1, 1);
            };
            ctx.Seq.AddDispatch(ctx.RuntimePassKey(at + "Restrict"), k_Trigger, k_Queue, restrictPass);

            if (copies)
            {
                AddVecCopy(ctx, ctx.RuntimePassKey(at + "DbgAfterRestrictCoarseB"), ctx.Level(level + 1).MgB, ctx.DebugKeys[5u], coarseCells);
            }
        }

        const int32_t coarsest = levelCount - 1;
        const std::string atCoarsest = std::format("Sphere.{}L{}", tag, coarsest);
        ctx.SetLevel(coarsest);
        AddSphereDispatch(ctx.Seq, ctx.RuntimePassKey(atCoarsest + "Direct"), "GalDirectCS", sc::GalDirectCS::Bindings, k_GalDirectThreads);

        for (int32_t level = levelCount - 2; level >= 0; --level)
        {
            const std::string at = std::format("Sphere.{}L{}", tag, level);
            const MgLevelKeys& coarse = ctx.Level(level + 1);
            const int32_t cells = ctx.CellsOf(level);
            ctx.SetLevel(level);

            const auto prolongPass = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "MgProlongAddCS");
                pass.BindByName(sc::MgProlongAddCS::Bindings);
                BindOtherLevel(ctx, pass, sc::MgProlongAddCS::Bindings, "Coarse", coarse);
                pass.DispatchThreads(cells, 1, 1);
            };
            ctx.Seq.AddDispatch(ctx.RuntimePassKey(at + "Prolong"), k_Trigger, k_Queue, prolongPass);
            AddSweeps(ctx, ctx.RuntimePassKey(at + "Post"), level, k_MgPostSweeps);
        }

        ctx.SetLevel(0);
    }
}
