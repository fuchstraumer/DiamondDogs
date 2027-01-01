#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "Iteration.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibrary.host.hpp"
#include "SphereConstants.hpp"
#include "SphereGraphCommon.hpp"
#include "SphereTypes.hpp"
#include <array>
#include <cstdint>
#include <format>
#include <string_view>
#include <utility>

namespace continuum::sphere::detail
{
    namespace
    {
        void BindBaseOrBuf(loom::DispatchBuilder& pass,
                           std::string_view slot,
                           loom::ResourceKey<loom::Buffer> buf)
        {
            if (buf == ThicknessKey || buf == VolcKey || buf == TraitKey || buf == MaficKey || buf == LipKey || buf == BasinFillKey)
            {
                pass.BindFrameStart(slot, buf);
            }
            else
            {
                pass.Bind(slot, buf);
            }
        }

        struct AdvectStageKeys
        {
            loom::PassKey Grad;
            loom::PassKey Flux;
            loom::PassKey Pos;
            loom::PassKey Apply;
        };

        struct StateSet
        {
            loom::ResourceKey<loom::Buffer> Thickness;
            loom::ResourceKey<loom::Buffer> Volc;
            loom::ResourceKey<loom::Buffer> Trait;
            loom::ResourceKey<loom::Buffer> Damage;
            loom::ResourceKey<loom::Buffer> Heat;
            loom::ResourceKey<loom::Buffer> Mafic;
            loom::ResourceKey<loom::Buffer> Lip;
            loom::ResourceKey<loom::Buffer> BasinFill;
        };

        void AddAdvectStage(loom::SequenceBuilder& seq,
                            const GraphConfig& cfg,
                            const AdvectStageKeys& keys,
                            const StateSet& in,
                            const StateSet& out,
                            uint32_t isStage2)
        {
            namespace sc = shaders::ContinuumSphere;

            seq.AddDispatch(keys.Grad, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "AdvectGradCS");
                pass.BindByName(sc::AdvectGradCS::Bindings);
                BindBaseOrBuf(pass, "ThicknessIn", in.Thickness);
                pass.DispatchThreads(cfg.CellCount, 1, 1);
            });

            seq.AddDispatch(keys.Flux, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "AdvectEdgeFluxCS");
                pass.BindByName(sc::AdvectEdgeFluxCS::Bindings);
                pass.Bind("VelIn", VelKey);
                BindBaseOrBuf(pass, "ThicknessIn", in.Thickness);
                pass.DispatchThreads(cfg.EdgeCount, 1, 1);
            });

            seq.AddDispatch(keys.Pos, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "AdvectPositivityCS");
                pass.BindByName(sc::AdvectPositivityCS::Bindings);
                BindBaseOrBuf(pass, "ThicknessIn", in.Thickness);
                pass.DispatchThreads(cfg.CellCount, 1, 1);
            });

            seq.AddDispatch(keys.Apply, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "AdvectApplyCS");
                pass.BindByName(sc::AdvectApplyCS::Bindings);
                BindBaseOrBuf(pass, "ThicknessIn", in.Thickness);
                BindBaseOrBuf(pass, "VolcIn", in.Volc);
                BindBaseOrBuf(pass, "TraitIn", in.Trait);
                pass.Bind("DamageIn", in.Damage);
                pass.Bind("CrustHeatIn", in.Heat);
                BindBaseOrBuf(pass, "MaficIn", in.Mafic);
                BindBaseOrBuf(pass, "LipIn", in.Lip);
                BindBaseOrBuf(pass, "BasinFillIn", in.BasinFill);
                pass.BindFrameStart("ThicknessBaseIn", ThicknessKey);
                pass.BindFrameStart("VolcBaseIn", VolcKey);
                pass.BindFrameStart("TraitBaseIn", TraitKey);
                pass.BindFrameStart("MaficBaseIn", MaficKey);
                pass.BindFrameStart("LipBaseIn", LipKey);
                pass.BindFrameStart("BasinFillBaseIn", BasinFillKey);
                pass.Bind("ThicknessOut", out.Thickness, loom::AccessModifier::WriteOnly);
                pass.Bind("VolcOut", out.Volc, loom::AccessModifier::WriteOnly);
                pass.Bind("TraitOut", out.Trait, loom::AccessModifier::WriteOnly);
                pass.Bind("DamageOut", out.Damage, loom::AccessModifier::WriteOnly);
                pass.Bind("CrustHeatOut", out.Heat, loom::AccessModifier::WriteOnly);
                pass.Bind("MaficOut", out.Mafic, loom::AccessModifier::WriteOnly);
                pass.Bind("LipOut", out.Lip, loom::AccessModifier::WriteOnly);
                pass.Bind("BasinFillOut", out.BasinFill, loom::AccessModifier::WriteOnly);
                pass.StaticParams(AdvectApplyPushParams{ .isStage2 = isStage2 });
                pass.DispatchThreads(cfg.CellCount, 1, 1);
            });
        }
    }

    // Group 4: TransportGroup (SSP-RK2 advection + Channel flow + Plumes + Ocean/Arc + Denudation)
    void BuildTransportPassGroup(loom::GraphBuilder& graph,
                                 const GraphConfig& cfg,
                                 loom::SequenceBuilder& seq)
    {
        namespace sc = shaders::ContinuumSphere;
        loom::PassGroupScope scope = seq.OpenGroup(TransportGroup);

        const StateSet baseSet{ ThicknessKey, VolcKey, TraitKey, DamageKey, CrustHeatKey, MaficKey, LipKey, BasinFillKey };
        const StateSet stage1Set{ ThicknessStage1Key, VolcStage1Key, TraitStage1Key, DamageStage1Key, CrustHeatStage1Key, MaficStage1Key, LipStage1Key, BasinFillStage1Key };
        const StateSet scratchSet{ ThicknessScratchKey, VolcScratchKey, TraitScratchKey, DamageScratchKey, CrustHeatScratchKey, MaficScratchKey, LipScratchKey, BasinFillScratchKey };

        // SSP-RK2 Stage 1: Base -> Stage1
        AddAdvectStage(seq, cfg,
                       AdvectStageKeys{ AdvectGradS1PassKey, AdvectFluxS1PassKey, AdvectPosS1PassKey, AdvectApplyS1PassKey },
                       baseSet, stage1Set, 0u);

        // SSP-RK2 Stage 2: Stage1 + Base -> Scratch
        AddAdvectStage(seq, cfg,
                       AdvectStageKeys{ AdvectGradS2PassKey, AdvectFluxS2PassKey, AdvectPosS2PassKey, AdvectApplyS2PassKey },
                       stage1Set, scratchSet, 1u);

        // Explicit Clark & Royden channel flow substeps ping-ponging Scratch <-> Stage1
        // The six state buffers are the advect stages' outputs, so they cannot be ring members: each substep
        // picks its source set by parity. Substep s reads set (s % 2) and writes the other set.
        const std::array<StateSet, 2> channelSets{ scratchSet, stage1Set };

        const auto channelSubstep = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
        {
            const uint32_t substep = iteration.Index;
            const StateSet& src = channelSets[substep % 2u];
            const StateSet& dst = channelSets[(substep + 1u) % 2u];

            pass.Shader("ContinuumSphere", "ChannelStepCS");
            pass.BindByName(sc::ChannelStepCS::Bindings);
            pass.StaticParams(ChannelStepParams{ .first = (substep == 0u) ? 1u : 0u });
            pass.Bind("ThicknessIn", src.Thickness);
            pass.Bind("VolcIn", src.Volc);
            pass.Bind("TraitIn", src.Trait);
            pass.Bind("DamageIn", src.Damage);
            pass.Bind("CrustHeatIn", src.Heat);
            pass.Bind("MaficIn", src.Mafic);
            pass.Bind("LipIn", src.Lip);
            pass.Bind("BasinFillIn", src.BasinFill);
            pass.Bind("ThicknessOut", dst.Thickness, loom::AccessModifier::WriteOnly);
            pass.Bind("VolcOut", dst.Volc, loom::AccessModifier::WriteOnly);
            pass.Bind("TraitOut", dst.Trait, loom::AccessModifier::WriteOnly);
            pass.Bind("DamageOut", dst.Damage, loom::AccessModifier::WriteOnly);
            pass.Bind("CrustHeatOut", dst.Heat, loom::AccessModifier::WriteOnly);
            pass.Bind("MaficOut", dst.Mafic, loom::AccessModifier::WriteOnly);
            pass.Bind("LipOut", dst.Lip, loom::AccessModifier::WriteOnly);
            pass.Bind("BasinFillOut", dst.BasinFill, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cfg.CellCount, 1, 1);
        };

        const uint32_t channelSubsteps = static_cast<uint32_t>(cfg.ChannelSubsteps);
        seq.AddIterated(ChannelPassKey, channelSubsteps, k_Trigger, k_Queue, channelSubstep);
        const StateSet& channelFinal = channelSets[channelSubsteps % 2u];

        // Copy final state back into persistent Thickness/Volc/Trait/Damage/Lip/BasinFill
        seq.AddDispatch(CopyStatePassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "CopyStateCS");
            pass.BindByName(sc::CopyStateCS::Bindings);
            pass.Bind("ThicknessIn", channelFinal.Thickness);
            pass.Bind("VolcIn", channelFinal.Volc);
            pass.Bind("TraitIn", channelFinal.Trait);
            pass.Bind("DamageIn", channelFinal.Damage);
            pass.Bind("CrustHeatIn", channelFinal.Heat);
            pass.Bind("MaficIn", channelFinal.Mafic);
            pass.Bind("LipIn", channelFinal.Lip);
            pass.Bind("BasinFillIn", channelFinal.BasinFill);
            pass.DispatchThreads(cfg.CellCount, 1, 1);
        });

        // Crust deposited by the mantle sources (plumes, flood basalts)
        seq.AddDispatch(MantleDepositPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "MantleDepositCS");
            pass.BindByName(sc::MantleDepositCS::Bindings);
            pass.BindFrameStart("OceanStateIn", OceanStateKey);
            pass.BindFrameStart("OceanElevIn", OceanElevKey);
            pass.BindFrameStart("FlexureOffsetIn", FlexureOffsetKey);
            pass.Params(MantleDepositPushKey);
            pass.DispatchThreads(cfg.CellCount, 1, 1);
        });

        // Oceanic age advection, ridge birth, subduction trenches, and coastal arc seeding.
        // Pick the starting arc buffer so the final propagated buffer is always persistent ArcBKey.
        const loom::ResourceKey<loom::Buffer> initialArcKey = ((cfg.ArcPropPasses % 2) == 1) ? ArcAKey : ArcBKey;
        seq.AddDispatch(OceanStepPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "OceanStepCS");
            pass.BindByName(sc::OceanStepCS::Bindings);
            pass.Bind("VelIn", VelKey);
            pass.BindFrameStart("OceanStateIn", OceanStateKey);
            pass.BindFrameStart("OceanElevIn", OceanElevKey);
            pass.BindFrameStart("FlexureOffsetIn", FlexureOffsetKey);
            pass.BindFrameStart("SeaMudIn", SeaMudKey);
            pass.BindFrameStart("SlabIn", SlabKey);
            pass.Bind("ArcOut", initialArcKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cfg.CellCount, 1, 1);
        });

        if (cfg.SeaMud)
        {
            seq.AddDispatch(SeaMudStepPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "SeaMudStepCS");
                pass.BindByName(sc::SeaMudStepCS::Bindings);
                pass.Bind("VelIn", VelKey);
                pass.BindFrameStart("SeaMudIn", SeaMudKey);
                pass.BindFrameStart("SlabIn", SlabKey);
                pass.DispatchThreads(cfg.CellCount, 1, 1);
            });

            AddSphereDispatch(seq, SeaMudCommitPassKey, "SeaMudCommitCS", sc::SeaMudCommitCS::Bindings, cfg.CellCount);
        }

        if (cfg.Slab)
        {
            seq.AddDispatch(SlabStepPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "SlabStepCS");
                pass.BindByName(sc::SlabStepCS::Bindings);
                pass.Bind("VelIn", VelKey);
                pass.BindFrameStart("OceanStateIn", OceanStateKey);
                pass.BindFrameStart("OceanElevIn", OceanElevKey);
                pass.BindFrameStart("FlexureOffsetIn", FlexureOffsetKey);
                pass.BindFrameStart("SlabIn", SlabKey);
                pass.DispatchThreads(cfg.CellCount, 1, 1);
            });

            AddSphereDispatch(seq, SlabCommitPassKey, "SlabCommitCS", sc::SlabCommitCS::Bindings, cfg.CellCount);
        }

        // Dilate forearc band to physical ~60 km width (min 1 cell) so o7 and o8 agree. Pass i writes
        // DilateA (even i) or DilateB (odd i) and reads what pass i - 1 wrote; pass 0 reads OceanStateScratch.
        // No pass writes OceanStateScratch, so it keeps OceanStepCS's undilated margin flag for the
        // denudation passes (HasOceanNeighbour). A ring cannot do this: its first source must be a member.
        const std::array<loom::ResourceKey<loom::Buffer>, 2> dilateOut{ OceanStateDilateAKey, OceanStateDilateBKey };
        const uint32_t dilatePasses = static_cast<uint32_t>(cfg.ForearcDilatePasses);

        if (dilatePasses > 0u)
        {
            seq.AddIterated(ForearcDilatePassKey, dilatePasses, k_Trigger, k_Queue,
                            [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
            {
                const loom::ResourceKey<loom::Buffer> src = (iteration.Index == 0u) ? OceanStateScratchKey : dilateOut[(iteration.Index - 1u) % 2u];
                pass.Shader("ContinuumSphere", "ForearcDilateCS");
                pass.BindByName(sc::ForearcDilateCS::Bindings);
                pass.Bind("OceanStateIn", src);
                pass.Bind("OceanStateOut", dilateOut[iteration.Index % 2u], loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cfg.CellCount, 1, 1);
            });
        }

        const loom::ResourceKey<loom::Buffer> oceanSrc = (dilatePasses > 0u) ? dilateOut[(dilatePasses - 1u) % 2u] : OceanStateScratchKey;

        // Propagate coastal subduction arc signal ~160 km inland (min 1 cell)
        loom::ResourceKey<loom::Buffer> arcSrc = initialArcKey;
        loom::ResourceKey<loom::Buffer> arcDst = (initialArcKey == ArcAKey) ? ArcBKey : ArcAKey;

        for (int32_t sw = 0; sw < cfg.ArcPropPasses; ++sw)
        {
            seq.AddDispatch(loom::PassKey::FromName(graph, std::format("Sphere.ArcProp_{}", sw)), k_Trigger, k_Queue,
                            [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "ArcPropagateCS");
                pass.BindByName(sc::ArcPropagateCS::Bindings);
                pass.Bind("ArcIn", arcSrc);
                pass.Bind("ArcOut", arcDst, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cfg.CellCount, 1, 1);
            });
            std::swap(arcSrc, arcDst);
        }

        // Commit OceanState/OceanElev, deposit bounded volcanic arcs, and reduce (arcAdded, forearcWeight)
        seq.AddDispatch(ArcDepositPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "ArcDepositCS");
            pass.BindByName(sc::ArcDepositCS::Bindings);
            pass.Bind("OceanStateIn", oceanSrc);
            pass.Bind("ArcIn", arcSrc);
            pass.DispatchThreads(cfg.CellCount, 1, 1);
        });

        seq.AddDispatch(ArcBudgetFinishPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "ArcBudgetFinishCS");
            pass.BindByName(sc::ArcBudgetFinishCS::Bindings);
            pass.StaticParams(ArcBudgetFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount) });
            pass.DispatchThreads(k_ReduceThreads, 1, 1);
        });

        // Forearc subduction crust sink weighted by (v_sub - 12 km/My), balancing r * V_arc per step
        seq.AddDispatch(ForearcSinkPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "ForearcSinkCS");
            pass.BindByName(sc::ForearcSinkCS::Bindings);
            pass.Bind("OceanStateIn", oceanSrc);
            pass.Bind("ArcIn", arcSrc);
            pass.DispatchThreads(cfg.CellCount, 1, 1);
        });

        seq.AddDispatch(ForearcSinkFinishPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "ForearcSinkFinishCS");
            pass.BindByName(sc::ForearcSinkFinishCS::Bindings);
            pass.StaticParams(ForearcSinkFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount) });
            pass.DispatchThreads(k_ReduceThreads, 1, 1);
        });

        // The markers read this too, so it runs even without wear.
        seq.AddDispatch(WearStepPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", "WearStepCS");
            pass.BindByName(sc::WearStepCS::Bindings);
            pass.Bind("OceanStateIn", OceanStateScratchKey);
            pass.BindFrameStart("RockFamilyIn", RockFamilyKey);
            pass.BindFrameStart("FlexureOffsetIn", FlexureOffsetKey);
            pass.DispatchThreads(cfg.CellCount, 1, 1);
        });

        if (cfg.Denude)
        {
            seq.AddDispatch(DenudeSinkPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "DenudeSinkCS");
                pass.BindByName(sc::DenudeSinkCS::Bindings);
                pass.Bind("OceanStateIn", OceanStateScratchKey);
                pass.BindFrameStart("FlexureOffsetIn", FlexureOffsetKey);
                pass.DispatchThreads(cfg.CellCount, 1, 1);
            });

            seq.AddDispatch(DenudeSinkFinishPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "DenudeSinkFinishCS");
                pass.BindByName(sc::DenudeSinkFinishCS::Bindings);
                pass.StaticParams(DenudeSinkFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount) });
                pass.DispatchThreads(k_ReduceThreads, 1, 1);
            });

            seq.AddDispatch(DenudeDepositPassKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "DenudeDepositCS");
                pass.BindByName(sc::DenudeDepositCS::Bindings);
                pass.Bind("OceanStateIn", OceanStateScratchKey);
                pass.BindFrameStart("FlexureOffsetIn", FlexureOffsetKey);
                pass.DispatchThreads(cfg.CellCount, 1, 1);
            });
        }
    }
}
