#include "SphereMgBicg.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibrary.host.hpp"
#include "SphereConstants.hpp"
#include "SphereGraphCommon.hpp"
#include "SphereTypes.hpp"
#include <cstdint>
#include <span>

namespace continuum::sphere::detail
{
    namespace
    {
        // BicgInit: r = f - A x (x = the last step's velocity), r0 = r, p = v = 0, the scalars, (f, f), (r, r)
        void BuildBicgInitGroup(const MgBuildContext& ctx)
        {
            namespace sc = planet_continuum_shaders::ContinuumSphere;
            loom::PassGroupScope scope = ctx.Seq.OpenGroup(BicgInitGroup);
            ctx.SetLevel(0);

            AddTractionsOf(ctx, BicgInitVelGradPassKey, BicgInitVelTractionPassKey, VelKey);

            const int32_t cellCount = ctx.Cfg.CellCount;
            ctx.Seq.AddDispatch(BicgInitResidualPassKey, k_Trigger, k_Queue, [cellCount](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "MgResidualCS");
                pass.BindByName(sc::MgResidualCS::Bindings);
                pass.Bind("MgBIn", CellForceKey);
                pass.Bind("MgXIn", VelKey);
                pass.Bind("MgROut", BiRKey, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cellCount, 1, 1);
            });

            AddVecCopy(ctx, BicgInitR0PassKey, BiRKey, BiR0Key, cellCount);
            AddMgZero(ctx, BicgInitZeroPPassKey, BiPKey);
            AddMgZero(ctx, BicgInitZeroVPassKey, BiVKey);
            AddBicgScalars(ctx, BicgInitScalarsPassKey, 0u);
            AddDotProduct(ctx, BicgInitDotFFPartialPassKey, BicgInitDotFFFinishPassKey, CellForceKey, CellForceKey, k_SlotFF);
            AddDotProduct(ctx, BicgInitDotRRPartialPassKey, BicgInitDotRRFinishPassKey, BiRKey, BiRKey, k_SlotRR);
        }

        // BicgIter: one preconditioned BiCGStab iteration (van der Vorst 1992)
        void BuildBicgIterGroup(const MgBuildContext& ctx)
        {
            namespace sc = shaders::ContinuumSphere;
            loom::PassGroupScope scope = ctx.Seq.OpenGroup(BicgIterGroup);
            ctx.SetLevel(0);

            const MgLevelKeys& top = ctx.Level(0);
            const int32_t cellCount = ctx.Cfg.CellCount;

            AddDotProduct(ctx, BicgDotR0RPartialPassKey, BicgDotR0RFinishPassKey, BiR0Key, BiRKey, k_SlotRhoNew);
            AddBicgScalars(ctx, BicgBetaPassKey, 1u);
            AddSphereDispatch(ctx.Seq, BicgUpdatePPassKey, "BicgUpdatePCS", sc::BicgUpdatePCS::Bindings, cellCount);
            AddVecCopy(ctx, BicgCopyPToBPassKey, BiPKey, top.MgB, cellCount);
            AddVCycle(ctx, "VcA");
            AddVecCopy(ctx, BicgCopyXToPhPassKey, top.MgX, BiPhKey, cellCount);
            AddApplyOp(ctx, BicgApplyPhGradPassKey, BicgApplyPhTractionPassKey, BicgApplyPhApplyPassKey, BiPhKey, BiVKey);
            AddDotProduct(ctx, BicgDotR0VPartialPassKey, BicgDotR0VFinishPassKey, BiR0Key, BiVKey, k_SlotR0V);
            AddBicgScalars(ctx, BicgAlphaPassKey, 2u);
            AddSphereDispatch(ctx.Seq, BicgUpdateSPassKey, "BicgUpdateSCS", sc::BicgUpdateSCS::Bindings, cellCount);
            AddVecCopy(ctx, BicgCopySToBPassKey, BiSKey, top.MgB, cellCount);
            AddVCycle(ctx, "VcB");
            AddVecCopy(ctx, BicgCopyXToShPassKey, top.MgX, BiShKey, cellCount);
            AddApplyOp(ctx, BicgApplyShGradPassKey, BicgApplyShTractionPassKey, BicgApplyShApplyPassKey, BiShKey, BiTKey);
            AddDotProduct(ctx, BicgDotTSPartialPassKey, BicgDotTSFinishPassKey, BiTKey, BiSKey, k_SlotTS);
            AddDotProduct(ctx, BicgDotTTPartialPassKey, BicgDotTTFinishPassKey, BiTKey, BiTKey, k_SlotTT);
            AddBicgScalars(ctx, BicgOmegaPassKey, 3u);
            AddSphereDispatch(ctx.Seq, BicgUpdateXRPassKey, "BicgUpdateXRCS", sc::BicgUpdateXRCS::Bindings, cellCount);
            AddDotProduct(ctx, BicgDotRRPartialPassKey, BicgDotRRFinishPassKey, BiRKey, BiRKey, k_SlotRR);
        }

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
        BuildBicgInitGroup(ctx);
        BuildBicgIterGroup(ctx);
        BuildSolveFinalGroup(ctx);

        seq.SetBindPrefix("Sphere.");
    }
}
