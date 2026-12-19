#include "ErosionGraph.hpp"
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
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace
{
    namespace ep = planet_erosion_shaders::ErosionPatch;

    constexpr loom::RunPolicy k_Trigger = loom::RunPolicy::OnTrigger;
    constexpr loom::QueueAffinity k_Queue = loom::QueueAffinity::Graphics;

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
        loom::PingPong<loom::Buffer> StreamRing;
        std::optional<loom::PingPong<loom::Buffer>> ReadyRing;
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

    void AddAmplifyLayer(LayerContext& ctx)
    {
        using namespace planet::erosion;
        const GraphConfig& cfg = ctx.Cfg;
        const uint32_t w = static_cast<uint32_t>(cfg.Width);
        const uint32_t h = static_cast<uint32_t>(cfg.Height);

        loom::PassGroupScope ampScope = ctx.Seq.OpenGroup(Keys::AmplifyGroup);

        AddErosionDispatch(ctx, "Erosion.PrePass.AmpGabor", "ErosionAmpGaborCS", ep::ErosionAmpGaborCS::Bindings, w, h,
            [&](loom::DispatchBuilder& pass)
            {
                pass.Bind("ScalarDstRW", Keys::AmpRaw, loom::AccessModifier::WriteOnly);
            });

        AddErosionDispatch(ctx, "Erosion.PrePass.AmpPlains", "ErosionAmpPlainsCS", ep::ErosionAmpPlainsCS::Bindings, w, h,
            [&](loom::DispatchBuilder& pass)
            {
                pass.Bind("ScalarSrcIn", Keys::AmpRaw);
                pass.BindFrameStart("BedrockSrcIn", Keys::BedrockH);
                pass.Bind("ScalarDstRW", Keys::AmpBlurA, loom::AccessModifier::WriteOnly);
            });

        AddErosionDispatch(ctx, "Erosion.PrePass.AmpBlurHUplift", "ErosionAmpBlurHCS", ep::ErosionAmpBlurHCS::Bindings, w, h,
            [&](loom::DispatchBuilder& pass)
            {
                pass.Bind("ScalarSrcIn", Keys::AmpBlurA);
                pass.Bind("ScalarDstRW", Keys::AmpRaw, loom::AccessModifier::WriteOnly);
                pass.Bind("SedimentDstRW", Keys::AmpMaskA, loom::AccessModifier::WriteOnly);
            });

        AddErosionDispatch(ctx, "Erosion.PrePass.AmpBlurVUplift", "ErosionAmpBlurVUpliftCS", ep::ErosionAmpBlurVUpliftCS::Bindings, w, h,
            [&](loom::DispatchBuilder& pass)
            {
                pass.Bind("ScalarSrcIn", Keys::AmpRaw);
                pass.Bind("SedimentSrcIn", Keys::AmpMaskA);
                pass.Bind("BedrockSrcIn", Keys::AmpBlurA);
            });

        if (cfg.VolcanoSiteCount > 0)
        {
            AddErosionDispatch(ctx, "Erosion.PrePass.AmpVolcano", "ErosionAmpVolcanoCS", ep::ErosionAmpVolcanoCS::Bindings, w, h,
                [&](loom::DispatchBuilder& pass)
                {
                    pass.Bind("ScalarDstRW", Keys::AmpBlurA, loom::AccessModifier::WriteOnly);
                });

            AddErosionDispatch(ctx, "Erosion.PrePass.AmpBlurHVolcano", "ErosionAmpBlurHCS", ep::ErosionAmpBlurHCS::Bindings, w, h,
                [&](loom::DispatchBuilder& pass)
                {
                    pass.Bind("ScalarSrcIn", Keys::AmpBlurA);
                    pass.Bind("ScalarDstRW", Keys::AmpRaw, loom::AccessModifier::WriteOnly);
                    pass.Bind("SedimentDstRW", Keys::AmpMaskA, loom::AccessModifier::WriteOnly);
                });

            AddErosionDispatch(ctx, "Erosion.PrePass.AmpBlurVBedrock", "ErosionAmpBlurVBedrockCS", ep::ErosionAmpBlurVBedrockCS::Bindings, w, h,
                [&](loom::DispatchBuilder& pass)
                {
                    pass.Bind("ScalarSrcIn", Keys::AmpRaw);
                    pass.Bind("SedimentSrcIn", Keys::AmpMaskA);
                    pass.Bind("BedrockSrcIn", Keys::AmpBlurA);
                });
        }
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
                ctx.State.Bedrock.BindRead(pass, "BedrockSrcIn");
                ctx.State.Sediment.BindRead(pass, "SedimentSrcIn");
                ctx.State.Ice.BindRead(pass, "IceHIn");
                pass.Bind("BedrockDstRW", ctx.State.Bedrock.Advance(), loom::AccessModifier::WriteOnly);
                pass.Bind("SedimentDstRW", ctx.State.Sediment.Advance(), loom::AccessModifier::WriteOnly);
            });

        AddErosionDispatch(ctx, "Erosion.Pass.Strata", "ErosionStrataCS", ep::ErosionStrataCS::Bindings, w, h,
            [&](loom::DispatchBuilder& pass)
            {
                pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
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

        if (cfg.AreaSolver == AreaMode::Exact)
        {
            AddErosionDispatch(ctx, "Erosion.Pass.AreaExactInit", "ErosionAreaExactInitCS", ep::ErosionAreaExactInitCS::Bindings, w, h,
                [&](loom::DispatchBuilder& pass)
                {
                    pass.Bind("ScalarDstRW", ctx.State.DrainArea.Home, loom::AccessModifier::WriteOnly);
                    pass.Bind("ReadyDstRW", ctx.State.ReadyRing->Initial(), loom::AccessModifier::WriteOnly);
                });
            ctx.State.DrainArea.InScratch = false;
            ctx.State.DrainArea.WrittenThisStep = true;

            const bool areaBaseScratch = ctx.State.DrainArea.InScratch;
            const bool areaBaseWritten = ctx.State.DrainArea.WrittenThisStep;
            ctx.Seq.AddIterated(ctx.Key("Erosion.Pass.AreaExact"), static_cast<uint32_t>(cfg.AreaPasses), k_Trigger, k_Queue,
                [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
                {
                    pass.Shader("ErosionPatch", "ErosionAreaExactTileCS");
                    pass.BindByName(ep::ErosionAreaExactTileCS::Bindings);
                    ctx.State.DrainArea.BindIterRead(pass, "ScalarSrcIn", areaBaseScratch, areaBaseWritten, it.Index);
                    pass.Bind("ScalarDstRW", ctx.State.DrainArea.IterWrite(areaBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                    pass.Bind("ReadySrcIn", ctx.State.ReadyRing->Read(it));
                    pass.Bind("ReadyDstRW", ctx.State.ReadyRing->Write(it), loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(w, h, 1u);
                });
            ctx.State.DrainArea.AdvanceCount(static_cast<uint32_t>(cfg.AreaPasses));
        }
        else
        {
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
            });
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
                    pass.Shader("ErosionPatch", "ErosionDiffuseCS");
                    pass.BindByName(ep::ErosionDiffuseCS::Bindings);
                    ctx.State.Bedrock.BindIterRead(pass, "BedrockSrcIn", bedBaseScratch, bedBaseWritten, it.Index);
                    ctx.State.Sediment.BindIterRead(pass, "SedimentSrcIn", sedBaseScratch, sedBaseWritten, it.Index);
                    ctx.State.Ice.BindRead(pass, "IceHIn");
                    pass.Bind("BedrockDstRW", ctx.State.Bedrock.IterWrite(bedBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                    pass.Bind("SedimentDstRW", ctx.State.Sediment.IterWrite(sedBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(w, h, 1u);
                });
            ctx.State.Bedrock.AdvanceCount(static_cast<uint32_t>(cfg.DiffuseSubsteps));
            ctx.State.Sediment.AdvanceCount(static_cast<uint32_t>(cfg.DiffuseSubsteps));
        }

        if (cfg.EnableTalus)
        {
            AddErosionDispatch(ctx, "Erosion.Pass.Talus", "ErosionTalusCS", ep::ErosionTalusCS::Bindings, w, h,
                [&](loom::DispatchBuilder& pass)
                {
                    ctx.State.Bedrock.BindRead(pass, "BedrockSrcIn");
                    ctx.State.Sediment.BindRead(pass, "SedimentSrcIn");
                    ctx.State.Ice.BindRead(pass, "IceHIn");
                    pass.Bind("BedrockDstRW", ctx.State.Bedrock.Advance(), loom::AccessModifier::WriteOnly);
                    pass.Bind("SedimentDstRW", ctx.State.Sediment.Advance(), loom::AccessModifier::WriteOnly);
                });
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
                pass.Bind("BedrockDstRW", ctx.State.Bedrock.IterWrite(bedBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                pass.Bind("SedimentDstRW", ctx.State.Sediment.IterWrite(sedBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                pass.Bind("IceDstRW", ctx.State.Ice.IterWrite(iceBaseScratch, it.Index), loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(w, h, 1u);
            });
        ctx.State.Bedrock.AdvanceCount(static_cast<uint32_t>(ctx.Cfg.GlacialPasses));
        ctx.State.Sediment.AdvanceCount(static_cast<uint32_t>(ctx.Cfg.GlacialPasses));
        ctx.State.Ice.AdvanceCount(static_cast<uint32_t>(ctx.Cfg.GlacialPasses));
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
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::StrataModel, .ByteSize = static_cast<int64_t>(sizeof(geo::StrataGpuModel)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::UpliftRate, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::KMult, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::Precip, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::OceanBase, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::EdgeInflow, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::CoarseRefH, .ByteSize = cellF1Bytes });

        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::BedrockH, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::SedimentH, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::IceH, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::WearH, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::SedProvenance, .ByteSize = cellU4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::TransportDist, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::WaterH, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::DrainArea, .ByteSize = cellF1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::RockLayer, .ByteSize = cellU1Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Keys::StepState, .ByteSize = static_cast<int64_t>(sizeof(uint32_t)) });

        if (cfg.EnableAmplify)
        {
            const int64_t siteCount = static_cast<int64_t>(cfg.VolcanoSiteCount > 0 ? cfg.VolcanoSiteCount : 1);
            graph.Import(loom::BufferImportDeclaration{ .Key = Keys::AmpUniforms, .ByteSize = static_cast<int64_t>(sizeof(AmpUniformsHost)) });
            graph.Import(loom::BufferImportDeclaration{ .Key = Keys::AmpStrikeE, .ByteSize = cellF1Bytes });
            graph.Import(loom::BufferImportDeclaration{ .Key = Keys::AmpStrikeN, .ByteSize = cellF1Bytes });
            graph.Import(loom::BufferImportDeclaration{ .Key = Keys::AmpBandStrength, .ByteSize = cellF1Bytes });
            graph.Import(loom::BufferImportDeclaration{ .Key = Keys::AmpWavelengthKm, .ByteSize = cellF1Bytes });
            graph.Import(loom::BufferImportDeclaration{ .Key = Keys::AmpEdot, .ByteSize = cellF1Bytes });
            graph.Import(loom::BufferImportDeclaration{ .Key = Keys::AmpExhumation, .ByteSize = cellF1Bytes });
            graph.Import(loom::BufferImportDeclaration{ .Key = Keys::AmpBasinFill, .ByteSize = cellF1Bytes });
            graph.Import(loom::BufferImportDeclaration{ .Key = Keys::AmpVolcanoSites, .ByteSize = siteCount * static_cast<int64_t>(sizeof(VolcanoSiteHost)) });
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
        }

        declareFrame(Keys::WaterB, cellF1Bytes);
        declareFrame(Keys::DrainAreaB, cellF1Bytes);
        declareFrame(Keys::TotalH, cellF1Bytes);
        declareFrame(Keys::Receiver, cellU1Bytes);
        declareFrame(Keys::MfdWeights, cellU2Bytes);
        declareFrame(Keys::RockProps, cellF4Bytes);

        if (cfg.EnableAmplify)
        {
            declareFrame(Keys::AmpRaw, cellF1Bytes);
            declareFrame(Keys::AmpBlurA, cellF1Bytes);
            declareFrame(Keys::AmpMaskA, cellF1Bytes);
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

        std::optional<loom::PingPong<loom::Buffer>> readyRing;

        if (cfg.AreaSolver == AreaMode::Exact)
        {
            readyRing = graph.DeclarePingPong(loom::BufferDeclaration
            {
                .Key = Keys::Ready,
                .Lifetime = loom::ResourceLifetime::Frame,
                .Size = loom::SizeSource::Bytes(cellU1Bytes),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
        }

        LayerState state
        {
            .Bedrock = { .Home = Keys::BedrockH, .Scratch = Keys::BedrockB },
            .Sediment = { .Home = Keys::SedimentH, .Scratch = Keys::SedimentB },
            .Ice = { .Home = Keys::IceH, .Scratch = Keys::IceB },
            .Water = { .Home = Keys::WaterH, .Scratch = Keys::WaterB },
            .DrainArea = { .Home = Keys::DrainArea, .Scratch = Keys::DrainAreaB },
            .StreamRing = std::move(streamRing),
            .ReadyRing = std::move(readyRing),
        };

        const auto buildSequence = [&](loom::SequenceBuilder& seq)
        {
            seq.SetBindPrefix("Erosion.");
            LayerContext ctx{ .Graph = graph, .Seq = seq, .Cfg = cfg, .State = state };

            if (cfg.EnableAmplify)
            {
                AddAmplifyLayer(ctx);
            }

            loom::PassGroupScope scope = seq.OpenGroup(Keys::StepGroup);
            AddTectonicLayer(ctx);
            AddHydrologyLayer(ctx);

            if (cfg.EnableFluvial)
            {
                AddFluvialLayer(ctx);
            }

            AddHillslopeLayer(ctx);
            AddLateralLayer(ctx);
            AddCoastalLayer(ctx);
            AddGlacialLayer(ctx);

            // Persistent imported buffers must hold the final state of the step for the next tick and CPU readback.
            assert(!state.Bedrock.InScratch);
            assert(!state.Sediment.InScratch);
            assert(!state.Ice.InScratch);
            assert(!state.Water.InScratch);
            assert(!state.DrainArea.InScratch);
        };

        graph.AddSequence(Keys::MainSequence, buildSequence);
    }
}
