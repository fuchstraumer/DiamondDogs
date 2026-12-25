#include "ErosionGraph.hpp"
#include "ErosionFft.hpp"
#include "ErosionLedger.hpp"
#include "Declarations.hpp"
#include "ErosionTypes.hpp"
#include "GraphBuilder.hpp"
#include "Iteration.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "ResourceFlags.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibrary.host.hpp"
#include "geo/Strata.hpp"
#include <cassert>
#include <cmath>
#include <cstdint>
#include <format>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace
{
    namespace ep = planet_erosion_shaders::ErosionPatch;

    constexpr loom::RunPolicy k_Trigger = loom::RunPolicy::OnTrigger;
    constexpr loom::QueueAffinity k_Queue = loom::QueueAffinity::Graphics;
    // The highest point of the start noise of a tile, in standard deviations. The program measures it when the noise is not that of the world.
    constexpr float k_NoisePeakSigmas = 3.9f;

    // 1 / the spread of white noise in [-1, 1] after the blur of ErosionPerturbNoise*CS.
    [[nodiscard]] float BlurredNoiseInvStd(double sigma_px, int32_t radius_px) noexcept;

    // Tracks a persistent imported buffer (Home) paired with a frame-lifetime scratch buffer (Scratch).
    // Each pass reads the current buffer (using BindFrameStart before the first write of the frame)
    // and writes the opposite buffer, flipping parity automatically so layers do not hardcode A vs B.
    struct FieldPair
    {
        loom::ResourceKey<loom::Buffer> Home;
        loom::ResourceKey<loom::Buffer> Scratch;
        bool InScratch{ false };
        bool WrittenThisStep{ false };

        [[nodiscard]] loom::ResourceKey<loom::Buffer> Current() const noexcept
        {
            return InScratch ? Scratch : Home;
        }

        [[nodiscard]] loom::ResourceKey<loom::Buffer> Next() const noexcept
        {
            return InScratch ? Home : Scratch;
        }

        void BindRead(loom::DispatchBuilder& pass, std::string_view slot) const
        {
            if (!WrittenThisStep && !InScratch)
            {
                pass.BindFrameStart(slot, Home);
            }
            else
            {
                pass.Bind(slot, Current());
            }
        }

        [[nodiscard]] loom::ResourceKey<loom::Buffer> Advance() noexcept
        {
            const loom::ResourceKey<loom::Buffer> dst = Next();
            InScratch = !InScratch;
            WrittenThisStep = true;
            return dst;
        }

        // For an AddIterated pass index where each iteration alternates buffers starting from base_in_scratch.
        [[nodiscard]] loom::ResourceKey<loom::Buffer> IterRead(bool base_in_scratch, uint32_t index) const noexcept
        {
            const bool srcInScratch = base_in_scratch ^ ((index & 1u) != 0u);
            return srcInScratch ? Scratch : Home;
        }

        [[nodiscard]] loom::ResourceKey<loom::Buffer> IterWrite(bool base_in_scratch, uint32_t index) const noexcept
        {
            const bool dstInScratch = !(base_in_scratch ^ ((index & 1u) != 0u));
            return dstInScratch ? Scratch : Home;
        }

        void BindIterRead(loom::DispatchBuilder& pass, std::string_view slot, bool base_in_scratch, bool base_written, uint32_t index) const
        {
            const bool srcInScratch = base_in_scratch ^ ((index & 1u) != 0u);

            if (index == 0u && !base_written && !srcInScratch)
            {
                pass.BindFrameStart(slot, Home);
            }
            else
            {
                pass.Bind(slot, srcInScratch ? Scratch : Home);
            }
        }

        void AdvanceCount(uint32_t count) noexcept
        {
            if (count > 0u)
            {
                if ((count & 1u) != 0u)
                {
                    InScratch = !InScratch;
                }

                WrittenThisStep = true;
            }
        }
    };

    struct LayerState
    {
        FieldPair Bedrock;
        FieldPair Sediment;
        FieldPair Ice;
        FieldPair Water;
        FieldPair DrainArea;
        FieldPair IceFlux;
        FieldPair SedFlux;
        loom::PingPong<loom::Buffer> StreamRing;
    };

    struct LayerContext
    {
        loom::GraphBuilder& Graph;
        loom::SequenceBuilder& Seq;
        const planet::erosion::GraphConfig& Cfg;
        LayerState& State;

        [[nodiscard]] loom::PassKey Key(std::string_view name) const
        {
            return loom::PassKey::FromName(Graph, name);
        }
    };

    template<typename BindFn>
    void AddErosionDispatch(LayerContext& ctx,
                            std::string_view pass_name,
                            std::string_view entry_point,
                            std::span<const std::string_view> bindings,
                            uint32_t threads_x,
                            uint32_t threads_y,
                            BindFn&& bind_extra)
    {
        ctx.Seq.AddDispatch(ctx.Key(pass_name), k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ErosionPatch", entry_point);
            pass.BindByName(bindings);
            bind_extra(pass);
            pass.DispatchThreads(threads_x, threads_y, 1);
        });
    }

    constexpr uint32_t k_AuditTile = 16u;

    [[nodiscard]] uint32_t AuditGroupCount(const planet::erosion::GraphConfig& cfg)
    {
        const uint32_t groupsX = (static_cast<uint32_t>(cfg.Width) + k_AuditTile - 1u) / k_AuditTile;
        const uint32_t groupsY = (static_cast<uint32_t>(cfg.Height) + k_AuditTile - 1u) / k_AuditTile;
        return groupsX * groupsY;
    }

    // --audit: compares the current terrain state with the snapshot of the last audit and writes one partial row per
    // thread group into the slot of this pass. Add it after every pass that changes bedrock, sediment or ice.
    void AddAuditPass(LayerContext& ctx, planet::erosion::AuditSlot slot)
    {
        using namespace planet::erosion;

        if (!ctx.Cfg.EnableAudit)
        {
            return;
        }

        const uint32_t w = static_cast<uint32_t>(ctx.Cfg.Width);
        const uint32_t h = static_cast<uint32_t>(ctx.Cfg.Height);
        const uint32_t groupsX = (w + k_AuditTile - 1u) / k_AuditTile;
        const ep::ErosionAuditCS::Params<planet_erosion_shaders::CookProfile::Spirv> params
        {
            static_cast<uint32_t>(slot),
            groupsX,
            AuditGroupCount(ctx.Cfg),
        };
        const std::string passName = std::format("Erosion.Audit.{}", AuditSlotName(slot));

        ctx.Seq.AddDispatch(ctx.Key(passName), k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ErosionPatch", "ErosionAuditCS");
            pass.BindByName(ep::ErosionAuditCS::Bindings);

            // OceanUpdate writes OceanBase after Uplift. The passes before it read the frame-start value; so must
            // their audits, or the read closes a cycle.
            if (slot == AuditSlot::Amplify || slot == AuditSlot::Uplift)
            {
                pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
            }

            // StepAdvance writes StepState later in the same frame as the amplify pre-pass.
            if (slot == AuditSlot::Amplify)
            {
                pass.BindFrameStart("StepStateIn", Keys::StepState);
            }

            ctx.State.Bedrock.BindRead(pass, "BedrockSrcIn");
            ctx.State.Sediment.BindRead(pass, "SedimentSrcIn");
            ctx.State.Ice.BindRead(pass, "IceSrcIn");
            pass.StaticParams(params);
            pass.DispatchThreads(w, h, 1u);
        });
    }

    // --audit: sums the partials of slots [slot_first, slot_first + slot_count) into the ledger row of this step.
    void AddAuditReduce(LayerContext& ctx, uint32_t slot_first, uint32_t slot_count, std::string_view tag)
    {
        using namespace planet::erosion;

        if (!ctx.Cfg.EnableAudit)
        {
            return;
        }

        const ep::ErosionAuditReduceCS::Params<planet_erosion_shaders::CookProfile::Spirv> params
        {
            slot_first,
            AuditGroupCount(ctx.Cfg),
            AuditActiveMask(ctx.Cfg),
            static_cast<uint32_t>(ctx.Cfg.AuditRows),
        };
        const std::string passName = std::format("Erosion.Audit.Reduce{}", tag);

        ctx.Seq.AddDispatch(ctx.Key(passName), k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ErosionPatch", "ErosionAuditReduceCS");
            pass.BindByName(ep::ErosionAuditReduceCS::Bindings);

            if (slot_first == static_cast<uint32_t>(AuditSlot::Amplify))
            {
                pass.BindFrameStart("StepStateIn", Keys::StepState);
            }
            pass.StaticParams(params);
            pass.DispatchThreads(slot_count * k_AuditFieldCount * 256u, 1u, 1u);
        });
    }

    void AddAmplifyLayer(LayerContext& ctx)
    {
        using namespace planet::erosion;
        const GraphConfig& cfg = ctx.Cfg;
        const uint32_t w = static_cast<uint32_t>(cfg.Width);
        const uint32_t h = static_cast<uint32_t>(cfg.Height);

        loom::PassGroupScope ampScope = ctx.Seq.OpenGroup(Keys::AmplifyGroup);

        AddErosionDispatch(ctx, "Erosion.PrePass.AmpFolds", "ErosionAmpFoldsCS", ep::ErosionAmpFoldsCS::Bindings, w, h,
            [&](loom::DispatchBuilder& pass)
            {
                pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
                pass.BindFrameStart("StepStateIn", Keys::StepState);
                pass.Bind("ScalarDstRW", Keys::AmpRaw, loom::AccessModifier::WriteOnly);
            });

        // The local zero-mean blur is a high-pass near 25 km: it runs on the fold field only, and the broad plains
        // swells are added after it.
        AddErosionDispatch(ctx, "Erosion.PrePass.AmpBlurHUplift", "ErosionAmpBlurHCS", ep::ErosionAmpBlurHCS::Bindings, w, h,
            [&](loom::DispatchBuilder& pass)
            {
                pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
                pass.BindFrameStart("StepStateIn", Keys::StepState);
                pass.Bind("ScalarSrcIn", Keys::AmpRaw);
                pass.Bind("ScalarDstRW", Keys::AmpBlurA, loom::AccessModifier::WriteOnly);
                pass.Bind("SedimentDstRW", Keys::AmpMaskA, loom::AccessModifier::WriteOnly);
            });

        AddErosionDispatch(ctx, "Erosion.PrePass.AmpBlurVUplift", "ErosionAmpBlurVUpliftCS", ep::ErosionAmpBlurVUpliftCS::Bindings, w, h,
            [&](loom::DispatchBuilder& pass)
            {
                pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
                pass.BindFrameStart("StepStateIn", Keys::StepState);
                pass.Bind("ScalarSrcIn", Keys::AmpBlurA);
                pass.Bind("SedimentSrcIn", Keys::AmpMaskA);
                pass.Bind("BedrockSrcIn", Keys::AmpRaw);
                pass.Bind("ScalarDstRW", Keys::AmpDelta, loom::AccessModifier::WriteOnly);
            });

        AddErosionDispatch(ctx, "Erosion.PrePass.AmpPlains", "ErosionAmpPlainsCS", ep::ErosionAmpPlainsCS::Bindings, w, h,
            [&](loom::DispatchBuilder& pass)
            {
                pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
                pass.BindFrameStart("StepStateIn", Keys::StepState);
                pass.Bind("ScalarSrcIn", Keys::AmpDelta);
                pass.BindFrameStart("BedrockSrcIn", Keys::BedrockH);
                pass.Bind("ScalarDstRW", Keys::AmpBlurA, loom::AccessModifier::WriteOnly);
            });

        const uint32_t ampGroupsX = (w + k_AuditTile - 1u) / k_AuditTile;
        const uint32_t ampGroupCount = AuditGroupCount(cfg);
        const ep::ErosionAmpUpliftMeanTileCS::Params<planet_erosion_shaders::CookProfile::Spirv> ampMeanParams{ ampGroupsX };
        ctx.Seq.AddDispatch(ctx.Key("Erosion.PrePass.AmpUpliftMeanTile"), k_Trigger, k_Queue,
            [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ErosionPatch", "ErosionAmpUpliftMeanTileCS");
                pass.BindByName(ep::ErosionAmpUpliftMeanTileCS::Bindings);
                pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
                pass.BindFrameStart("StepStateIn", Keys::StepState);
                pass.Bind("ScalarSrcIn", Keys::AmpBlurA);
                pass.Bind("ScalarDstRW", Keys::AmpMaskA, loom::AccessModifier::WriteOnly);
                pass.StaticParams(ampMeanParams);
                pass.DispatchThreads(w, h, 1u);
            });

        const ep::ErosionAmpUpliftApplyCS::Params<planet_erosion_shaders::CookProfile::Spirv> ampApplyParams{ ampGroupCount };
        ctx.Seq.AddDispatch(ctx.Key("Erosion.PrePass.AmpUpliftApply"), k_Trigger, k_Queue,
            [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ErosionPatch", "ErosionAmpUpliftApplyCS");
                pass.BindByName(ep::ErosionAmpUpliftApplyCS::Bindings);
                pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
                pass.BindFrameStart("StepStateIn", Keys::StepState);
                pass.Bind("BedrockSrcIn", Keys::AmpBlurA);
                pass.Bind("ScalarSrcIn", Keys::AmpMaskA);
                pass.StaticParams(ampApplyParams);
                pass.DispatchThreads(w, h, 1u);
            });

        AddAuditPass(ctx, AuditSlot::Amplify);
        AddAuditReduce(ctx, static_cast<uint32_t>(AuditSlot::Amplify), 1u, "Amplify");
    }

    // 0. Step counter, 1. Uplift, 2. Strata
    void AddTectonicLayer(LayerContext& ctx)
    {
        using namespace planet::erosion;
        const uint32_t w = static_cast<uint32_t>(ctx.Cfg.Width);
        const uint32_t h = static_cast<uint32_t>(ctx.Cfg.Height);

        AddErosionDispatch(ctx, "Erosion.Pass.StepAdvance", "ErosionStepAdvanceCS", ep::ErosionStepAdvanceCS::Bindings, 1u, 1u,
            [](loom::DispatchBuilder&) {});

        AddErosionDispatch(ctx, "Erosion.Pass.Uplift", "ErosionUpliftCS", ep::ErosionUpliftCS::Bindings, w, h,
            [&](loom::DispatchBuilder& pass)
            {
                pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
                pass.BindFrameStart("WearHIn", Keys::WearH);
                ctx.State.Bedrock.BindRead(pass, "BedrockSrcIn");
                ctx.State.Sediment.BindRead(pass, "SedimentSrcIn");
                ctx.State.Ice.BindRead(pass, "IceHIn");
                pass.Bind("BedrockDstRW", ctx.State.Bedrock.Advance(), loom::AccessModifier::WriteOnly);
                pass.Bind("SedimentDstRW", ctx.State.Sediment.Advance(), loom::AccessModifier::WriteOnly);
            });

        AddAuditPass(ctx, AuditSlot::Uplift);

        AddErosionDispatch(ctx, "Erosion.Pass.Strata", "ErosionStrataCS", ep::ErosionStrataCS::Bindings, w, h,
            [&](loom::DispatchBuilder& pass)
            {
                pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
                // The rivers of this step wear the rock after this pass.
                pass.BindFrameStart("WearHIn", Keys::WearH);
                pass.Bind("BedrockHIn", ctx.State.Bedrock.Current());
                ctx.State.Ice.BindRead(pass, "IceHIn");
            });
    }

    // 3. Planchon-Darboux depression fill, 3b. Ocean update, 4. D8 Receiver, 5. Drainage area
    void AddHydrologyLayer(LayerContext& ctx)
    {
        using namespace planet::erosion;
        const GraphConfig& cfg = ctx.Cfg;
        const uint32_t w = static_cast<uint32_t>(cfg.Width);
        const uint32_t h = static_cast<uint32_t>(cfg.Height);
        const uint32_t tileRows = static_cast<uint32_t>((cfg.Height + 3) / 4);

        const bool waterBaseScratch = ctx.State.Water.InScratch;
        const bool waterBaseWritten = ctx.State.Water.WrittenThisStep;
        ctx.Seq.AddIterated(ctx.Key("Erosion.Pass.Fill"), static_cast<uint32_t>(cfg.FillPasses), k_Trigger, k_Queue,
            [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
            {
                if (it.Index == 0u)
                {
                    pass.Shader("ErosionPatch", "ErosionFillTileWarmCS");
                    pass.BindByName(ep::ErosionFillTileWarmCS::Bindings);
                }
                else
                {
                    pass.Shader("ErosionPatch", "ErosionFillTileCS");
                    pass.BindByName(ep::ErosionFillTileCS::Bindings);
                }

                pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
                ctx.State.Water.BindIterRead(pass, "ScalarSrcIn", waterBaseScratch, waterBaseWritten, it.Index);
                pass.Bind("ScalarDstRW", ctx.State.Water.IterWrite(waterBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(w, tileRows, 1u);
            });
        ctx.State.Water.AdvanceCount(static_cast<uint32_t>(cfg.FillPasses));

        AddErosionDispatch(ctx, "Erosion.Pass.OceanUpdate", "ErosionOceanUpdateCS", ep::ErosionOceanUpdateCS::Bindings, w, h,
            [](loom::DispatchBuilder&) {});

        AddErosionDispatch(ctx, "Erosion.Pass.Receiver", "ErosionReceiverCS", ep::ErosionReceiverCS::Bindings, w, h,
            [](loom::DispatchBuilder&) {});

        const bool areaBaseScratch = ctx.State.DrainArea.InScratch;
        const bool areaBaseWritten = ctx.State.DrainArea.WrittenThisStep;
        ctx.Seq.AddIterated(ctx.Key("Erosion.Pass.AreaJacobi"), static_cast<uint32_t>(cfg.AreaPasses), k_Trigger, k_Queue,
            [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
            {
                pass.Shader("ErosionPatch", "ErosionAreaJacobiTileCS");
                pass.BindByName(ep::ErosionAreaJacobiTileCS::Bindings);
                ctx.State.DrainArea.BindIterRead(pass, "ScalarSrcIn", areaBaseScratch, areaBaseWritten, it.Index);
                pass.Bind("ScalarDstRW", ctx.State.DrainArea.IterWrite(areaBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(w, tileRows, 1u);
            });
        ctx.State.DrainArea.AdvanceCount(static_cast<uint32_t>(cfg.AreaPasses));

        if (cfg.GlacialPasses > 0)
        {
            // Steady ice flux: the surface mass balance summed down the same MFD graph, clamped at zero.
            AddErosionDispatch(ctx, "Erosion.Pass.IceReceiver", "ErosionIceReceiverCS", ep::ErosionIceReceiverCS::Bindings, w, h,
                [&](loom::DispatchBuilder& pass)
                {
                    pass.Bind("ReceiverRW", Keys::IceReceiver, loom::AccessModifier::WriteOnly);
                    pass.Bind("MfdWeightsRW", Keys::IceMfdWeights, loom::AccessModifier::WriteOnly);
                });

            const bool fluxBaseScratch = ctx.State.IceFlux.InScratch;
            const bool fluxBaseWritten = ctx.State.IceFlux.WrittenThisStep;
            ctx.Seq.AddIterated(ctx.Key("Erosion.Pass.IceFlux"), static_cast<uint32_t>(cfg.AreaPasses), k_Trigger, k_Queue,
                [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
                {
                    pass.Shader("ErosionPatch", "ErosionIceFluxJacobiTileCS");
                    pass.BindByName(ep::ErosionIceFluxJacobiTileCS::Bindings);
                    pass.Bind("MfdWeightsIn", Keys::IceMfdWeights);
                    ctx.State.IceFlux.BindIterRead(pass, "ScalarSrcIn", fluxBaseScratch, fluxBaseWritten, it.Index);
                    pass.Bind("ScalarDstRW", ctx.State.IceFlux.IterWrite(fluxBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(w, tileRows, 1u);
                });
            ctx.State.IceFlux.AdvanceCount(static_cast<uint32_t>(cfg.AreaPasses));
        }
    }

    // 6. Implicit Braun-Willett stream power: Loom PingPong ring for StreamH + apply into Bedrock/Sediment
    void AddFluvialLayer(LayerContext& ctx)
    {
        using namespace planet::erosion;
        const GraphConfig& cfg = ctx.Cfg;
        const uint32_t w = static_cast<uint32_t>(cfg.Width);
        const uint32_t h = static_cast<uint32_t>(cfg.Height);
        const uint32_t tileRows = static_cast<uint32_t>((cfg.Height + 3) / 4);

        const loom::ResourceKey<loom::Buffer> sedSrc = ctx.State.Sediment.Current();
        ctx.Seq.AddIterated(ctx.Key("Erosion.Pass.StreamSolve"), static_cast<uint32_t>(cfg.StreamPasses), k_Trigger, k_Queue,
            [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
            {
                pass.Shader("ErosionPatch", "ErosionStreamPowerTileCS");
                pass.BindByName(ep::ErosionStreamPowerTileCS::Bindings);
                pass.Bind("SedimentSrcIn", sedSrc);
                pass.Bind("ScalarSrcIn", (it.Index == 0u) ? Keys::TotalH : ctx.State.StreamRing.Read(it));
                pass.Bind("ScalarDstRW", ctx.State.StreamRing.Write(it), loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(w, tileRows, 1u);
            });

        AddErosionDispatch(ctx, "Erosion.Pass.StreamApply", "ErosionStreamPowerApplyCS", ep::ErosionStreamPowerApplyCS::Bindings, w, h,
            [&](loom::DispatchBuilder& pass)
            {
                ctx.State.Bedrock.BindRead(pass, "BedrockSrcIn");
                ctx.State.Sediment.BindRead(pass, "SedimentSrcIn");
                ctx.State.Ice.BindRead(pass, "IceHIn");
                pass.Bind("ScalarSrcIn", ctx.State.StreamRing.Last());
                pass.Bind("BedrockDstRW", ctx.State.Bedrock.Advance(), loom::AccessModifier::WriteOnly);
                pass.Bind("SedimentDstRW", ctx.State.Sediment.Advance(), loom::AccessModifier::WriteOnly);
                pass.Bind("FluvialCutRW", Keys::FluvialCut, loom::AccessModifier::WriteOnly);
            });

        AddAuditPass(ctx, AuditSlot::Fluvial);
    }

    // 7. Hillslope diffusion + 8. Two-material talus (independently toggleable)
    void AddHillslopeLayer(LayerContext& ctx)
    {
        using namespace planet::erosion;
        const GraphConfig& cfg = ctx.Cfg;
        const uint32_t w = static_cast<uint32_t>(cfg.Width);
        const uint32_t h = static_cast<uint32_t>(cfg.Height);

        if (cfg.EnableDiffuse && cfg.DiffuseSubsteps > 0)
        {
            const bool bedBaseScratch = ctx.State.Bedrock.InScratch;
            const bool bedBaseWritten = ctx.State.Bedrock.WrittenThisStep;
            const bool sedBaseScratch = ctx.State.Sediment.InScratch;
            const bool sedBaseWritten = ctx.State.Sediment.WrittenThisStep;

            ctx.Seq.AddIterated(ctx.Key("Erosion.Pass.Diffuse"), static_cast<uint32_t>(cfg.DiffuseSubsteps), k_Trigger, k_Queue,
                [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
                {
                    const ep::ErosionDiffuseCS::Params<planet_erosion_shaders::CookProfile::Spirv> params{ it.Index };
                    pass.Shader("ErosionPatch", "ErosionDiffuseCS");
                    pass.BindByName(ep::ErosionDiffuseCS::Bindings);
                    pass.StaticParams(params);
                    ctx.State.Bedrock.BindIterRead(pass, "BedrockSrcIn", bedBaseScratch, bedBaseWritten, it.Index);
                    ctx.State.Sediment.BindIterRead(pass, "SedimentSrcIn", sedBaseScratch, sedBaseWritten, it.Index);
                    ctx.State.Ice.BindRead(pass, "IceHIn");
                    pass.Bind("BedrockDstRW", ctx.State.Bedrock.IterWrite(bedBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                    pass.Bind("SedimentDstRW", ctx.State.Sediment.IterWrite(sedBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(w, h, 1u);
                });
            ctx.State.Bedrock.AdvanceCount(static_cast<uint32_t>(cfg.DiffuseSubsteps));
            ctx.State.Sediment.AdvanceCount(static_cast<uint32_t>(cfg.DiffuseSubsteps));
            AddAuditPass(ctx, AuditSlot::Diffuse);
        }

        if (cfg.EnableTalus && cfg.TalusPasses > 0)
        {
            const bool bedBaseScratch = ctx.State.Bedrock.InScratch;
            const bool bedBaseWritten = ctx.State.Bedrock.WrittenThisStep;
            const bool sedBaseScratch = ctx.State.Sediment.InScratch;
            const bool sedBaseWritten = ctx.State.Sediment.WrittenThisStep;

            ctx.Seq.AddIterated(ctx.Key("Erosion.Pass.Talus"), static_cast<uint32_t>(cfg.TalusPasses), k_Trigger, k_Queue,
                [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
                {
                    pass.Shader("ErosionPatch", "ErosionTalusCS");
                    pass.BindByName(ep::ErosionTalusCS::Bindings);
                    ctx.State.Bedrock.BindIterRead(pass, "BedrockSrcIn", bedBaseScratch, bedBaseWritten, it.Index);
                    ctx.State.Sediment.BindIterRead(pass, "SedimentSrcIn", sedBaseScratch, sedBaseWritten, it.Index);
                    ctx.State.Ice.BindRead(pass, "IceHIn");
                    pass.Bind("BedrockDstRW", ctx.State.Bedrock.IterWrite(bedBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                    pass.Bind("SedimentDstRW", ctx.State.Sediment.IterWrite(sedBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(w, h, 1u);
                });
            ctx.State.Bedrock.AdvanceCount(static_cast<uint32_t>(cfg.TalusPasses));
            ctx.State.Sediment.AdvanceCount(static_cast<uint32_t>(cfg.TalusPasses));
            AddAuditPass(ctx, AuditSlot::Talus);
        }
    }

    // 8b. Lateral channel erosion
    void AddLateralLayer(LayerContext& ctx)
    {
        if (ctx.Cfg.LateralPasses <= 0)
        {
            return;
        }

        const uint32_t w = static_cast<uint32_t>(ctx.Cfg.Width);
        const uint32_t h = static_cast<uint32_t>(ctx.Cfg.Height);
        const bool bedBaseScratch = ctx.State.Bedrock.InScratch;
        const bool bedBaseWritten = ctx.State.Bedrock.WrittenThisStep;
        const bool sedBaseScratch = ctx.State.Sediment.InScratch;
        const bool sedBaseWritten = ctx.State.Sediment.WrittenThisStep;

        ctx.Seq.AddIterated(ctx.Key("Erosion.Pass.Lateral"), static_cast<uint32_t>(ctx.Cfg.LateralPasses), k_Trigger, k_Queue,
            [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
            {
                pass.Shader("ErosionPatch", "ErosionLateralCS");
                pass.BindByName(ep::ErosionLateralCS::Bindings);
                ctx.State.Bedrock.BindIterRead(pass, "BedrockSrcIn", bedBaseScratch, bedBaseWritten, it.Index);
                ctx.State.Sediment.BindIterRead(pass, "SedimentSrcIn", sedBaseScratch, sedBaseWritten, it.Index);
                ctx.State.Ice.BindRead(pass, "IceHIn");
                pass.Bind("BedrockDstRW", ctx.State.Bedrock.IterWrite(bedBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                pass.Bind("SedimentDstRW", ctx.State.Sediment.IterWrite(sedBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(w, h, 1u);
            });
        ctx.State.Bedrock.AdvanceCount(static_cast<uint32_t>(ctx.Cfg.LateralPasses));
        ctx.State.Sediment.AdvanceCount(static_cast<uint32_t>(ctx.Cfg.LateralPasses));
        AddAuditPass(ctx, planet::erosion::AuditSlot::Lateral);
    }

    // 8c. S1 sediment transport (Yuan et al. 2019): Qs gathered down the MFD graph from the step's fluvial cut and
    // lateral bank loss, then deposited as D a = (Qs_in + E a) G a / (Q + G a).
    void AddTransportLayer(LayerContext& ctx)
    {
        using namespace planet::erosion;
        const GraphConfig& cfg = ctx.Cfg;

        if (!cfg.EnableTransport)
        {
            return;
        }

        const uint32_t w = static_cast<uint32_t>(cfg.Width);
        const uint32_t h = static_cast<uint32_t>(cfg.Height);
        const uint32_t tileRows = static_cast<uint32_t>((cfg.Height + 3) / 4);
        const loom::ResourceKey<loom::Buffer> drainArea = ctx.State.DrainArea.Current();
        const bool fluxBaseScratch = ctx.State.SedFlux.InScratch;
        const bool fluxBaseWritten = ctx.State.SedFlux.WrittenThisStep;

        const auto bindGather = [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
        {
            pass.Shader("ErosionPatch", "ErosionSedFluxJacobiTileCS");
            pass.BindByName(ep::ErosionSedFluxJacobiTileCS::Bindings);
            pass.Bind("DrainAreaIn", drainArea);
            pass.Bind("WaterHIn", ctx.State.Water.Current());
            ctx.State.SedFlux.BindIterRead(pass, "ScalarSrcIn", fluxBaseScratch, fluxBaseWritten, it.Index);
            pass.Bind("ScalarDstRW", ctx.State.SedFlux.IterWrite(fluxBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(w, tileRows, 1u);
        };
        ctx.Seq.AddIterated(ctx.Key("Erosion.Pass.SedFlux"), static_cast<uint32_t>(cfg.AreaPasses), k_Trigger, k_Queue, bindGather);
        ctx.State.SedFlux.AdvanceCount(static_cast<uint32_t>(cfg.AreaPasses));

        AddErosionDispatch(ctx, "Erosion.Pass.SedDeposit", "ErosionSedDepositCS", ep::ErosionSedDepositCS::Bindings, w, h,
            [&](loom::DispatchBuilder& pass)
            {
                ctx.State.Bedrock.BindRead(pass, "BedrockSrcIn");
                ctx.State.Sediment.BindRead(pass, "SedimentSrcIn");
                ctx.State.Ice.BindRead(pass, "IceHIn");
                pass.Bind("SedFluxIn", ctx.State.SedFlux.Current());
                pass.Bind("DrainAreaIn", drainArea);
                pass.Bind("WaterHIn", ctx.State.Water.Current());
                pass.Bind("BedrockDstRW", ctx.State.Bedrock.Advance(), loom::AccessModifier::WriteOnly);
                pass.Bind("SedimentDstRW", ctx.State.Sediment.Advance(), loom::AccessModifier::WriteOnly);
            });

        AddAuditPass(ctx, AuditSlot::Transport);
    }

    // 9. Wind-driven coastal wave erosion & longshore drift
    void AddCoastalLayer(LayerContext& ctx)
    {
        if (ctx.Cfg.CoastalPasses <= 0)
        {
            return;
        }

        const uint32_t w = static_cast<uint32_t>(ctx.Cfg.Width);
        const uint32_t h = static_cast<uint32_t>(ctx.Cfg.Height);
        const bool bedBaseScratch = ctx.State.Bedrock.InScratch;
        const bool bedBaseWritten = ctx.State.Bedrock.WrittenThisStep;
        const bool sedBaseScratch = ctx.State.Sediment.InScratch;
        const bool sedBaseWritten = ctx.State.Sediment.WrittenThisStep;

        ctx.Seq.AddIterated(ctx.Key("Erosion.Pass.Coastal"), static_cast<uint32_t>(ctx.Cfg.CoastalPasses), k_Trigger, k_Queue,
            [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
            {
                pass.Shader("ErosionPatch", "ErosionCoastalCS");
                pass.BindByName(ep::ErosionCoastalCS::Bindings);
                ctx.State.Bedrock.BindIterRead(pass, "BedrockSrcIn", bedBaseScratch, bedBaseWritten, it.Index);
                ctx.State.Sediment.BindIterRead(pass, "SedimentSrcIn", sedBaseScratch, sedBaseWritten, it.Index);
                ctx.State.Ice.BindRead(pass, "IceHIn");
                pass.Bind("BedrockDstRW", ctx.State.Bedrock.IterWrite(bedBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                pass.Bind("SedimentDstRW", ctx.State.Sediment.IterWrite(sedBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(w, h, 1u);
            });
        ctx.State.Bedrock.AdvanceCount(static_cast<uint32_t>(ctx.Cfg.CoastalPasses));
        ctx.State.Sediment.AdvanceCount(static_cast<uint32_t>(ctx.Cfg.CoastalPasses));
        AddAuditPass(ctx, planet::erosion::AuditSlot::Coastal);
    }

    // 10. Shallow-ice glacial accumulation, flow, abrasion, and terminus till
    void AddGlacialLayer(LayerContext& ctx)
    {
        if (ctx.Cfg.GlacialPasses <= 0)
        {
            return;
        }

        const uint32_t w = static_cast<uint32_t>(ctx.Cfg.Width);
        const uint32_t h = static_cast<uint32_t>(ctx.Cfg.Height);
        const bool bedBaseScratch = ctx.State.Bedrock.InScratch;
        const bool bedBaseWritten = ctx.State.Bedrock.WrittenThisStep;
        const bool sedBaseScratch = ctx.State.Sediment.InScratch;
        const bool sedBaseWritten = ctx.State.Sediment.WrittenThisStep;
        const bool iceBaseScratch = ctx.State.Ice.InScratch;
        const bool iceBaseWritten = ctx.State.Ice.WrittenThisStep;

        ctx.Seq.AddIterated(ctx.Key("Erosion.Pass.Glacial"), static_cast<uint32_t>(ctx.Cfg.GlacialPasses), k_Trigger, k_Queue,
            [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
            {
                pass.Shader("ErosionPatch", "ErosionGlacialCS");
                pass.BindByName(ep::ErosionGlacialCS::Bindings);
                ctx.State.Bedrock.BindIterRead(pass, "BedrockSrcIn", bedBaseScratch, bedBaseWritten, it.Index);
                ctx.State.Sediment.BindIterRead(pass, "SedimentSrcIn", sedBaseScratch, sedBaseWritten, it.Index);
                ctx.State.Ice.BindIterRead(pass, "IceSrcIn", iceBaseScratch, iceBaseWritten, it.Index);
                pass.Bind("IceFluxIn", ctx.State.IceFlux.Current());
                pass.Bind("FluvialCutIn", planet::erosion::Keys::FluvialCut);
                pass.Bind("BedrockDstRW", ctx.State.Bedrock.IterWrite(bedBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                pass.Bind("SedimentDstRW", ctx.State.Sediment.IterWrite(sedBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                pass.Bind("IceDstRW", ctx.State.Ice.IterWrite(iceBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(w, h, 1u);
            });
        ctx.State.Bedrock.AdvanceCount(static_cast<uint32_t>(ctx.Cfg.GlacialPasses));
        ctx.State.Sediment.AdvanceCount(static_cast<uint32_t>(ctx.Cfg.GlacialPasses));
        ctx.State.Ice.AdvanceCount(static_cast<uint32_t>(ctx.Cfg.GlacialPasses));
        AddAuditPass(ctx, planet::erosion::AuditSlot::Glacial);
    }

    // The persistent buffer must hold the final state of the step: the next step reads it at frame start, and the
    // host reads it back. An odd count of ping-pong writes (8 talus passes, 2 coastal) ends in scratch, so copy back.
    void SettleHome(LayerContext& ctx, FieldPair& field, std::string_view tag)
    {
        if (!field.InScratch)
        {
            return;
        }

        const uint32_t cells = static_cast<uint32_t>(ctx.Cfg.CellCount);
        const std::string passName = std::format("Erosion.Pass.SettleHome.{}", tag);
        const loom::ResourceKey<loom::Buffer> src = field.Current();

        ctx.Seq.AddDispatch(ctx.Key(passName), k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ErosionPatch", "ErosionCopyScalarCS");
            pass.BindByName(ep::ErosionCopyScalarCS::Bindings);
            pass.Bind("ScalarSrcIn", src);
            pass.Bind("ScalarDstRW", field.Home, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(cells, 1u, 1u);
        });

        field.InScratch = false;
    }

    // Optional Smith & Barstad (2004) linear orographic precipitation (rainshadow) refresh group.
    void AddOrographicLayer(LayerContext& ctx)
    {
        using namespace planet::erosion;
        const GraphConfig& cfg = ctx.Cfg;
        const uint32_t w = static_cast<uint32_t>(cfg.Width);
        const uint32_t h = static_cast<uint32_t>(cfg.Height);
        const uint32_t fftSize = static_cast<uint32_t>(cfg.OroFftSize);

        loom::PassGroupScope scope = ctx.Seq.OpenGroup(Keys::OrographicGroup);

        const ep::ErosionOrographicPackCS::Params<planet_erosion_shaders::CookProfile::Spirv> packParams{ fftSize, cfg.OroPadRefH };
        ctx.Seq.AddDispatch(ctx.Key("Erosion.Oro.Pack"), k_Trigger, k_Queue,
            [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ErosionPatch", "ErosionOrographicPackCS");
                pass.BindByName(ep::ErosionOrographicPackCS::Bindings);
                // The amplify pre-pass may write BedrockH in place earlier this frame; FrameStart would close a cycle.
                ctx.State.Bedrock.BindRead(pass, "BedrockHIn");
                ctx.State.Sediment.BindRead(pass, "SedimentHIn");
                pass.Bind("FftDataRW", Keys::OroFftData, loom::AccessModifier::WriteOnly);
                pass.StaticParams(packParams);
                pass.DispatchThreads(fftSize, fftSize, 1u);
            });

        AddFft2D(ctx.Seq, ctx.Graph, Keys::OroFftData, cfg.OroFftSize, FftDirection::Forward, "Erosion.Oro.FftFwd");

        const ep::ErosionOrographicTransferCS::Params<planet_erosion_shaders::CookProfile::Spirv> transferParams
        {
            fftSize,
            cfg.OroDxEffXM,
            cfg.OroDxEffYM,
            cfg.OroWindMsX,
            cfg.OroWindMsY,
            cfg.OroTauS,
            cfg.OroNm,
            cfg.OroHwM,
            cfg.OroParentM,
        };
        ctx.Seq.AddDispatch(ctx.Key("Erosion.Oro.Transfer"), k_Trigger, k_Queue,
            [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ErosionPatch", "ErosionOrographicTransferCS");
                pass.Bind("FftDataRW", Keys::OroFftData);
                pass.StaticParams(transferParams);
                pass.DispatchThreads(fftSize, fftSize, 1u);
            });

        AddFft2D(ctx.Seq, ctx.Graph, Keys::OroFftData, cfg.OroFftSize, FftDirection::Inverse, "Erosion.Oro.FftInv");

        const ep::ErosionOrographicApplyCS::Params<planet_erosion_shaders::CookProfile::Spirv> applyParams
        {
            fftSize,
            cfg.OroStrength,
            cfg.OroMinPrecip,
        };
        ctx.Seq.AddDispatch(ctx.Key("Erosion.Oro.Apply"), k_Trigger, k_Queue,
            [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ErosionPatch", "ErosionOrographicApplyCS");
                pass.BindByName(ep::ErosionOrographicApplyCS::Bindings);
                pass.Bind("FftDataRW", Keys::OroFftData);
                pass.BindFrameStart("PrecipBaseIn", Keys::PrecipBase);
                pass.Bind("ScalarDstRW", Keys::OroRawP, loom::AccessModifier::WriteOnly);
                pass.StaticParams(applyParams);
                pass.DispatchThreads(w, h, 1u);
            });

        const uint32_t oroGroupsX = (w + k_AuditTile - 1u) / k_AuditTile;
        const uint32_t oroGroupCount = AuditGroupCount(cfg);
        const ep::ErosionOrographicNormTileCS::Params<planet_erosion_shaders::CookProfile::Spirv> normTileParams
        {
            oroGroupsX,
            cfg.OroMinPrecip,
        };
        ctx.Seq.AddDispatch(ctx.Key("Erosion.Oro.NormTile"), k_Trigger, k_Queue,
            [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ErosionPatch", "ErosionOrographicNormTileCS");
                pass.BindByName(ep::ErosionOrographicNormTileCS::Bindings);
                pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
                pass.BindFrameStart("StepStateIn", Keys::StepState);
                pass.BindFrameStart("PrecipBaseIn", Keys::PrecipBase);
                pass.Bind("ScalarSrcIn", Keys::OroRawP);
                pass.Bind("ScalarDstRW", Keys::OroNormTile, loom::AccessModifier::WriteOnly);
                pass.StaticParams(normTileParams);
                pass.DispatchThreads(w, h, 1u);
            });

        const ep::ErosionOrographicNormApplyCS::Params<planet_erosion_shaders::CookProfile::Spirv> normApplyParams
        {
            oroGroupCount,
            cfg.OroMinPrecip,
        };
        ctx.Seq.AddDispatch(ctx.Key("Erosion.Oro.NormApply"), k_Trigger, k_Queue,
            [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ErosionPatch", "ErosionOrographicNormApplyCS");
                pass.BindByName(ep::ErosionOrographicNormApplyCS::Bindings);
                pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
                pass.BindFrameStart("StepStateIn", Keys::StepState);
                pass.BindFrameStart("PrecipBaseIn", Keys::PrecipBase);
                pass.Bind("BedrockSrcIn", Keys::OroRawP);
                pass.Bind("ScalarSrcIn", Keys::OroNormTile);
                pass.Bind("PrecipRW", Keys::Precip, loom::AccessModifier::WriteOnly);
                pass.StaticParams(normApplyParams);
                pass.DispatchThreads(w, h, 1u);
            });
    }
}

namespace planet::erosion
{
    void BuildGraph(loom::GraphBuilder& graph, const GraphConfig& cfg)
    {
        const int64_t cellF1Bytes = static_cast<int64_t>(cfg.CellCount) * static_cast<int64_t>(sizeof(float));
        const int64_t cellF4Bytes = cellF1Bytes * 4;
        const int64_t cellU1Bytes = static_cast<int64_t>(cfg.CellCount) * static_cast<int64_t>(sizeof(uint32_t));
        const int64_t cellU2Bytes = cellU1Bytes * 2;
        const int64_t cellU4Bytes = cellU1Bytes * 4;

        // Imported persistent uniforms, static inputs, and terrain state
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::Uniforms, .ByteSize = static_cast<int64_t>(sizeof(UniformsHost)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::StrataModel, .ByteSize = static_cast<int64_t>(cfg.StrataModelCount) * static_cast<int64_t>(sizeof(geo::StrataGpuModel)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::StrataIndex, .ByteSize = cellU1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::RockStructure, .ByteSize = cellF4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::UpliftRate, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::SedSupply, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::AnchorU, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::LakeWater, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::LakeState, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::LakeRecv, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::LakeLoss, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::BareWater, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::LakeSed, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::LakeFill, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::LakeEpoch, .ByteSize = static_cast<int64_t>(sizeof(uint32_t)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::KMult, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::Precip, .ByteSize = cellF1Bytes });

        if (cfg.EnableOrographic)
        {
            graph.Import(loom::BufferImportDeclaration{ .Key = Keys::PrecipBase, .ByteSize = cellF1Bytes });
        }
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::OceanBase, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::EdgeInflow, .ByteSize = cellU2Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::IceInflow, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::CoarseRefH, .ByteSize = cellF1Bytes });

        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::BedrockH, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::SedimentH, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::IceH, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::WearH, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::RockRise, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::CoverThickness, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::RockDepth, .ByteSize = 4 * cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::RockCracks, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::LavaFlux, .ByteSize = cellF1Bytes * 2 });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::Lava, .ByteSize = cellF4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::SedProvenance, .ByteSize = cellU4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::TransportDist, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::WaterH, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::DrainArea, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::MfdWeights, .ByteSize = cellU2Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::IceFlux, .ByteSize = cellF1Bytes });
        // the next level reads it back
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::IceMfdWeights, .ByteSize = cellU2Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::SedFlux, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::RockLayer, .ByteSize = cellU1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::StepState, .ByteSize = static_cast<int64_t>(2u * sizeof(uint32_t)) });

        if (cfg.EnableAudit)
        {
            const int64_t recordBytes = static_cast<int64_t>(k_AuditFieldCount) * static_cast<int64_t>(sizeof(float));
            graph.Import(loom::BufferImportDeclaration{ .Key = Keys::AuditPrev, .ByteSize = cellF4Bytes });
            graph.Import(loom::BufferImportDeclaration{
                .Key = Keys::AuditPartial,
                .ByteSize = static_cast<int64_t>(k_AuditSlotCount) * static_cast<int64_t>(AuditGroupCount(cfg)) * recordBytes });
            graph.Import(loom::BufferImportDeclaration{
                .Key = Keys::AuditLedger,
                .ByteSize = static_cast<int64_t>(cfg.AuditRows) * static_cast<int64_t>(k_AuditSlotCount) * recordBytes });
        }

        if (cfg.EnableAmplify)
        {
            graph.Import(loom::BufferImportDeclaration{ .Key = Keys::AmpUniforms, .ByteSize = static_cast<int64_t>(sizeof(AmpUniformsHost)) });
            graph.Import(loom::BufferImportDeclaration{ .Key = Keys::AmpBandStrength, .ByteSize = cellF1Bytes });
            graph.Import(loom::BufferImportDeclaration{ .Key = Keys::AmpFoldGrowth, .ByteSize = cellF1Bytes });
            graph.Import(loom::BufferImportDeclaration{ .Key = Keys::AmpBasinFill, .ByteSize = cellF1Bytes });
        }

        const auto declareFrame = [&](loom::ResourceKey<loom::Buffer> key, int64_t bytes)
        {
            graph.Declare(loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Frame,
                .Size = loom::SizeSource::Bytes(bytes),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
        };

        declareFrame(Keys::BedrockB, cellF1Bytes);
        declareFrame(Keys::SedimentB, cellF1Bytes);

        if (cfg.GlacialPasses > 0)
        {
            declareFrame(Keys::IceB, cellF1Bytes);
            declareFrame(Keys::IceFluxB, cellF1Bytes);
            declareFrame(Keys::IceReceiver, cellU1Bytes);
        }

        declareFrame(Keys::WaterB, cellF1Bytes);
        declareFrame(Keys::DrainAreaB, cellF1Bytes);
        declareFrame(Keys::TotalH, cellF1Bytes);
        declareFrame(Keys::Receiver, cellU1Bytes);
        declareFrame(Keys::FluvialCut, cellF1Bytes);
        declareFrame(Keys::LateralCut, cellF1Bytes);

        if (cfg.EnableTransport)
        {
            declareFrame(Keys::SedFluxB, cellF1Bytes);
        }
        declareFrame(Keys::RockProps, cellF4Bytes);

        if (cfg.EnableOrographic)
        {
            const int64_t fftBytes = static_cast<int64_t>(cfg.OroFftSize) * static_cast<int64_t>(cfg.OroFftSize) * static_cast<int64_t>(sizeof(float) * 2);
            const int64_t normTileBytes = static_cast<int64_t>(AuditGroupCount(cfg)) * 2 * static_cast<int64_t>(sizeof(float));
            declareFrame(Keys::OroFftData, fftBytes);
            declareFrame(Keys::OroRawP, cellF1Bytes);
            declareFrame(Keys::OroNormTile, normTileBytes);
        }

        if (cfg.EnableAmplify)
        {
            const int64_t maskBytes = std::max(cellF1Bytes, static_cast<int64_t>(AuditGroupCount(cfg)) * 2 * static_cast<int64_t>(sizeof(float)));
            declareFrame(Keys::AmpRaw, cellF1Bytes);
            declareFrame(Keys::AmpBlurA, cellF1Bytes);
            declareFrame(Keys::AmpMaskA, maskBytes);
            declareFrame(Keys::AmpDelta, cellF1Bytes);
        }

        loom::PingPong<loom::Buffer> streamRing = graph.DeclarePingPong(loom::BufferDeclaration
        {
            .Key = Keys::StreamH,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(cellF1Bytes),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        LayerState state
        {
            .Bedrock = { .Home = Keys::BedrockH, .Scratch = Keys::BedrockB },
            .Sediment = { .Home = Keys::SedimentH, .Scratch = Keys::SedimentB },
            .Ice = { .Home = Keys::IceH, .Scratch = Keys::IceB },
            .Water = { .Home = Keys::WaterH, .Scratch = Keys::WaterB },
            .DrainArea = { .Home = Keys::DrainArea, .Scratch = Keys::DrainAreaB },
            .IceFlux = { .Home = Keys::IceFlux, .Scratch = Keys::IceFluxB },
            .SedFlux = { .Home = Keys::SedFlux, .Scratch = Keys::SedFluxB },
            .StreamRing = std::move(streamRing),
        };

        const auto buildSequence = [&](loom::SequenceBuilder& seq)
        {
            seq.SetBindPrefix("Erosion.");
            LayerContext ctx{ .Graph = graph, .Seq = seq, .Cfg = cfg, .State = state };

            if (cfg.EnableAmplify)
            {
                AddAmplifyLayer(ctx);
            }

            if (cfg.EnableOrographic)
            {
                AddOrographicLayer(ctx);
            }

            loom::PassGroupScope scope = seq.OpenGroup(Keys::StepGroup);
            AddTectonicLayer(ctx);
            AddHydrologyLayer(ctx);

            if (cfg.EnableFluvial)
            {
                AddFluvialLayer(ctx);
            }
            else if (cfg.GlacialPasses > 0)
            {
                const uint32_t cells = static_cast<uint32_t>(cfg.CellCount);
                seq.AddDispatch(ctx.Key("Erosion.Pass.ZeroFluvialCut"), k_Trigger, k_Queue,
                    [cells](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ErosionPatch", "ErosionZeroScalarCS");
                        pass.BindByName(ep::ErosionZeroScalarCS::Bindings);
                        pass.Bind("ScalarDstRW", Keys::FluvialCut, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cells, 1u, 1u);
                    });
            }

            AddHillslopeLayer(ctx);

            // Lateral adds its bank loss to LateralCut each pass; the sediment gather reads it.
            if (cfg.LateralPasses > 0 || cfg.EnableTransport)
            {
                const uint32_t cells = static_cast<uint32_t>(cfg.CellCount);
                seq.AddDispatch(ctx.Key("Erosion.Pass.ZeroLateralCut"), k_Trigger, k_Queue,
                    [cells](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ErosionPatch", "ErosionZeroScalarCS");
                        pass.BindByName(ep::ErosionZeroScalarCS::Bindings);
                        pass.Bind("ScalarDstRW", Keys::LateralCut, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cells, 1u, 1u);
                    });
            }

            AddLateralLayer(ctx);
            AddTransportLayer(ctx);
            AddCoastalLayer(ctx);
            AddGlacialLayer(ctx);
            SettleHome(ctx, state.Bedrock, "Bedrock");
            SettleHome(ctx, state.Sediment, "Sediment");
            SettleHome(ctx, state.Ice, "Ice");
            SettleHome(ctx, state.Water, "Water");
            SettleHome(ctx, state.DrainArea, "DrainArea");
            SettleHome(ctx, state.IceFlux, "IceFlux");
            SettleHome(ctx, state.SedFlux, "SedFlux");
            AddAuditReduce(ctx, static_cast<uint32_t>(AuditSlot::Uplift), k_AuditSlotCount - 1u, "Step");

            // Persistent imported buffers must hold the final state of the step for the next tick and CPU readback.
            assert(!state.Bedrock.InScratch);
            assert(!state.Sediment.InScratch);
            assert(!state.Ice.InScratch);
            assert(!state.Water.InScratch);
            assert(!state.DrainArea.InScratch);
            assert(!state.IceFlux.InScratch);
            assert(!state.SedFlux.InScratch);
        };

        graph.AddSequence(Keys::MainSequence, buildSequence);
    }

    void BuildPerturbGraph(loom::GraphBuilder& graph, const PerturbGraphConfig& cfg)
    {
        const int64_t cellF1Bytes = static_cast<int64_t>(cfg.CellCount) * static_cast<int64_t>(sizeof(float));
        const uint32_t partialGroups = static_cast<uint32_t>((cfg.CellCount + 255) / 256);
        const int64_t partialBytes = static_cast<int64_t>(partialGroups) * static_cast<int64_t>(sizeof(float));

        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::Uniforms, .ByteSize = static_cast<int64_t>(sizeof(UniformsHost)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::OceanBase, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::BedrockH, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::BedrockB, .ByteSize = cellF1Bytes });

        const auto declareFrame = [&](loom::ResourceKey<loom::Buffer> key, int64_t bytes)
        {
            graph.Declare(loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Frame,
                .Size = loom::SizeSource::Bytes(bytes),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
        };

        declareFrame(Keys::PerturbTmp, cellF1Bytes);
        declareFrame(Keys::PerturbOctave, cellF1Bytes);
        declareFrame(Keys::PerturbPartial, partialBytes);
        declareFrame(Keys::PerturbAccum, cellF1Bytes);
        declareFrame(Keys::PerturbStats, static_cast<int64_t>(sizeof(float)));
        declareFrame(Keys::PerturbMaxBits, static_cast<int64_t>(sizeof(uint32_t)));

        const auto buildSequence = [&](loom::SequenceBuilder& seq)
        {
            seq.SetBindPrefix("Erosion.");
            loom::PassGroupScope scope = seq.OpenGroup(Keys::PerturbGroup);

            const uint32_t w = static_cast<uint32_t>(cfg.Width);
            const uint32_t h = static_cast<uint32_t>(cfg.Height);
            const uint32_t cells = static_cast<uint32_t>(cfg.CellCount);
            const int32_t firstX = cfg.WorldNoise ? static_cast<int32_t>(std::lround(cfg.OriginXM / cfg.DxM)) : 0;
            const int32_t firstY = cfg.WorldNoise ? static_cast<int32_t>(std::lround(cfg.OriginYM / cfg.DxM)) : 0;
            double noiseVariance = 0.0;

            for (int32_t o = 0; o < cfg.PerturbOctaves; ++o)
            {
                const double sigma = cfg.SigmaPerturbPx * std::pow(2.0, static_cast<double>(o));
                const int32_t radius = std::max(1, static_cast<int32_t>(std::ceil(3.0 * sigma)));
                const float invTwoSigma2 = static_cast<float>(0.5 / (sigma * sigma));
                const uint32_t seed = 7u + (977u * static_cast<uint32_t>(o));
                const float weight = static_cast<float>(std::pow(2.0, 0.8 * static_cast<double>(o)));
                noiseVariance += static_cast<double>(weight) * static_cast<double>(weight);

                const ep::ErosionPerturbNoiseHCS::Params<planet_erosion_shaders::CookProfile::Spirv> hParams{ radius, seed, invTwoSigma2, firstX, firstY };
                seq.AddDispatch(loom::PassKey::FromName(graph, std::format("Erosion.Perturb.NoiseH.{}", o)), k_Trigger, k_Queue,
                    [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ErosionPatch", "ErosionPerturbNoiseHCS");
                        pass.BindByName(ep::ErosionPerturbNoiseHCS::Bindings);
                        pass.Bind("ScalarDstRW", Keys::PerturbTmp, loom::AccessModifier::WriteOnly);
                        pass.StaticParams(hParams);
                        pass.DispatchThreads(w, h, 1u);
                    });

                const ep::ErosionPerturbNoiseVCS::Params<planet_erosion_shaders::CookProfile::Spirv> vParams{ radius, invTwoSigma2 };
                seq.AddDispatch(loom::PassKey::FromName(graph, std::format("Erosion.Perturb.NoiseV.{}", o)), k_Trigger, k_Queue,
                    [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ErosionPatch", "ErosionPerturbNoiseVCS");
                        pass.BindByName(ep::ErosionPerturbNoiseVCS::Bindings);
                        pass.Bind("ScalarSrcIn", Keys::PerturbTmp);
                        pass.Bind("ScalarDstRW", Keys::PerturbOctave, loom::AccessModifier::WriteOnly);
                        pass.StaticParams(vParams);
                        pass.DispatchThreads(w, h, 1u);
                    });

                seq.AddDispatch(loom::PassKey::FromName(graph, std::format("Erosion.Perturb.SumSq.{}", o)), k_Trigger, k_Queue,
                    [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ErosionPatch", "ErosionPerturbSumSquaresCS");
                        pass.BindByName(ep::ErosionPerturbSumSquaresCS::Bindings);
                        pass.Bind("ScalarSrcIn", Keys::PerturbOctave);
                        pass.Bind("ScalarDstRW", Keys::PerturbPartial, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(partialGroups * 256u, 1u, 1u);
                    });

                const ep::ErosionPerturbFinalizeSumCS::Params<planet_erosion_shaders::CookProfile::Spirv> finParams{ partialGroups, cells, cfg.WorldNoise ? BlurredNoiseInvStd(sigma, radius) : 0.0f };
                seq.AddDispatch(loom::PassKey::FromName(graph, std::format("Erosion.Perturb.FinalizeSum.{}", o)), k_Trigger, k_Queue,
                    [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ErosionPatch", "ErosionPerturbFinalizeSumCS");
                        pass.BindByName(ep::ErosionPerturbFinalizeSumCS::Bindings);
                        pass.Bind("ScalarSrcIn", Keys::PerturbPartial);
                        pass.StaticParams(finParams);
                        pass.DispatchThreads(256u, 1u, 1u);
                    });

                const ep::ErosionPerturbAccumCS::Params<planet_erosion_shaders::CookProfile::Spirv> accParams
                {
                    weight,
                    (o == 0) ? 1u : 0u,
                    (o + 1 == cfg.PerturbOctaves) ? 1u : 0u,
                };
                seq.AddDispatch(loom::PassKey::FromName(graph, std::format("Erosion.Perturb.Accum.{}", o)), k_Trigger, k_Queue,
                    [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ErosionPatch", "ErosionPerturbAccumCS");
                        pass.BindByName(ep::ErosionPerturbAccumCS::Bindings);
                        pass.Bind("ScalarSrcIn", Keys::PerturbOctave);
                        pass.StaticParams(accParams);
                        pass.DispatchThreads(cells, 1u, 1u);
                    });
            }

            const ep::ErosionPerturbApplyCS::Params<planet_erosion_shaders::CookProfile::Spirv> applyParams
            {
                static_cast<float>(cfg.PerturbM),
                static_cast<float>(0.5 + cfg.SeaLevelOffsetM),
                static_cast<float>(0.5 / cfg.DxM),
                (cfg.PerturbOctaves > 1) ? 1u : 0u,
                { static_cast<float>(cfg.OriginXM), static_cast<float>(cfg.OriginYM) },
                static_cast<float>(cfg.DxM),
                static_cast<float>(cfg.StartReliefM),
                cfg.WorldNoise ? (k_NoisePeakSigmas * static_cast<float>(std::sqrt(noiseVariance))) : 0.0f,
            };
            seq.AddDispatch(loom::PassKey::FromName(graph, "Erosion.Perturb.Apply"), k_Trigger, k_Queue,
                [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ErosionPatch", "ErosionPerturbApplyCS");
                    pass.BindByName(ep::ErosionPerturbApplyCS::Bindings);
                    pass.Bind("BedrockSrcIn", Keys::BedrockH);
                    pass.Bind("BedrockDstRW", Keys::BedrockB, loom::AccessModifier::WriteOnly);
                    pass.StaticParams(applyParams);
                    pass.DispatchThreads(w, h, 1u);
                });
        };

        graph.AddSequence(Keys::MainSequence, buildSequence);
    }

    void BuildCascadeSdfGraph(loom::GraphBuilder& graph, const CascadeSdfConfig& cfg)
    {
        const uint32_t w = static_cast<uint32_t>(cfg.Width);
        const uint32_t h = static_cast<uint32_t>(cfg.Height);
        const int64_t cellCount = static_cast<int64_t>(cfg.Width) * static_cast<int64_t>(cfg.Height);
        const int64_t cellF1Bytes = cellCount * static_cast<int64_t>(sizeof(float));
        const int64_t zBytes = (cellCount + static_cast<int64_t>(std::max(cfg.Width, cfg.Height))) * static_cast<int64_t>(sizeof(float));

        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::CascadeMaskIn, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::CascadeSdfOut, .ByteSize = cellF1Bytes });

        const auto declareFrame = [&](loom::ResourceKey<loom::Buffer> key, int64_t bytes)
        {
            graph.Declare(loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Frame,
                .Size = loom::SizeSource::Bytes(bytes),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
        };

        declareFrame(Keys::CascadeEdtV, cellCount * static_cast<int64_t>(sizeof(int32_t)));
        declareFrame(Keys::CascadeEdtZ, zBytes);
        declareFrame(Keys::CascadeTmp, cellF1Bytes);
        declareFrame(Keys::CascadeDistA, cellF1Bytes);
        declareFrame(Keys::CascadeDistB, cellF1Bytes);

        const auto buildSequence = [&](loom::SequenceBuilder& seq)
        {
            seq.SetBindPrefix("Erosion.");
            loom::PassGroupScope scope = seq.OpenGroup(Keys::CascadeSdfGroup);

            const auto addEdtPass = [&](uint32_t targetOcean, loom::ResourceKey<loom::Buffer> outKey, std::string_view tag)
            {
                const ep::ErosionEdtInitCS::Params<planet_erosion_shaders::CookProfile::Spirv> initParams{ w, h, targetOcean };
                seq.AddDispatch(loom::PassKey::FromName(graph, std::format("Erosion.Cascade.EdtInit.{}", tag)), k_Trigger, k_Queue,
                    [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ErosionPatch", "ErosionEdtInitCS");
                        pass.BindByName(ep::ErosionEdtInitCS::Bindings);
                        pass.Bind("ScalarSrcIn", Keys::CascadeMaskIn);
                        pass.Bind("ScalarDstRW", outKey, loom::AccessModifier::WriteOnly);
                        pass.StaticParams(initParams);
                        pass.DispatchThreads(w, h, 1u);
                    });

                const ep::ErosionEdt1DCS::Params<planet_erosion_shaders::CookProfile::Spirv> colParams{ w, h, 0u };
                seq.AddDispatch(loom::PassKey::FromName(graph, std::format("Erosion.Cascade.EdtCol.{}", tag)), k_Trigger, k_Queue,
                    [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ErosionPatch", "ErosionEdt1DCS");
                        pass.BindByName(ep::ErosionEdt1DCS::Bindings);
                        pass.Bind("ScalarSrcIn", outKey);
                        pass.Bind("ScalarDstRW", Keys::CascadeTmp, loom::AccessModifier::WriteOnly);
                        pass.StaticParams(colParams);
                        pass.DispatchThreads(w, 1u, 1u);
                    });

                const ep::ErosionEdt1DCS::Params<planet_erosion_shaders::CookProfile::Spirv> rowParams{ w, h, 1u };
                seq.AddDispatch(loom::PassKey::FromName(graph, std::format("Erosion.Cascade.EdtRow.{}", tag)), k_Trigger, k_Queue,
                    [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ErosionPatch", "ErosionEdt1DCS");
                        pass.BindByName(ep::ErosionEdt1DCS::Bindings);
                        pass.Bind("ScalarSrcIn", Keys::CascadeTmp);
                        pass.Bind("ScalarDstRW", outKey, loom::AccessModifier::WriteOnly);
                        pass.StaticParams(rowParams);
                        pass.DispatchThreads(h, 1u, 1u);
                    });
            };

            addEdtPass(1u, Keys::CascadeDistA, "Ocean");
            addEdtPass(0u, Keys::CascadeDistB, "Land");

            const ep::ErosionSdfCombineCS::Params<planet_erosion_shaders::CookProfile::Spirv> combParams{ w, h };
            seq.AddDispatch(loom::PassKey::FromName(graph, "Erosion.Cascade.SdfCombine"), k_Trigger, k_Queue,
                [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ErosionPatch", "ErosionSdfCombineCS");
                    pass.BindByName(ep::ErosionSdfCombineCS::Bindings);
                    pass.Bind("ScalarSrcIn", Keys::CascadeMaskIn);
                    pass.Bind("ScalarDstRW", Keys::CascadeSdfOut, loom::AccessModifier::WriteOnly);
                    pass.StaticParams(combParams);
                    pass.DispatchThreads(w, h, 1u);
                });
        };

        graph.AddSequence(Keys::MainSequence, buildSequence);
    }

    void BuildCascadeUpsampleGraph(loom::GraphBuilder& graph, const CascadeUpsampleConfig& cfg)
    {
        const int64_t coarseBytes = static_cast<int64_t>(cfg.CoarseWidth) * static_cast<int64_t>(cfg.CoarseHeight) * static_cast<int64_t>(sizeof(float));
        const int64_t fineBytes = static_cast<int64_t>(cfg.FineWidth) * static_cast<int64_t>(cfg.FineHeight) * static_cast<int64_t>(sizeof(float));

        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::CascadeCoarseIn, .ByteSize = coarseBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::CascadeFineOut, .ByteSize = fineBytes });

        const auto buildSequence = [&](loom::SequenceBuilder& seq)
        {
            seq.SetBindPrefix("Erosion.");
            loom::PassGroupScope scope = seq.OpenGroup(Keys::CascadeUpsampleGroup);

            const ep::ErosionUpsampleBSplineCS::Params<planet_erosion_shaders::CookProfile::Spirv> params
            {
                static_cast<uint32_t>(cfg.CoarseWidth),
                static_cast<uint32_t>(cfg.CoarseHeight),
                static_cast<uint32_t>(cfg.FineWidth),
                static_cast<uint32_t>(cfg.FineHeight),
                static_cast<float>(cfg.X0),
                static_cast<float>(cfg.Y0),
                static_cast<float>(cfg.InvZoom),
                cfg.ClampMin,
                cfg.HasClampMin ? 1u : 0u,
                cfg.Interpolate ? 1u : 0u,
                { static_cast<float>(cfg.OriginXM), static_cast<float>(cfg.OriginYM) },
                static_cast<float>(cfg.FineDxM),
                static_cast<float>(cfg.CoarsestBendM),
                static_cast<float>(cfg.FinestBendM),
                static_cast<float>(cfg.BendStrength),
            };
            seq.AddDispatch(loom::PassKey::FromName(graph, "Erosion.Cascade.UpsampleBSpline"), k_Trigger, k_Queue,
                [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ErosionPatch", "ErosionUpsampleBSplineCS");
                    pass.BindByName(ep::ErosionUpsampleBSplineCS::Bindings);
                    pass.Bind("ScalarSrcIn", Keys::CascadeCoarseIn);
                    pass.Bind("ScalarDstRW", Keys::CascadeFineOut, loom::AccessModifier::WriteOnly);
                    pass.StaticParams(params);
                    pass.DispatchThreads(static_cast<uint32_t>(cfg.FineWidth), static_cast<uint32_t>(cfg.FineHeight), 1u);
                });
        };

        graph.AddSequence(Keys::MainSequence, buildSequence);
    }
}

namespace
{
    float BlurredNoiseInvStd(double sigma_px, int32_t radius_px) noexcept
    {
        double sum = 0.0;
        double sumOfSquares = 0.0;

        // SIMD exception (a): at most 73 weights, once for each octave of a tile
        for (int32_t k = -radius_px; k <= radius_px; ++k)
        {
            const double weight = std::exp(-0.5 * static_cast<double>(k * k) / (sigma_px * sigma_px));
            sum += weight;
            sumOfSquares += weight * weight;
        }

        // the blur runs along both axes, and the white noise has a variance of 1/3
        const double share = sumOfSquares / (sum * sum);
        return static_cast<float>(std::numbers::sqrt3 / share);
    }
}
