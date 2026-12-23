#include "Declarations.hpp"
#include "GpuMgCycleBuilder.hpp"
#include "GpuSolverTypes.hpp"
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
        void AddSweeps(const MgBuildContext& ctx, loom::PassKey pass_key, int32_t level, int32_t sweeps);
        void HookSetLevel(void* user_data, loom::SequenceBuilder& seq, int32_t level);
        void HookEmitApplyOp(void* user_data,
                             loom::GraphBuilder& graph,
                             loom::SequenceBuilder& seq,
                             std::string_view pass_prefix,
                             loom::ResourceKey<loom::Buffer> x,
                             loom::ResourceKey<loom::Buffer> y);
        void HookEmitInitResidual(void* user_data,
                                  loom::GraphBuilder& graph,
                                  loom::SequenceBuilder& seq,
                                  std::string_view pass_prefix,
                                  loom::ResourceKey<loom::Buffer> b,
                                  loom::ResourceKey<loom::Buffer> x,
                                  loom::ResourceKey<loom::Buffer> r);
        void HookEmitVecCopy(void* user_data,
                             loom::SequenceBuilder& seq,
                             loom::PassKey pass_key,
                             loom::ResourceKey<loom::Buffer> src,
                             loom::ResourceKey<loom::Buffer> dst,
                             int32_t cells);
        void HookEmitVecZero(void* user_data,
                             loom::SequenceBuilder& seq,
                             loom::PassKey pass_key,
                             loom::ResourceKey<loom::Buffer> vec,
                             int32_t cells);
        void HookEmitDotProduct(void* user_data,
                                loom::SequenceBuilder& seq,
                                loom::PassKey partial_key,
                                loom::PassKey finish_key,
                                loom::ResourceKey<loom::Buffer> a,
                                loom::ResourceKey<loom::Buffer> b,
                                uint32_t slot);
        void HookEmitBicgScalars(void* user_data,
                                 loom::SequenceBuilder& seq,
                                 loom::PassKey pass_key,
                                 uint32_t mode);
        void HookEmitBicgUpdateP(void* user_data,
                                 loom::SequenceBuilder& seq,
                                 loom::PassKey pass_key);
        void HookEmitBicgUpdateS(void* user_data,
                                 loom::SequenceBuilder& seq,
                                 loom::PassKey pass_key);
        void HookEmitBicgUpdateXR(void* user_data,
                                  loom::SequenceBuilder& seq,
                                  loom::PassKey pass_key);
        void HookEmitMgZeroX(void* user_data,
                             loom::SequenceBuilder& seq,
                             loom::PassKey pass_key,
                             int32_t level);
        void HookEmitMgPreSmooth(void* user_data,
                                 loom::SequenceBuilder& seq,
                                 loom::PassKey pass_key,
                                 int32_t level,
                                 int32_t sweeps);
        void HookEmitMgPostSmooth(void* user_data,
                                  loom::SequenceBuilder& seq,
                                  loom::PassKey pass_key,
                                  int32_t level,
                                  int32_t sweeps);
        void HookEmitMgResidual(void* user_data,
                                loom::GraphBuilder& graph,
                                loom::SequenceBuilder& seq,
                                std::string_view pass_prefix,
                                int32_t level);
        void HookEmitMgRestrict(void* user_data,
                                loom::SequenceBuilder& seq,
                                loom::PassKey pass_key,
                                int32_t fine_level,
                                int32_t coarse_level);
        void HookEmitMgProlongAdd(void* user_data,
                                  loom::SequenceBuilder& seq,
                                  loom::PassKey pass_key,
                                  int32_t fine_level,
                                  int32_t coarse_level);
        void HookEmitMgCoarsestSolve(void* user_data,
                                     loom::SequenceBuilder& seq,
                                     loom::PassKey pass_key,
                                     int32_t coarsest_level);
        void HookEmitMgDebugCopy(void* user_data,
                                 loom::GraphBuilder& graph,
                                 loom::SequenceBuilder& seq,
                                 std::string_view tag,
                                 int32_t level,
                                 planet::solver::GpuMgDebugPoint point);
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

    planet::solver::GpuSolverConfig MakeContinuumSolverConfig(const GraphConfig& cfg)
    {
        return planet::solver::GpuSolverConfig
        {
            .LevelCount = cfg.LevelCount,
            .LevelCells = cfg.LevelCells,
            .PreSweeps = static_cast<int32_t>(k_MgPreSweeps),
            .PostSweeps = static_cast<int32_t>(k_MgPostSweeps),
            .CycleKind = planet::solver::GpuCycleKind::VCycle,
            .WCycleStartLevel = 0,
            .BicgRestartIters = k_BicgRestartIters,
            .MaxIterations = 0,
            .RelativeTolerance = 0.0,
            .MaxRefinementPasses = 1,
            .VerboseStats = false,
        };
    }

    planet::solver::GpuSolverHooks MakeContinuumSolverHooks(const MgBuildContext& ctx)
    {
        return planet::solver::GpuSolverHooks
        {
            .UserData = const_cast<MgBuildContext*>(&ctx),
            .SetLevel = &HookSetLevel,
            .EmitApplyOp = &HookEmitApplyOp,
            .EmitInitResidual = &HookEmitInitResidual,
            .EmitVecCopy = &HookEmitVecCopy,
            .EmitVecZero = &HookEmitVecZero,
            .EmitDotProduct = &HookEmitDotProduct,
            .EmitBicgScalars = &HookEmitBicgScalars,
            .EmitBicgUpdateP = &HookEmitBicgUpdateP,
            .EmitBicgUpdateS = &HookEmitBicgUpdateS,
            .EmitBicgUpdateXR = &HookEmitBicgUpdateXR,
            .EmitMgZeroX = &HookEmitMgZeroX,
            .EmitMgPreSmooth = &HookEmitMgPreSmooth,
            .EmitMgPostSmooth = &HookEmitMgPostSmooth,
            .EmitMgResidual = &HookEmitMgResidual,
            .EmitMgRestrict = &HookEmitMgRestrict,
            .EmitMgProlongAdd = &HookEmitMgProlongAdd,
            .EmitMgCoarsestSolve = &HookEmitMgCoarsestSolve,
            .EmitMgDebugCopy = &HookEmitMgDebugCopy,
            .EmitRefineResidual = nullptr,
            .EmitRefineAccumulate = nullptr,
        };
    }

    // z = M^-1 b: one V-cycle, b in level 0's MgB, z in level 0's MgX
    void AddVCycle(const MgBuildContext& ctx, std::string_view tag)
    {
        const planet::solver::GpuSolverConfig config = MakeContinuumSolverConfig(ctx.Cfg);
        const planet::solver::GpuSolverHooks hooks = MakeContinuumSolverHooks(ctx);
        planet::solver::BuildGpuMgCycle(ctx.Graph, ctx.Seq, config, hooks, "Sphere.", tag);
    }

    namespace
    {
        // Block Jacobi sweeps on one level. Level 0 is matrix-free: gradient, tractions, update. Coarse levels
        // are Galerkin: residual, update.
        void AddSweeps(const MgBuildContext& ctx, loom::PassKey pass_key, int32_t level, int32_t sweeps)
        {
            namespace sc = planet_continuum_shaders::ContinuumSphere;
            const int32_t cells = ctx.CellsOf(level);
            const int32_t edges = ctx.EdgesOf(level);
            const uint32_t sweepCount = static_cast<uint32_t>(sweeps);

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
                ctx.Seq.AddIterated(pass_key, sweepCount * 3u, k_Trigger, k_Queue, fineSweep);
            }
            else
            {
                ctx.Seq.AddIterated(pass_key, sweepCount * 2u, k_Trigger, k_Queue, coarseSweep);
            }
        }

        void HookSetLevel(void* user_data, loom::SequenceBuilder& seq, int32_t level)
        {
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            seq.SetBindPrefix(ctx->Level(level).Prefix);
        }

        void HookEmitApplyOp(void* user_data,
                             loom::GraphBuilder& graph,
                             loom::SequenceBuilder& seq,
                             std::string_view pass_prefix,
                             loom::ResourceKey<loom::Buffer> x,
                             loom::ResourceKey<loom::Buffer> y)
        {
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            const loom::PassKey gradKey = loom::PassKey::FromName(graph, std::format("{}Grad", pass_prefix));
            const loom::PassKey tractionKey = loom::PassKey::FromName(graph, std::format("{}Traction", pass_prefix));
            const loom::PassKey applyKey = loom::PassKey::FromName(graph, std::format("{}Apply", pass_prefix));
            (void)seq;
            AddApplyOp(*ctx, gradKey, tractionKey, applyKey, x, y);
        }

        void HookEmitInitResidual(void* user_data,
                                  loom::GraphBuilder& graph,
                                  loom::SequenceBuilder& seq,
                                  std::string_view pass_prefix,
                                  loom::ResourceKey<loom::Buffer> b,
                                  loom::ResourceKey<loom::Buffer> x,
                                  loom::ResourceKey<loom::Buffer> r)
        {
            namespace sc = planet_continuum_shaders::ContinuumSphere;
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            const loom::PassKey gradKey = loom::PassKey::FromName(graph, std::format("{}VelGrad", pass_prefix));
            const loom::PassKey tractionKey = loom::PassKey::FromName(graph, std::format("{}VelTraction", pass_prefix));
            const loom::PassKey residKey = loom::PassKey::FromName(graph, std::format("{}Residual", pass_prefix));

            AddTractionsOf(*ctx, gradKey, tractionKey, x);

            const int32_t cellCount = ctx->Cfg.CellCount;
            seq.AddDispatch(residKey, k_Trigger, k_Queue, [b, x, r, cellCount](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "MgResidualCS");
                pass.BindByName(sc::MgResidualCS::Bindings);
                pass.Bind("MgBIn", b);
                pass.Bind("MgXIn", x);
                pass.Bind("MgROut", r, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cellCount, 1, 1);
            });
        }

        void HookEmitVecCopy(void* user_data,
                             loom::SequenceBuilder& seq,
                             loom::PassKey pass_key,
                             loom::ResourceKey<loom::Buffer> src,
                             loom::ResourceKey<loom::Buffer> dst,
                             int32_t cells)
        {
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            (void)seq;
            AddVecCopy(*ctx, pass_key, src, dst, cells);
        }

        void HookEmitVecZero(void* user_data,
                             loom::SequenceBuilder& seq,
                             loom::PassKey pass_key,
                             loom::ResourceKey<loom::Buffer> vec,
                             int32_t cells)
        {
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            (void)seq;
            (void)cells;
            AddMgZero(*ctx, pass_key, vec);
        }

        void HookEmitDotProduct(void* user_data,
                                loom::SequenceBuilder& seq,
                                loom::PassKey partial_key,
                                loom::PassKey finish_key,
                                loom::ResourceKey<loom::Buffer> a,
                                loom::ResourceKey<loom::Buffer> b,
                                uint32_t slot)
        {
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            (void)seq;
            AddDotProduct(*ctx, partial_key, finish_key, a, b, slot);
        }

        void HookEmitBicgScalars(void* user_data,
                                 loom::SequenceBuilder& seq,
                                 loom::PassKey pass_key,
                                 uint32_t mode)
        {
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            (void)seq;
            AddBicgScalars(*ctx, pass_key, mode);
        }

        void HookEmitBicgUpdateP(void* user_data,
                                 loom::SequenceBuilder& seq,
                                 loom::PassKey pass_key)
        {
            namespace sc = planet_continuum_shaders::ContinuumSphere;
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            AddSphereDispatch(seq, pass_key, "BicgUpdatePCS", sc::BicgUpdatePCS::Bindings, ctx->Cfg.CellCount);
        }

        void HookEmitBicgUpdateS(void* user_data,
                                 loom::SequenceBuilder& seq,
                                 loom::PassKey pass_key)
        {
            namespace sc = planet_continuum_shaders::ContinuumSphere;
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            AddSphereDispatch(seq, pass_key, "BicgUpdateSCS", sc::BicgUpdateSCS::Bindings, ctx->Cfg.CellCount);
        }

        void HookEmitBicgUpdateXR(void* user_data,
                                  loom::SequenceBuilder& seq,
                                  loom::PassKey pass_key)
        {
            namespace sc = planet_continuum_shaders::ContinuumSphere;
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            AddSphereDispatch(seq, pass_key, "BicgUpdateXRCS", sc::BicgUpdateXRCS::Bindings, ctx->Cfg.CellCount);
        }

        void HookEmitMgZeroX(void* user_data,
                             loom::SequenceBuilder& seq,
                             loom::PassKey pass_key,
                             int32_t level)
        {
            namespace sc = planet_continuum_shaders::ContinuumSphere;
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            AddSphereDispatch(seq, pass_key, "MgZeroCS", sc::MgZeroCS::Bindings, ctx->CellsOf(level));
        }

        void HookEmitMgPreSmooth(void* user_data,
                                 loom::SequenceBuilder& seq,
                                 loom::PassKey pass_key,
                                 int32_t level,
                                 int32_t sweeps)
        {
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            (void)seq;
            AddSweeps(*ctx, pass_key, level, sweeps);
        }

        void HookEmitMgPostSmooth(void* user_data,
                                  loom::SequenceBuilder& seq,
                                  loom::PassKey pass_key,
                                  int32_t level,
                                  int32_t sweeps)
        {
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            (void)seq;
            AddSweeps(*ctx, pass_key, level, sweeps);
        }

        void HookEmitMgResidual(void* user_data,
                                loom::GraphBuilder& graph,
                                loom::SequenceBuilder& seq,
                                std::string_view pass_prefix,
                                int32_t level)
        {
            namespace sc = planet_continuum_shaders::ContinuumSphere;
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            const int32_t cells = ctx->CellsOf(level);

            if (level == 0 && ctx->Cfg.FineSmoother == FineSmootherKind::MatrixFree)
            {
                AddSphereDispatch(seq, loom::PassKey::FromName(graph, std::format("{}ResGrad", pass_prefix)), "PtCellGradCS", sc::PtCellGradCS::Bindings, cells);
                AddSphereDispatch(seq, loom::PassKey::FromName(graph, std::format("{}ResTraction", pass_prefix)), "PtEdgeTractionCS", sc::PtEdgeTractionCS::Bindings, ctx->EdgesOf(level));
                AddSphereDispatch(seq, loom::PassKey::FromName(graph, std::format("{}Residual", pass_prefix)), "MgResidualCS", sc::MgResidualCS::Bindings, cells);
            }
            else
            {
                AddSphereDispatch(seq, loom::PassKey::FromName(graph, std::format("{}ToFrame", pass_prefix)), "GalToFrameCS", sc::GalToFrameCS::Bindings, cells);
                AddSphereDispatch(seq, loom::PassKey::FromName(graph, std::format("{}Residual", pass_prefix)), "GalResidualCS", sc::GalResidualCS::Bindings, cells * k_GalRowLanes);
            }
        }

        void HookEmitMgRestrict(void* user_data,
                                loom::SequenceBuilder& seq,
                                loom::PassKey pass_key,
                                int32_t fine_level,
                                int32_t coarse_level)
        {
            namespace sc = planet_continuum_shaders::ContinuumSphere;
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            const MgLevelKeys& fine = ctx->Level(fine_level);
            const int32_t coarseCells = ctx->CellsOf(coarse_level);

            const auto restrictPass = [ctx, fine, coarseCells](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "MgRestrictCS");
                pass.BindByName(sc::MgRestrictCS::Bindings);
                BindOtherLevel(*ctx, pass, sc::MgRestrictCS::Bindings, "Fine", fine);
                pass.DispatchThreads(coarseCells, 1, 1);
            };
            seq.AddDispatch(pass_key, k_Trigger, k_Queue, restrictPass);
        }

        void HookEmitMgProlongAdd(void* user_data,
                                  loom::SequenceBuilder& seq,
                                  loom::PassKey pass_key,
                                  int32_t fine_level,
                                  int32_t coarse_level)
        {
            namespace sc = planet_continuum_shaders::ContinuumSphere;
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            const MgLevelKeys& coarse = ctx->Level(coarse_level);
            const int32_t cells = ctx->CellsOf(fine_level);

            const auto prolongPass = [ctx, coarse, cells](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "MgProlongAddCS");
                pass.BindByName(sc::MgProlongAddCS::Bindings);
                BindOtherLevel(*ctx, pass, sc::MgProlongAddCS::Bindings, "Coarse", coarse);
                pass.DispatchThreads(cells, 1, 1);
            };
            seq.AddDispatch(pass_key, k_Trigger, k_Queue, prolongPass);
        }

        void HookEmitMgCoarsestSolve(void* user_data,
                                     loom::SequenceBuilder& seq,
                                     loom::PassKey pass_key,
                                     int32_t coarsest_level)
        {
            namespace sc = planet_continuum_shaders::ContinuumSphere;
            (void)coarsest_level;
            (void)user_data;
            AddSphereDispatch(seq, pass_key, "GalDirectCS", sc::GalDirectCS::Bindings, k_GalDirectThreads);
        }

        void HookEmitMgDebugCopy(void* user_data,
                                 loom::GraphBuilder& graph,
                                 loom::SequenceBuilder& seq,
                                 std::string_view tag,
                                 int32_t level,
                                 planet::solver::GpuMgDebugPoint point)
        {
            const MgBuildContext* ctx = static_cast<const MgBuildContext*>(user_data);
            (void)seq;

            if (ctx->DebugKeys.empty() || tag != "VcB" || level != k_DebugCopyLevel)
            {
                return;
            }

            const std::string at = std::format("Sphere.{}L{}", tag, level);
            const MgLevelKeys& fine = ctx->Level(level);
            const int32_t cells = ctx->CellsOf(level);

            switch (point)
            {
            case planet::solver::GpuMgDebugPoint::InB:
                AddVecCopy(*ctx, loom::PassKey::FromName(graph, at + "DbgInB"), fine.MgB, ctx->DebugKeys[0u], cells);
                break;
            case planet::solver::GpuMgDebugPoint::AfterZeroX:
                AddVecCopy(*ctx, loom::PassKey::FromName(graph, at + "DbgAfterZeroX"), fine.MgX, ctx->DebugKeys[1u], cells);
                break;
            case planet::solver::GpuMgDebugPoint::AfterPreX:
                AddVecCopy(*ctx, loom::PassKey::FromName(graph, at + "DbgAfterPreX"), fine.MgX, ctx->DebugKeys[2u], cells);
                break;
            case planet::solver::GpuMgDebugPoint::AfterPreR:
                AddVecCopy(*ctx, loom::PassKey::FromName(graph, at + "DbgAfterPreR"), fine.MgR, ctx->DebugKeys[3u], cells);
                break;
            case planet::solver::GpuMgDebugPoint::AfterResidualR:
                AddVecCopy(*ctx, loom::PassKey::FromName(graph, at + "DbgAfterResidualR"), fine.MgR, ctx->DebugKeys[4u], cells);
                break;
            case planet::solver::GpuMgDebugPoint::AfterRestrictCoarseB:
                AddVecCopy(*ctx,
                           loom::PassKey::FromName(graph, at + "DbgAfterRestrictCoarseB"),
                           ctx->Level(level + 1).MgB,
                           ctx->DebugKeys[5u],
                           ctx->CellsOf(level + 1));
                break;
            case planet::solver::GpuMgDebugPoint::Invalid:
                break;
            }
        }
    }
}
