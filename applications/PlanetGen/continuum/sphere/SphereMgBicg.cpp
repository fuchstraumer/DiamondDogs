#include "SphereMgBicg.hpp"
#include "Declarations.hpp"
#include "GpuBicgStabBuilder.hpp"
#include "GpuSolverTypes.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "SequenceBuilder.hpp"
#include "SphereConstants.hpp"
#include "SphereGraphCommon.hpp"
#include "SphereTypes.hpp"
#include <cstdint>
#include <optional>
#include <span>

namespace continuum::sphere::detail
{
    namespace
    {
        // SolveFinal: the gradient of the solved velocity, which PostSolveStrainCS reads
        void BuildSolveFinalGroup(const MgBuildContext& ctx)
        {
            loom::PassGroupScope scope = ctx.Seq.OpenGroup(SolveFinalGroup);
            ctx.SetLevel(0);

            const int32_t cellCount = ctx.Cfg.CellCount;
            ctx.Seq.AddDispatch(SolveFinalGradPassKey, k_Trigger, k_Queue, [cellCount](loom::DispatchBuilder& pass)
            {
                EmitPtCellGrad(pass, cellCount, VelKey);
            });
        }
    }

    void BuildMultipassBiCGPassGroups(loom::GraphBuilder& graph,
                                      const GraphConfig& cfg,
                                      loom::SequenceBuilder& seq,
                                      std::span<const MgLevelKeys> level_keys,
                                      std::span<const loom::ResourceKey<loom::Buffer>> debug_keys)
    {
        const MgBuildContext ctx
        {
            .Graph = graph,
            .Cfg = cfg,
            .Seq = seq,
            .LevelKeys = level_keys,
            .DebugKeys = debug_keys,
        };

        BuildMgSetupGroup(ctx);

        const MgLevelKeys& top = ctx.Level(0);
        const planet::solver::GpuSolverConfig solverConfig = MakeContinuumSolverConfig(cfg);
        const planet::solver::GpuSolverHooks solverHooks = MakeContinuumSolverHooks(ctx);
        const planet::solver::GpuBicgBuffers solverBuffers
        {
            .X = VelKey,
            .B = CellForceKey,
            .R = BiRKey,
            .R0 = BiR0Key,
            .P = BiPKey,
            .V = BiVKey,
            .S = BiSKey,
            .T = BiTKey,
            .Ph = BiPhKey,
            .Sh = BiShKey,
            .TopMgX = top.MgX,
            .TopMgB = top.MgB,
        };
        const planet::solver::GpuBicgGroupKeys solverGroups
        {
            .KeyPrefix = "Sphere.",
            .InitGroup = BicgInitGroup,
            .IterGroup = BicgIterGroup,
            .RefineInitGroup = std::nullopt,
            .RefineAccumGroup = std::nullopt,
        };
        planet::solver::BuildGpuBicgPassGroups(graph, seq, solverConfig, solverHooks, solverBuffers, solverGroups);

        BuildSolveFinalGroup(ctx);

        seq.SetBindPrefix("Sphere.");
    }
}
