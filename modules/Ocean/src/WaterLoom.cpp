#include "WaterLoom.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "ResourceFlags.hpp"
#include "SequenceBuilder.hpp"

namespace ocean
{
    namespace
    {
        namespace host = ocean_water_shaders::OceanDeferred;

        constexpr loom::ResourceKey<loom::Image> GBufferNormalSigmaFiltered{ "Ocean.Water.GBufferNormalSigmaFiltered" };
        constexpr loom::ResourceKey<loom::Image> HdrLighting{ "Ocean.Water.HdrLighting" };

        constexpr loom::SequenceKey DeferredSequence{ "Ocean.Water.Sequence" };
        constexpr loom::AnchorKey DeferredDoneAnchor{ "Ocean.Water.Done" };

        constexpr loom::PassKey SpecularAaPass{ "Ocean.Water.SpecularAa" };
        constexpr loom::PassKey DeferredLightingPass{ "Ocean.Water.Lighting" };

        constexpr loom::ParamsKey<HostSpecularAaParams> SpecularAaParams{ "Ocean.Water.SpecularAaParams" };
        constexpr loom::ParamsKey<HostDeferredLightingParams> DeferredLightingParams{ "Ocean.Water.LightingParams" };

        [[nodiscard]] constexpr loom::ImageDeclaration TargetImage(loom::ResourceKey<loom::Image> key,
                                                                   loom::FrameTargetKey extent_target,
                                                                   float scale,
                                                                   lodestone::TextureFormat format) noexcept;
    }

    void OceanWaterGraph::Declare(loom::GraphBuilder& graph, const OceanWaterDeclaration& declaration)
    {
        if (declaration.SpecularAa == DeferredSpecularAaMode::Enabled)
        {
            graph.Declare(TargetImage(GBufferNormalSigmaFiltered,
                                      declaration.ExtentTarget,
                                      1.0f,
                                      lodestone::TextureFormat::RGBA16Float));
        }

        graph.Declare(TargetImage(HdrLighting,
                                  declaration.ExtentTarget,
                                  1.0f,
                                  lodestone::TextureFormat::RGBA16Float));

        const auto deferredSequence = [&declaration](loom::SequenceBuilder& sequence)
        {
            if (declaration.AfterSurface.has_value())
            {
                sequence.After(*declaration.AfterSurface);
            }

            if (declaration.AfterEnvironment.has_value())
            {
                sequence.After(*declaration.AfterEnvironment);
            }

            if (declaration.SpecularAa == DeferredSpecularAaMode::Enabled)
            {
                const auto specularAa = [&declaration](loom::DispatchBuilder& pass)
                {
                    namespace entryPoint = host::OceanSpecularAaCS;
                    pass.Shader("OceanDeferred", "OceanSpecularAaCS");
                    pass.Bind(entryPoint::Frame, declaration.FrameConstants);
                    pass.Bind(entryPoint::GBufferNormalSigmaIn, declaration.GBufferNormalSigma);
                    pass.Bind(entryPoint::GBufferNormalSigmaOut,
                              GBufferNormalSigmaFiltered,
                              loom::AccessModifier::WriteOnly);
                    pass.Params(SpecularAaParams);
                    pass.DispatchThreadsOver(GBufferNormalSigmaFiltered);
                };

                sequence.AddDispatch(SpecularAaPass,
                                     loom::RunPolicy::EveryFrame,
                                     loom::QueueAffinity::Graphics,
                                     specularAa);
            }

            const auto deferredLighting = [&declaration](loom::DispatchBuilder& pass)
            {
                namespace entryPoint = host::OceanDeferredLightingCS;
                const loom::ResourceKey<loom::Image> normalSigmaKey =
                    (declaration.SpecularAa == DeferredSpecularAaMode::Enabled)
                        ? GBufferNormalSigmaFiltered
                        : declaration.GBufferNormalSigma;

                pass.Shader("OceanDeferred", "OceanDeferredLightingCS");
                pass.Bind(entryPoint::View, declaration.ViewParams);
                pass.Bind(entryPoint::Frame, declaration.FrameConstants);
                pass.Bind(entryPoint::DeferredAtmosphereParams, declaration.AtmosphereParams);
                pass.Bind(entryPoint::GBufferNormalSigmaFiltered, normalSigmaKey);
                pass.Bind(entryPoint::GBufferFoamSss, declaration.GBufferFoamSss);
                pass.Bind(entryPoint::GBufferMotionFoam, declaration.GBufferMotionFoam);
                pass.Bind(entryPoint::SceneDepthTexture, declaration.SceneDepth);
                pass.Bind(entryPoint::OpaqueDepthTexture, declaration.OpaqueDepth);
                pass.Bind(entryPoint::OpaqueColorTexture, declaration.OpaqueColor);
                pass.Bind(entryPoint::SkyDomeTexture, declaration.SkyDome);
                pass.Bind(entryPoint::SkyDomeSampler, declaration.SkyDomeSampler);

                if (declaration.HistoryBinding == DeferredHistoryBinding::PreviousFrame)
                {
                    pass.BindPrevious(entryPoint::HistoryColorTexture, declaration.HistoryColor);
                }
                else
                {
                    pass.Bind(entryPoint::HistoryColorTexture, declaration.HistoryColor);
                }

                pass.Bind(entryPoint::LinearClampSampler, declaration.LinearClampSampler);
                pass.Bind(entryPoint::PointClampSampler, declaration.PointClampSampler);
                pass.Bind(entryPoint::DeferredSkyViewLut, declaration.SkyViewLut);
                pass.Bind(entryPoint::DeferredAerialPerspectiveLut, declaration.AerialPerspectiveLut);
                pass.Bind(entryPoint::DeferredAtmosphereLighting, declaration.AtmosphereLighting);
                pass.Bind(entryPoint::AtmosphereLinearSampler, declaration.AtmosphereLinearSampler);
                pass.Bind(entryPoint::HdrLightingOutput, HdrLighting, loom::AccessModifier::WriteOnly);
                pass.Params(DeferredLightingParams);
                pass.DispatchThreadsOver(HdrLighting);
            };

            sequence.AddDispatch(DeferredLightingPass,
                                 loom::RunPolicy::EveryFrame,
                                 loom::QueueAffinity::Graphics,
                                 deferredLighting);

            sequence.ExposeAnchor(DeferredDoneAnchor);
        };

        graph.AddSequence(DeferredSequence, deferredSequence);
    }

    loom::ResourceKey<loom::Image> OceanWaterGraph::GBufferNormalSigmaFilteredKey() noexcept
    {
        return GBufferNormalSigmaFiltered;
    }

    loom::ResourceKey<loom::Image> OceanWaterGraph::HdrLightingKey() noexcept
    {
        return HdrLighting;
    }

    loom::ParamsKey<HostSpecularAaParams> OceanWaterGraph::SpecularAaParamsKey() noexcept
    {
        return SpecularAaParams;
    }

    loom::ParamsKey<HostDeferredLightingParams> OceanWaterGraph::DeferredLightingParamsKey() noexcept
    {
        return DeferredLightingParams;
    }

    loom::PassKey OceanWaterGraph::SpecularAaPassKey() noexcept
    {
        return SpecularAaPass;
    }

    loom::PassKey OceanWaterGraph::DeferredLightingPassKey() noexcept
    {
        return DeferredLightingPass;
    }

    loom::AnchorKey OceanWaterGraph::GetAnchor() noexcept
    {
        return DeferredDoneAnchor;
    }

    namespace
    {
        constexpr loom::ImageDeclaration TargetImage(loom::ResourceKey<loom::Image> key,
                                                     loom::FrameTargetKey extent_target,
                                                     float scale,
                                                     lodestone::TextureFormat format) noexcept
        {
            return loom::ImageDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Frame,
                .Format = format,
                .Extent = loom::ExtentSource::OfTarget(extent_target, scale),
                .Mips = loom::MipSource::One(),
                .Layers = loom::LayerSource::Fixed(1),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            };
        }
    }
}
