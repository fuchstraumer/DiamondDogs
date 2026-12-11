#include "TemporalLoom.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "SceneDeferred.host.hpp"
#include "PassBuilders.hpp"
#include "ResourceFlags.hpp"
#include "SequenceBuilder.hpp"
#include <cstdint>

namespace ocean
{
    namespace
    {
        namespace host = scene_deferred_shaders::OceanDeferred;

        constexpr int32_t k_AutoExposureGroupSize = 16;

        constexpr loom::ResourceKey<loom::Image> HdrResolved{ "Ocean.Temporal.HdrResolved" };
        constexpr loom::ResourceKey<loom::Image> HdrHistory{ "Ocean.Temporal.HdrHistory" };
        constexpr loom::ResourceKey<loom::Buffer> ExposureState{ "Ocean.Temporal.ExposureState" };
        constexpr loom::ResourceKey<loom::Buffer> CompositeExposureEv{ "Ocean.Temporal.CompositeExposureEv" };

        constexpr loom::SequenceKey TemporalSequence{ "Ocean.Temporal.Sequence" };
        constexpr loom::AnchorKey TemporalDoneAnchor{ "Ocean.Temporal.Done" };

        constexpr loom::PassKey TaaResolvePass{ "Ocean.Temporal.TaaResolve" };
        constexpr loom::PassKey AutoExposurePass{ "Ocean.Temporal.AutoExposure" };
        constexpr loom::PassKey ExposureReducePass{ "Ocean.Temporal.ExposureReduce" };
        constexpr loom::ResourceKey<loom::Buffer> ExposurePartials{ "Ocean.Temporal.ExposurePartials" };
        constexpr loom::ParamsKey<HostExposureReduceParams> ExposureReduceParams{ "Ocean.Temporal.ExposureReduceParams" };

        constexpr loom::ParamsKey<HostTaaParams> TaaParams{ "Ocean.Temporal.TaaParams" };
        constexpr loom::ParamsKey<HostAutoExposureParams> AutoExposureParams{ "Ocean.Temporal.AutoExposureParams" };

        [[nodiscard]] constexpr loom::ImageDeclaration HdrTargetImage(loom::ResourceKey<loom::Image> key,
                                                                      loom::FrameTargetKey extent_target,
                                                                      loom::ResourceLifetime lifetime,
                                                                      int32_t history_depth,
                                                                      loom::OnNoHistory no_history) noexcept;
        [[nodiscard]] constexpr loom::BufferDeclaration PersistentBuffer(loom::ResourceKey<loom::Buffer> key,
                                                                         loom::OnNoHistory no_history) noexcept;
    }

    void OceanTemporalGraph::Declare(loom::GraphBuilder& graph, const OceanTemporalDeclaration& declaration)
    {
        if (declaration.Taa == TemporalTaaMode::Enabled)
        {
            graph.Declare(HdrTargetImage(HdrResolved,
                                         declaration.ExtentTarget,
                                         loom::ResourceLifetime::Frame,
                                         0,
                                         loom::OnNoHistory::Invalid));
            graph.Declare(HdrTargetImage(HdrHistory,
                                         declaration.ExtentTarget,
                                         loom::ResourceLifetime::Persistent,
                                         1,
                                         loom::OnNoHistory::Clear));
        }

        if (declaration.AutoExposure == TemporalAutoExposureMode::Enabled)
        {
            graph.Declare(PersistentBuffer(CompositeExposureEv, loom::OnNoHistory::Invalid));
            graph.Declare(loom::BufferDeclaration
            {
                .Key = ExposurePartials,
                .Lifetime = loom::ResourceLifetime::Frame,
                .Size = loom::SizeSource::Derived(),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
        }

        graph.Pin("DEFERRED_USE_WAVE_OPS",
                  loom::AxisValue::Boolean(declaration.WaveOps == TemporalAutoExposureWaveOps::Enabled));

        const auto temporalSequence = [&declaration](loom::SequenceBuilder& sequence)
        {
            if (declaration.AfterDeferred.has_value())
            {
                sequence.After(*declaration.AfterDeferred);
            }

            if (declaration.Taa == TemporalTaaMode::Enabled)
            {
                const auto taaResolve = [&declaration](loom::DispatchBuilder& pass)
                {
                    namespace entryPoint = host::OceanTaaResolveCS;
                    pass.Shader("OceanDeferred", "OceanTaaResolveCS");
                    pass.Bind(entryPoint::Frame, declaration.FrameConstants);
                    pass.Bind(entryPoint::GBufferMotionFoam, declaration.GBufferMotionFoam);
                    pass.Bind(entryPoint::HdrLightingInput, declaration.HdrLighting);
                    pass.BindPrevious(entryPoint::HistoryColorTexture, HdrHistory);
                    pass.Bind(entryPoint::LinearClampSampler, declaration.LinearClampSampler);
                    pass.Bind(entryPoint::HdrResolvedOutput, HdrResolved, loom::AccessModifier::WriteOnly);
                    pass.Bind(entryPoint::NextHistoryOutput, HdrHistory, loom::AccessModifier::WriteOnly);
                    pass.Params(TaaParams);
                    pass.DispatchThreadsOver(HdrResolved);
                };

                sequence.AddDispatch(TaaResolvePass,
                                     loom::RunPolicy::EveryFrame,
                                     loom::QueueAffinity::Graphics,
                                     taaResolve);
            }

            if (declaration.AutoExposure == TemporalAutoExposureMode::Enabled)
            {
                
                const loom::ResourceKey<loom::Image> resolvedInputKey =
                    (declaration.Taa == TemporalTaaMode::Enabled)
                        ? HdrResolved
                        : declaration.HdrLighting;

                const auto exposureReduce = [resolvedInputKey](loom::DispatchBuilder& pass)
                {
                    namespace entryPoint = host::OceanExposureReduceCS;
                    pass.Shader("OceanDeferred", "OceanExposureReduceCS");
                    pass.Bind(entryPoint::HdrResolvedInput, resolvedInputKey);
                    pass.Bind(entryPoint::ExposurePartials, ExposurePartials, loom::AccessModifier::WriteOnly);
                    pass.Params(ExposureReduceParams);
                    pass.DispatchThreadsOver(resolvedInputKey);
                };

                sequence.AddDispatch(ExposureReducePass,
                                     loom::RunPolicy::EveryFrame,
                                     loom::QueueAffinity::Graphics,
                                     exposureReduce);

                const auto autoExposure = [](loom::DispatchBuilder& pass)
                {
                    namespace entryPoint = host::OceanAutoExposureCS;
                    pass.Shader("OceanDeferred", "OceanAutoExposureCS");
                    pass.Bind(entryPoint::ExposurePartials, ExposurePartials, loom::AccessModifier::ReadOnly);
                    pass.Bind(entryPoint::ExposureStateBuffer, ExposureState);
                    pass.Bind(entryPoint::CompositeExposureEv,
                              CompositeExposureEv,
                              loom::AccessModifier::WriteOnly);
                    pass.Params(AutoExposureParams);
                    pass.DispatchThreads(k_AutoExposureGroupSize, k_AutoExposureGroupSize, 1);
                };

                sequence.AddDispatch(AutoExposurePass,
                                     loom::RunPolicy::EveryFrame,
                                     loom::QueueAffinity::Graphics,
                                     autoExposure);
            }

            sequence.ExposeAnchor(TemporalDoneAnchor);
        };

        graph.AddSequence(TemporalSequence, temporalSequence);
    }

    loom::ResourceKey<loom::Image> OceanTemporalGraph::HdrResolvedKey() noexcept
    {
        return HdrResolved;
    }

    loom::ResourceKey<loom::Image> OceanTemporalGraph::HdrHistoryKey() noexcept
    {
        return HdrHistory;
    }

    loom::ResourceKey<loom::Buffer> OceanTemporalGraph::ExposureStateKey() noexcept
    {
        return ExposureState;
    }

    loom::ResourceKey<loom::Buffer> OceanTemporalGraph::CompositeExposureEvKey() noexcept
    {
        return CompositeExposureEv;
    }

    loom::ParamsKey<HostTaaParams> OceanTemporalGraph::TaaParamsKey() noexcept
    {
        return TaaParams;
    }

    loom::ParamsKey<HostAutoExposureParams> OceanTemporalGraph::AutoExposureParamsKey() noexcept
    {
        return AutoExposureParams;
    }

    loom::ParamsKey<HostExposureReduceParams> OceanTemporalGraph::ExposureReduceParamsKey() noexcept
    {
        return ExposureReduceParams;
    }

    loom::PassKey OceanTemporalGraph::ExposureReducePassKey() noexcept
    {
        return ExposureReducePass;
    }

    loom::PassKey OceanTemporalGraph::TaaResolvePassKey() noexcept
    {
        return TaaResolvePass;
    }

    loom::PassKey OceanTemporalGraph::AutoExposurePassKey() noexcept
    {
        return AutoExposurePass;
    }

    loom::AnchorKey OceanTemporalGraph::GetAnchor() noexcept
    {
        return TemporalDoneAnchor;
    }

    namespace
    {
        constexpr loom::ImageDeclaration HdrTargetImage(loom::ResourceKey<loom::Image> key,
                                                        loom::FrameTargetKey extent_target,
                                                        loom::ResourceLifetime lifetime,
                                                        int32_t history_depth,
                                                        loom::OnNoHistory no_history) noexcept
        {
            return loom::ImageDeclaration
            {
                .Key = key,
                .Lifetime = lifetime,
                .Format = lodestone::TextureFormat::RGBA16Float,
                .Extent = loom::ExtentSource::OfTarget(extent_target, 1.0f),
                .Mips = loom::MipSource::One(),
                .Layers = loom::LayerSource::Fixed(1),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = history_depth,
                .NoHistoryAction = no_history,
            };
        }

        constexpr loom::BufferDeclaration PersistentBuffer(loom::ResourceKey<loom::Buffer> key,
                                                           loom::OnNoHistory no_history) noexcept
        {
            return loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Persistent,
                .Size = loom::SizeSource::Derived(),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = no_history,
            };
        }
    }
}
