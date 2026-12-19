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
#include <cstdint>
#include <optional>
#include <string_view>

namespace planet::erosion
{
    void BuildGraph(loom::GraphBuilder& graph, const GraphConfig& cfg)
    {
        const int64_t cellF1Bytes = static_cast<int64_t>(cfg.CellCount) * static_cast<int64_t>(sizeof(float));
        const int64_t cellF4Bytes = cellF1Bytes * 4;
        const int64_t cellU1Bytes = static_cast<int64_t>(cfg.CellCount) * static_cast<int64_t>(sizeof(uint32_t));
        const int64_t cellU2Bytes = cellU1Bytes * 2;
        const int64_t cellU4Bytes = cellU1Bytes * 4;

        // Imported persistent uniforms, static inputs, and LD5 terrain state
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

        const auto makeKey = [&](std::string_view name) -> loom::PassKey
        {
            return *loom::PassKey::FromName(graph, name);
        };

        constexpr loom::RunPolicy k_Trigger = loom::RunPolicy::OnTrigger;
        constexpr loom::QueueAffinity k_Queue = loom::QueueAffinity::Graphics;

        const auto buildSequence = [&](loom::SequenceBuilder& seq)
        {
            namespace ep = planet_erosion_shaders::ErosionPatch;
            seq.SetBindPrefix("Erosion.");

            if (cfg.EnableAmplify)
            {
                loom::PassGroupScope ampScope = seq.OpenGroup(Keys::AmplifyGroup);

                const auto ampGaborPass = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ErosionPatch", "ErosionAmpGaborCS");
                    pass.BindByName(ep::ErosionAmpGaborCS::Bindings);
                    pass.Bind("ScalarDstRW", Keys::AmpRaw, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };
                seq.AddDispatch(makeKey("Erosion.PrePass.AmpGabor"), k_Trigger, k_Queue, ampGaborPass);

                const auto ampPlainsPass = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ErosionPatch", "ErosionAmpPlainsCS");
                    pass.BindByName(ep::ErosionAmpPlainsCS::Bindings);
                    pass.Bind("ScalarSrcIn", Keys::AmpRaw);
                    pass.BindFrameStart("BedrockSrcIn", Keys::BedrockH);
                    pass.Bind("ScalarDstRW", Keys::AmpBlurA, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };
                seq.AddDispatch(makeKey("Erosion.PrePass.AmpPlains"), k_Trigger, k_Queue, ampPlainsPass);

                const auto ampBlurHUpliftPass = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ErosionPatch", "ErosionAmpBlurHCS");
                    pass.BindByName(ep::ErosionAmpBlurHCS::Bindings);
                    pass.Bind("ScalarSrcIn", Keys::AmpBlurA);
                    pass.Bind("ScalarDstRW", Keys::AmpRaw, loom::AccessModifier::WriteOnly);
                    pass.Bind("SedimentDstRW", Keys::AmpMaskA, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };
                seq.AddDispatch(makeKey("Erosion.PrePass.AmpBlurHUplift"), k_Trigger, k_Queue, ampBlurHUpliftPass);

                const auto ampBlurVUpliftPass = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ErosionPatch", "ErosionAmpBlurVUpliftCS");
                    pass.BindByName(ep::ErosionAmpBlurVUpliftCS::Bindings);
                    pass.Bind("ScalarSrcIn", Keys::AmpRaw);
                    pass.Bind("SedimentSrcIn", Keys::AmpMaskA);
                    pass.Bind("BedrockSrcIn", Keys::AmpBlurA);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };
                seq.AddDispatch(makeKey("Erosion.PrePass.AmpBlurVUplift"), k_Trigger, k_Queue, ampBlurVUpliftPass);

                if (cfg.VolcanoSiteCount > 0)
                {
                    const auto ampVolcanoPass = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ErosionPatch", "ErosionAmpVolcanoCS");
                        pass.BindByName(ep::ErosionAmpVolcanoCS::Bindings);
                        pass.Bind("ScalarDstRW", Keys::AmpBlurA, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                    };
                    seq.AddDispatch(makeKey("Erosion.PrePass.AmpVolcano"), k_Trigger, k_Queue, ampVolcanoPass);

                    const auto ampBlurHVolcanoPass = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ErosionPatch", "ErosionAmpBlurHCS");
                        pass.BindByName(ep::ErosionAmpBlurHCS::Bindings);
                        pass.Bind("ScalarSrcIn", Keys::AmpBlurA);
                        pass.Bind("ScalarDstRW", Keys::AmpRaw, loom::AccessModifier::WriteOnly);
                        pass.Bind("SedimentDstRW", Keys::AmpMaskA, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                    };
                    seq.AddDispatch(makeKey("Erosion.PrePass.AmpBlurHVolcano"), k_Trigger, k_Queue, ampBlurHVolcanoPass);

                    const auto ampBlurVBedrockPass = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ErosionPatch", "ErosionAmpBlurVBedrockCS");
                        pass.BindByName(ep::ErosionAmpBlurVBedrockCS::Bindings);
                        pass.Bind("ScalarSrcIn", Keys::AmpRaw);
                        pass.Bind("SedimentSrcIn", Keys::AmpMaskA);
                        pass.Bind("BedrockSrcIn", Keys::AmpBlurA);
                        pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                    };
                    seq.AddDispatch(makeKey("Erosion.PrePass.AmpBlurVBedrock"), k_Trigger, k_Queue, ampBlurVBedrockPass);
                }
            }

            loom::PassGroupScope scope = seq.OpenGroup(Keys::StepGroup);

            // 0. Step counter: the one writer of StepState. The sea level of every later pass reads it.
            const auto stepAdvancePass = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ErosionPatch", "ErosionStepAdvanceCS");
                pass.BindByName(ep::ErosionStepAdvanceCS::Bindings);
                pass.DispatchThreads(1, 1, 1);
            };
            seq.AddDispatch(makeKey("Erosion.Pass.StepAdvance"), k_Trigger, k_Queue, stepAdvancePass);

            // 1. Uplift: BedrockH/SedimentH (A) -> BedrockB/SedimentB (B), writes TotalH
            const auto upliftPass = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ErosionPatch", "ErosionUpliftCS");
                pass.BindByName(ep::ErosionUpliftCS::Bindings);
                pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
                pass.BindFrameStart("BedrockSrcIn", Keys::BedrockH);
                pass.BindFrameStart("SedimentSrcIn", Keys::SedimentH);
                pass.BindFrameStart("IceHIn", Keys::IceH);
                pass.Bind("BedrockDstRW", Keys::BedrockB, loom::AccessModifier::WriteOnly);
                pass.Bind("SedimentDstRW", Keys::SedimentB, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cfg.Width, cfg.Height, 1);
            };
            seq.AddDispatch(makeKey("Erosion.Pass.Uplift"), k_Trigger, k_Queue, upliftPass);

            // 2. Strata: evaluates ddStrata at BedrockB + dip-slope talus cap + frost weathering -> RockProps, RockLayer
            const auto strataPass = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ErosionPatch", "ErosionStrataCS");
                pass.BindByName(ep::ErosionStrataCS::Bindings);
                pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
                pass.Bind("BedrockHIn", Keys::BedrockB);
                pass.BindFrameStart("IceHIn", Keys::IceH);
                pass.DispatchThreads(cfg.Width, cfg.Height, 1);
            };
            seq.AddDispatch(makeKey("Erosion.Pass.Strata"), k_Trigger, k_Queue, strataPass);

            // 3. Planchon-Darboux depression fill: AddIterated ping-pong WaterH <-> WaterB, lands in WaterH
            const auto fillPass = [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
            {
                const bool even = (it.Index & 1u) == 0u;
                if (it.Index == 0u)
                {
                    pass.Shader("ErosionPatch", "ErosionFillTileWarmCS");
                    pass.BindByName(ep::ErosionFillTileWarmCS::Bindings);
                    pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
                    pass.BindFrameStart("ScalarSrcIn", Keys::WaterH);
                }
                else
                {
                    pass.Shader("ErosionPatch", "ErosionFillTileCS");
                    pass.BindByName(ep::ErosionFillTileCS::Bindings);
                    pass.BindFrameStart("OceanBaseIn", Keys::OceanBase);
                    pass.Bind("ScalarSrcIn", even ? Keys::WaterH : Keys::WaterB);
                }

                pass.Bind("ScalarDstRW", even ? Keys::WaterB : Keys::WaterH, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cfg.Width, (cfg.Height + 3) / 4, 1);
            };
            seq.AddIterated(makeKey("Erosion.Pass.Fill"), static_cast<uint32_t>(cfg.FillPasses), k_Trigger, k_Queue, fillPass);

            // 3b. Land that now drains to the ocean below sea level joins the ocean.
            const auto oceanUpdatePass = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ErosionPatch", "ErosionOceanUpdateCS");
                pass.BindByName(ep::ErosionOceanUpdateCS::Bindings);
                pass.DispatchThreads(cfg.Width, cfg.Height, 1);
            };
            seq.AddDispatch(makeKey("Erosion.Pass.OceanUpdate"), k_Trigger, k_Queue, oceanUpdatePass);

            // 4. D8 steepest descent on WaterH -> Receiver
            const auto receiverPass = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ErosionPatch", "ErosionReceiverCS");
                pass.BindByName(ep::ErosionReceiverCS::Bindings);
                pass.DispatchThreads(cfg.Width, cfg.Height, 1);
            };
            seq.AddDispatch(makeKey("Erosion.Pass.Receiver"), k_Trigger, k_Queue, receiverPass);

            // 5. Drainage area: AddIterated Exact (with DeclarePingPong Ready ring) or warm-started Block-Jacobi
            if (cfg.AreaSolver == AreaMode::Exact)
            {
                const auto areaInitPass = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ErosionPatch", "ErosionAreaExactInitCS");
                    pass.BindByName(ep::ErosionAreaExactInitCS::Bindings);
                    pass.Bind("ScalarDstRW", Keys::DrainArea, loom::AccessModifier::WriteOnly);
                    pass.Bind("ReadyDstRW", readyRing->Initial(), loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };
                seq.AddDispatch(makeKey("Erosion.Pass.AreaExactInit"), k_Trigger, k_Queue, areaInitPass);

                const auto areaExactPass = [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
                {
                    const bool even = (it.Index & 1u) == 0u;
                    pass.Shader("ErosionPatch", "ErosionAreaExactTileCS");
                    pass.BindByName(ep::ErosionAreaExactTileCS::Bindings);
                    pass.Bind("ScalarSrcIn", even ? Keys::DrainArea : Keys::DrainAreaB);
                    pass.Bind("ScalarDstRW", even ? Keys::DrainAreaB : Keys::DrainArea, loom::AccessModifier::WriteOnly);
                    pass.Bind("ReadySrcIn", readyRing->Read(it));
                    pass.Bind("ReadyDstRW", readyRing->Write(it), loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };
                seq.AddIterated(makeKey("Erosion.Pass.AreaExact"), static_cast<uint32_t>(cfg.AreaPasses), k_Trigger, k_Queue, areaExactPass);
            }
            else
            {
                const auto areaJacobiPass = [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
                {
                    const bool even = (it.Index & 1u) == 0u;
                    pass.Shader("ErosionPatch", "ErosionAreaJacobiTileCS");
                    pass.BindByName(ep::ErosionAreaJacobiTileCS::Bindings);

                    if (it.Index == 0u)
                    {
                        pass.BindFrameStart("ScalarSrcIn", Keys::DrainArea);
                    }
                    else
                    {
                        pass.Bind("ScalarSrcIn", even ? Keys::DrainArea : Keys::DrainAreaB);
                    }

                    pass.Bind("ScalarDstRW", even ? Keys::DrainAreaB : Keys::DrainArea, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, (cfg.Height + 3) / 4, 1);
                };
                seq.AddIterated(makeKey("Erosion.Pass.AreaJacobi"), static_cast<uint32_t>(cfg.AreaPasses), k_Trigger, k_Queue, areaJacobiPass);
            }

            // 6. Implicit Braun-Willett stream power: AddIterated LDS tile solve + apply
            const auto streamSolvePass = [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
            {
                pass.Shader("ErosionPatch", "ErosionStreamPowerTileCS");
                pass.BindByName(ep::ErosionStreamPowerTileCS::Bindings);
                pass.Bind("SedimentSrcIn", Keys::SedimentB);
                pass.Bind("ScalarSrcIn", (it.Index == 0u) ? Keys::TotalH : streamRing.Read(it));
                pass.Bind("ScalarDstRW", streamRing.Write(it), loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cfg.Width, (cfg.Height + 3) / 4, 1);
            };
            seq.AddIterated(makeKey("Erosion.Pass.StreamSolve"), static_cast<uint32_t>(cfg.StreamPasses), k_Trigger, k_Queue, streamSolvePass);

            const auto streamApplyPass = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ErosionPatch", "ErosionStreamPowerApplyCS");
                pass.BindByName(ep::ErosionStreamPowerApplyCS::Bindings);
                pass.Bind("BedrockSrcIn", Keys::BedrockB);
                pass.Bind("SedimentSrcIn", Keys::SedimentB);
                pass.BindFrameStart("IceHIn", Keys::IceH);
                pass.Bind("ScalarSrcIn", streamRing.Last());
                pass.Bind("BedrockDstRW", Keys::BedrockH, loom::AccessModifier::WriteOnly);
                pass.Bind("SedimentDstRW", Keys::SedimentH, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cfg.Width, cfg.Height, 1);
            };
            seq.AddDispatch(makeKey("Erosion.Pass.StreamApply"), k_Trigger, k_Queue, streamApplyPass);

            // 7. Hillslope diffusion: odd AddIterated substeps ping-pong A <-> B and land in BedrockB/SedimentB
            const auto diffusePass = [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
            {
                const bool even = (it.Index & 1u) == 0u;
                pass.Shader("ErosionPatch", "ErosionDiffuseCS");
                pass.BindByName(ep::ErosionDiffuseCS::Bindings);
                pass.Bind("BedrockSrcIn", even ? Keys::BedrockH : Keys::BedrockB);
                pass.Bind("SedimentSrcIn", even ? Keys::SedimentH : Keys::SedimentB);
                pass.BindFrameStart("IceHIn", Keys::IceH);
                pass.Bind("BedrockDstRW", even ? Keys::BedrockB : Keys::BedrockH, loom::AccessModifier::WriteOnly);
                pass.Bind("SedimentDstRW", even ? Keys::SedimentB : Keys::SedimentH, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cfg.Width, cfg.Height, 1);
            };
            seq.AddIterated(makeKey("Erosion.Pass.Diffuse"),
                            static_cast<uint32_t>(cfg.DiffuseSubsteps),
                            k_Trigger,
                            k_Queue,
                            diffusePass);

            // 8. Two-material talus: BedrockB/SedimentB (B) -> BedrockH/SedimentH (A), in-place WearH, writes TotalH
            const auto talusPass = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ErosionPatch", "ErosionTalusCS");
                pass.BindByName(ep::ErosionTalusCS::Bindings);
                pass.Bind("BedrockSrcIn", Keys::BedrockB);
                pass.Bind("SedimentSrcIn", Keys::SedimentB);
                pass.BindFrameStart("IceHIn", Keys::IceH);
                pass.Bind("BedrockDstRW", Keys::BedrockH, loom::AccessModifier::WriteOnly);
                pass.Bind("SedimentDstRW", Keys::SedimentH, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(cfg.Width, cfg.Height, 1);
            };
            seq.AddDispatch(makeKey("Erosion.Pass.Talus"), k_Trigger, k_Queue, talusPass);

            // 8b. Lateral channel erosion (wide floodplains/terraces) & arid playa flattening:
            // even AddIterated passes (2x) ping-pong A -> B -> A so state lands back in BedrockH/SedimentH.
            if (cfg.LateralPasses > 0)
            {
                const auto lateralPass = [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
                {
                    const bool even = (it.Index & 1u) == 0u;
                    pass.Shader("ErosionPatch", "ErosionLateralCS");
                    pass.BindByName(ep::ErosionLateralCS::Bindings);
                    pass.Bind("BedrockSrcIn", even ? Keys::BedrockH : Keys::BedrockB);
                    pass.Bind("SedimentSrcIn", even ? Keys::SedimentH : Keys::SedimentB);
                    pass.BindFrameStart("IceHIn", Keys::IceH);
                    pass.Bind("BedrockDstRW", even ? Keys::BedrockB : Keys::BedrockH, loom::AccessModifier::WriteOnly);
                    pass.Bind("SedimentDstRW", even ? Keys::SedimentB : Keys::SedimentH, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };
                seq.AddIterated(makeKey("Erosion.Pass.Lateral"),
                                static_cast<uint32_t>(cfg.LateralPasses),
                                k_Trigger,
                                k_Queue,
                                lateralPass);
            }

            // 9. Wind-driven coastal wave erosion, longshore beach drift, and alluvial fan spreading:
            // even AddIterated passes (2x) ping-pong A -> B -> A so state lands back in BedrockH/SedimentH.
            if (cfg.CoastalPasses > 0)
            {
                const auto coastalPass = [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
                {
                    const bool even = (it.Index & 1u) == 0u;
                    pass.Shader("ErosionPatch", "ErosionCoastalCS");
                    pass.BindByName(ep::ErosionCoastalCS::Bindings);
                    pass.Bind("BedrockSrcIn", even ? Keys::BedrockH : Keys::BedrockB);
                    pass.Bind("SedimentSrcIn", even ? Keys::SedimentH : Keys::SedimentB);
                    pass.BindFrameStart("IceHIn", Keys::IceH);
                    pass.Bind("BedrockDstRW", even ? Keys::BedrockB : Keys::BedrockH, loom::AccessModifier::WriteOnly);
                    pass.Bind("SedimentDstRW", even ? Keys::SedimentB : Keys::SedimentH, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };
                seq.AddIterated(makeKey("Erosion.Pass.Coastal"),
                                static_cast<uint32_t>(cfg.CoastalPasses),
                                k_Trigger,
                                k_Queue,
                                coastalPass);
            }

            // 10. Shallow-ice glacial accumulation, flow, basal abrasion, and terminus till:
            // even AddIterated passes (2x) ping-pong A -> B -> A so state lands back in BedrockH/SedimentH/IceH.
            if (cfg.GlacialPasses > 0)
            {
                const auto glacialPass = [&](loom::DispatchBuilder& pass, const loom::Iteration& it)
                {
                    const bool even = (it.Index & 1u) == 0u;
                    pass.Shader("ErosionPatch", "ErosionGlacialCS");
                    pass.BindByName(ep::ErosionGlacialCS::Bindings);
                    pass.Bind("BedrockSrcIn", even ? Keys::BedrockH : Keys::BedrockB);
                    pass.Bind("SedimentSrcIn", even ? Keys::SedimentH : Keys::SedimentB);

                    if (it.Index == 0u)
                    {
                        pass.BindFrameStart("IceSrcIn", Keys::IceH);
                    }
                    else
                    {
                        pass.Bind("IceSrcIn", even ? Keys::IceH : Keys::IceB);
                    }

                    pass.Bind("BedrockDstRW", even ? Keys::BedrockB : Keys::BedrockH, loom::AccessModifier::WriteOnly);
                    pass.Bind("SedimentDstRW", even ? Keys::SedimentB : Keys::SedimentH, loom::AccessModifier::WriteOnly);
                    pass.Bind("IceDstRW", even ? Keys::IceB : Keys::IceH, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.Width, cfg.Height, 1);
                };
                seq.AddIterated(makeKey("Erosion.Pass.Glacial"),
                                static_cast<uint32_t>(cfg.GlacialPasses),
                                k_Trigger,
                                k_Queue,
                                glacialPass);
            }
        };

        graph.AddSequence(Keys::MainSequence, buildSequence);
    }
}
