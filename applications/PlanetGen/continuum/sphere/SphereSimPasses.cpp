#include "Declarations.hpp"
#include "Iteration.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "SequenceBuilder.hpp"
#include "SphereGraphCommon.hpp"
#include "SphereTypes.hpp"
#include <algorithm>
#include <cstdint>

namespace continuum::sphere::detail
{
    void BuildPrepPassGroup(const GraphConfig& cfg, loom::SequenceBuilder& seq)
    {
        namespace sc = shaders::ContinuumSphere;
        loom::PassGroupScope scope = seq.OpenGroup(PrepGroup);

        seq.AddDispatch(MantleDrivePassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "MantleDriveCS");
            pass.BindByName(sc::MantleDriveCS::Bindings);
            pass.BindFrameStart("ThicknessIn", ThicknessKey);
            pass.Params(MantleDrivePushKey);
            pass.DispatchThreads(cfg.CellCount, 1, 1);
        });

        seq.AddDispatch(PrepCellsPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "PrepCellsCS");
            pass.BindByName(sc::PrepCellsCS::Bindings);
            pass.BindFrameStart("ThicknessIn", ThicknessKey);
            pass.BindFrameStart("TraitIn", TraitKey);
            pass.BindFrameStart("DamageIn", DamageKey);
            pass.BindFrameStart("EdotIn", EdotKey);
            pass.DispatchThreads(cfg.CellCount, 1, 1);
        });

        AddSphereDispatch(seq, PrepCellLandPassKey, "CellLandCS", sc::CellLandCS::Bindings, cfg.CellCount);
        AddSphereDispatch(seq, PrepForcePassKey, "PrepForceCS", sc::PrepForceCS::Bindings, cfg.CellCount);
        AddSphereDispatch(seq, RhsNormPassKey, "RhsNormCS", sc::RhsNormCS::Bindings, cfg.CellCount);

        seq.AddDispatch(RhsNormFinishPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "ReduceNormFinishCS");
            pass.BindByName(sc::ReduceNormFinishCS::Bindings);
            pass.StaticParams(ReduceFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount) });
            pass.DispatchThreads(k_ReduceThreads, 1, 1);
        });
    }

    void BuildPtBatchPassGroup(const GraphConfig& cfg, loom::SequenceBuilder& seq)
    {
        namespace sc = shaders::ContinuumSphere;
        loom::PassGroupScope scope = seq.OpenGroup(PtBatchGroup);

        // One pseudo-transient iteration is three passes: gradient, tractions, update
        const auto ptIteration = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
        {
            switch (iteration.Index % 3u)
            {
            case 0u:
                EmitPtCellGrad(pass, cfg.CellCount, VelKey);
                break;
            case 1u:
                EmitPtEdgeTraction(pass, cfg.EdgeCount, VelKey);
                break;
            default:
                pass.Shader("ContinuumSphere", "PtUpdateCS");
                pass.BindByName(sc::PtUpdateCS::Bindings);
                pass.DispatchThreads(cfg.CellCount, 1, 1);
                break;
            }
        };

        seq.AddIterated(PtIterPassKey, static_cast<uint32_t>(k_PtBatchSize) * 3u, k_Trigger, k_Queue, ptIteration);

        // Final stress/grad refresh + residual norm
        seq.AddDispatch(PtGradFinalPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            EmitPtCellGrad(pass, cfg.CellCount, VelKey);
        });
        seq.AddDispatch(PtTractionFinalPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            EmitPtEdgeTraction(pass, cfg.EdgeCount, VelKey);
        });

        seq.AddDispatch(PtResidNormPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "PtResidualNormCS");
            pass.BindByName(sc::PtResidualNormCS::Bindings);
            pass.Bind("VelIn", VelKey);
            pass.DispatchThreads(cfg.CellCount, 1, 1);
        });

        seq.AddDispatch(PtResidFinishPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "ReduceNormFinishCS");
            pass.BindByName(sc::ReduceNormFinishCS::Bindings);
            pass.StaticParams(ReduceFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount) });
            pass.DispatchThreads(k_ReduceThreads, 1, 1);
        });
    }

    void BuildVelAndEdotPassGroup(const GraphConfig& cfg,
                                  loom::SequenceBuilder& seq,
                                  const loom::PingPong<loom::Buffer>& smoothRing)
    {
        namespace sc = shaders::ContinuumSphere;
        loom::PassGroupScope scope = seq.OpenGroup(VelAndEdotGroup);

        seq.AddDispatch(PostSolveStrainPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "PostSolveStrainCS");
            pass.BindByName(sc::PostSolveStrainCS::Bindings);
            pass.Bind("SmoothOut", smoothRing.Initial(), loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cfg.CellCount, 1, 1);
        });

        seq.AddIterated(SmoothEdotPassKey, static_cast<uint32_t>(cfg.SmoothSweeps), k_Trigger, k_Queue,
                        [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
        {
            pass.Shader("ContinuumSphere", "SmoothEdotCS");
            pass.BindByName(sc::SmoothEdotCS::Bindings);
            pass.Bind("SmoothIn", smoothRing.Read(iteration));
            pass.Bind("SmoothOut", smoothRing.Write(iteration), loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cfg.CellCount, 1, 1);
        });

        seq.AddDispatch(UpdateEdotPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "UpdateEdotCS");
            pass.BindByName(sc::UpdateEdotCS::Bindings);
            pass.BindFrameStart("ThicknessIn", ThicknessKey);
            pass.Bind("SmoothIn", smoothRing.Last());
            pass.DispatchThreads(cfg.CellCount, 1, 1);
        });
    }

    // Group 4a-init & 4a-step: Sparse 8x8 Tiled Marker-in-Cell (LD1/LD2/LD3/LD6)
    void BuildMarkerPassGroups(const GraphConfig& cfg, loom::SequenceBuilder& seq)
    {
        if (cfg.MarkerTileCount <= 0)
        {
            return;
        }

        namespace sc = shaders::ContinuumSphere;
        {
            loom::PassGroupScope scope = seq.OpenGroup(MarkerInitGroup);
            AddSphereDispatch(seq, MarkerInitPoolPassKey, "MarkerInitPoolCS", sc::MarkerInitPoolCS::Bindings, std::max(cfg.MarkerTileCount, cfg.MarkerPoolTiles));
            AddSphereDispatch(seq, MarkerSeedTilesPassKey, "MarkerSeedTilesCS", sc::MarkerSeedTilesCS::Bindings, cfg.MarkerTileCount * k_MarkerTileCells);
            AddSphereDispatch(seq, MarkerInitSmoothTraitPassKey, "MarkerSmoothTraitCS", sc::MarkerSmoothTraitCS::Bindings, cfg.CellCount);
        }

        {
            loom::PassGroupScope scope = seq.OpenGroup(MarkerStepGroup);

            seq.AddDispatch(MarkerClearFramePassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "MarkerClearFrameCS");
                pass.BindByName(sc::MarkerClearFrameCS::Bindings);
                pass.Bind("MarkerTileNeedRW", MarkerTileNeedKey, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cfg.MarkerTileCount, 1, 1);
            });

            seq.AddDispatch(MarkerAdvectPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "MarkerAdvectCS");
                pass.BindByName(sc::MarkerAdvectCS::Bindings);
                pass.Bind("VelIn", VelKey);
                pass.DispatchThreads(cfg.MarkerTileCount * k_MarkerTileCells, 1, 1);
            });

            AddSphereDispatch(seq, MarkerAllocTilesPassKey, "MarkerAllocTilesCS", sc::MarkerAllocTilesCS::Bindings, cfg.MarkerTileCount);
            AddSphereDispatch(seq, MarkerMigratePassKey, "MarkerMigrateCS", sc::MarkerMigrateCS::Bindings, cfg.MarkerMigrateCap);

            seq.AddDispatch(MarkerTileSortAndP2GPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "MarkerTileSortAndP2GCS");
                pass.BindByName(sc::MarkerTileSortAndP2GCS::Bindings);
                pass.Bind("ArcIn", ArcBKey);
                pass.BindFrameStart("FlexureOffsetIn", FlexureOffsetKey);
                pass.Params(MarkerTileSortPushKey);
                pass.DispatchThreads(cfg.MarkerTileCount * k_MarkerTileCells, 1, 1);
            });

            AddSphereDispatch(seq, MarkerSmoothTraitPassKey, "MarkerSmoothTraitCS", sc::MarkerSmoothTraitCS::Bindings, cfg.CellCount);
            AddSphereDispatch(seq, MarkerReleaseEmptyPassKey, "MarkerReleaseEmptyTilesCS", sc::MarkerReleaseEmptyTilesCS::Bindings, cfg.MarkerTileCount);
        }
    }

    // Group 4b: FlexureGroup (post-step elastic plate flexural isostasy)
    void BuildFlexurePassGroup(const GraphConfig& cfg,
                               loom::SequenceBuilder& seq,
                               const std::optional<loom::PingPong<loom::Buffer>>& flexRing,
                               loom::ResourceKey<loom::Buffer> flexInitial)
    {
        namespace sc = shaders::ContinuumSphere;
        loom::PassGroupScope scope = seq.OpenGroup(FlexureGroup);

        seq.AddDispatch(FlexureInitPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "FlexureInitCS");
            pass.BindByName(sc::FlexureInitCS::Bindings);
            pass.Bind("FlexStateOut", flexInitial, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cfg.CellCount, 1, 1);
        });

        if (cfg.FlexureSweeps > 0)
        {
            seq.AddIterated(FlexureStepPassKey, static_cast<uint32_t>(cfg.FlexureSweeps), k_Trigger, k_Queue,
                            [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
            {
                pass.Shader("ContinuumSphere", "FlexureStepCS");
                pass.BindByName(sc::FlexureStepCS::Bindings);
                pass.Bind("FlexStateIn", flexRing->Read(iteration));
                pass.Bind("FlexStateOut", flexRing->Write(iteration), loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cfg.CellCount, 1, 1);
            });
        }

        seq.AddDispatch(FlexureCommitPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "FlexureCommitCS");
            pass.BindByName(sc::FlexureCommitCS::Bindings);
            pass.Bind("FlexStateIn", flexRing.has_value() ? flexRing->Last() : flexInitial);
            pass.DispatchThreads(cfg.CellCount, 1, 1);
        });
    }

    // Group 5: RenderSheetGroup (GPU 2x2 diagnostic sheet for FrameCapture)
    void BuildRenderSheetPassGroup(const GraphConfig& cfg, loom::SequenceBuilder& seq)
    {
        namespace sc = shaders::ContinuumSphere;
        loom::PassGroupScope scope = seq.OpenGroup(RenderSheetGroup);

        seq.AddDispatch(RenderSheetPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "RenderSheetCS");
            pass.BindByName(sc::RenderSheetCS::Bindings);
            pass.Bind("VelIn", VelKey);
            pass.Params(RenderSheetPushKey);
            pass.DispatchThreads(static_cast<int32_t>(cfg.SheetWidth),
                                 static_cast<int32_t>(cfg.SheetHeight),
                                 1);
        });
    }
}
