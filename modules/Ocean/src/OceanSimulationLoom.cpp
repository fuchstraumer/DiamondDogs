#include "OceanSimulationLoom.hpp"
#include "Declarations.hpp"
#include "GpuPyramidLoom.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "Ocean.host.hpp"
#include "PassBuilders.hpp"
#include "ResourceFlags.hpp"
#include "ResourceTypes.hpp"
#include "SequenceBuilder.hpp"
#include <cstdint>

namespace ocean
{
    namespace
    {
        namespace host = ocean_shaders;

        constexpr int32_t k_CascadeCount = 5;
        constexpr int32_t k_FoamClipmapLayers = 2;

        constexpr loom::ResourceKey<loom::Buffer> WaveData{ "Ocean.WaveData" };
        constexpr loom::ResourceKey<loom::Buffer> h0K{ "Ocean.h0K" };
        constexpr loom::ResourceKey<loom::Buffer> h0KConjugate{ "Ocean.h0KConjugate" };
        constexpr loom::ResourceKey<loom::Buffer> IfftInput{ "Ocean.IfftInput" };

        constexpr loom::ResourceKey<loom::Image> Displacement{ "Ocean.Displacement" };
        constexpr loom::ResourceKey<loom::Image> Derivatives{ "Ocean.Derivatives" };
        constexpr loom::ResourceKey<loom::Image> Whitecaps{ "Ocean.Whitecaps" };
        constexpr loom::ResourceKey<loom::Image> FoamClipmap{ "Ocean.FoamClipmap" };
        constexpr loom::ResourceKey<loom::Sampler> NormalizationSampler{ "Ocean.NormalizationSampler" };

        constexpr loom::SequenceKey SimSequence{ "Ocean.SimSequence" };
        constexpr loom::AnchorKey SimDoneAnchor{ "Ocean.SimDoneAnchor" };


        
        constexpr loom::PassKey SpectrumInitPass{ "Ocean.SpectrumInit" };
        constexpr loom::PassKey SpectrumConjugatePass{ "Ocean.SpectrumConjugate" };
        constexpr loom::PassKey TickRowsPass{ "Ocean.TickRows" };
        constexpr loom::PassKey ColumnsResolvePass{ "Ocean.ColumnsResolve" };
        constexpr loom::PassKey DisplacementMipsPass{ "Ocean.DisplacementMips" };
        constexpr loom::PassKey DerivativesMipsPass{ "Ocean.DerivativesMips" };
        constexpr loom::PassKey WhitecapsMipsPass{ "Ocean.WhitecapsMips" };
        constexpr loom::PassKey FoamStepPass{ "Ocean.FoamStep" };

        constexpr loom::ParamsKey<HostTickRowsParams> TickRowsParams{ "Ocean.TickRowsParams" };
        constexpr loom::ParamsKey<HostColumnsResolveParams> ColumnsResolveParams{ "Ocean.ColumnsResolveParams" };
        constexpr loom::ParamsKey<HostFoamStepParams> FoamStepParams{ "Ocean.FoamStepParams" };

        [[nodiscard]] constexpr loom::BufferDeclaration ShaderSizedBuffer(loom::ResourceKey<loom::Buffer> key,
                                                                          loom::ResourceLifetime lifetime) noexcept;
        [[nodiscard]] constexpr loom::ImageDeclaration CascadeImage(loom::ResourceKey<loom::Image> key) noexcept;
        [[nodiscard]] constexpr loom::ImageDeclaration FoamClipmapDeclaration(int32_t resolution) noexcept;
    }

    OceanSimulationMipChains::OceanSimulationMipChains(const pyramid::MipGenerator& generator) noexcept :
        Displacement{ generator, OceanSimulationGraph::DisplacementKey() },
        Derivatives{ generator, OceanSimulationGraph::DerivativesKey() },
        Whitecaps{ generator, OceanSimulationGraph::WhitecapsKey() }
    {
    }

    void OceanSimulationGraph::Declare(loom::GraphBuilder& graph, const OceanSimulationDeclaration& declaration)
    {
        graph.Pin("IFFT_SIZE", loom::AxisValue::Unsigned(static_cast<uint32_t>(declaration.IfftSize)));

        graph.Declare(ShaderSizedBuffer(WaveData, loom::ResourceLifetime::Persistent));
        graph.Declare(ShaderSizedBuffer(h0K, loom::ResourceLifetime::Persistent));
        graph.Declare(ShaderSizedBuffer(h0KConjugate, loom::ResourceLifetime::Persistent));
        graph.Declare(ShaderSizedBuffer(IfftInput, loom::ResourceLifetime::Frame));

        graph.Declare(CascadeImage(Displacement));
        graph.Declare(CascadeImage(Derivatives));
        graph.Declare(CascadeImage(Whitecaps));

        SamplerCreateInfo lutSampler{};
        lutSampler.AddressU = SamplerCreateInfo::AddressMode::ClampToEdge;
        lutSampler.AddressV = SamplerCreateInfo::AddressMode::ClampToEdge;
        lutSampler.AddressW = SamplerCreateInfo::AddressMode::ClampToEdge;
        lutSampler.Name = "Ocean.NormalizationSampler";
        graph.Declare(loom::SamplerDeclaration{ .Key = NormalizationSampler, .CreateInfo = lutSampler });

        if (declaration.Foam == FoamMode::On)
        {
            graph.Declare(FoamClipmapDeclaration(declaration.FoamResolution));
        }

        const auto simulationSequence = [&declaration](loom::SequenceBuilder& sequence)
        {
            if (!declaration.AfterSeaStateMask.Name.empty())
            {
                sequence.After(declaration.AfterSeaStateMask);
            }

            const auto spectrumInit = [&declaration](loom::DispatchBuilder& pass)
            {
                namespace entryPoint = host::OceanFft::SpectrumInitCS;
                pass.Shader("OceanFft", "SpectrumInitCS");
                pass.Bind(entryPoint::CascadeParams, declaration.CascadeParams);
                pass.Bind(entryPoint::SpectrumParams, declaration.SpectrumParams);
                pass.Bind(entryPoint::normTexture, declaration.NormalizationLut);
                pass.Bind(entryPoint::normSampler, NormalizationSampler);
                pass.Bind(entryPoint::WaveData, WaveData, loom::AccessModifier::WriteOnly);
                pass.Bind(entryPoint::h0K, h0K, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(declaration.IfftSize, declaration.IfftSize, k_CascadeCount);
            };

            sequence.AddDispatch(SpectrumInitPass,
                                 loom::RunPolicy::WhenInputsChange,
                                 loom::QueueAffinity::Graphics,
                                 spectrumInit);

            const auto spectrumConjugate = [&declaration](loom::DispatchBuilder& pass)
            {
                namespace entryPoint = host::OceanFft::SpectrumConjugateCS;
                pass.Shader("OceanFft", "SpectrumConjugateCS");
                pass.Bind(entryPoint::CascadeParams, declaration.CascadeParams);
                pass.Bind(entryPoint::h0K, h0K, loom::AccessModifier::ReadOnly);
                pass.Bind(entryPoint::h0KConjugate, h0KConjugate, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(declaration.IfftSize, declaration.IfftSize, k_CascadeCount);
            };

            sequence.AddDispatch(SpectrumConjugatePass,
                                 loom::RunPolicy::WhenInputsChange,
                                 loom::QueueAffinity::Graphics,
                                 spectrumConjugate);

            const auto tickRows = [&declaration](loom::DispatchBuilder& pass)
            {
                namespace entryPoint = host::OceanFft::OceanTickRowsCS;
                pass.Shader("OceanFft", "OceanTickRowsCS");
                pass.Bind(entryPoint::CascadeParams, declaration.CascadeParams);
                pass.Bind(entryPoint::WaveData, WaveData, loom::AccessModifier::ReadOnly);
                pass.Bind(entryPoint::h0K, h0K, loom::AccessModifier::ReadOnly);
                pass.Bind(entryPoint::h0KConjugate, h0KConjugate, loom::AccessModifier::ReadOnly);
                pass.Bind(entryPoint::IfftInput, IfftInput, loom::AccessModifier::WriteOnly);
                pass.Params(TickRowsParams);
                pass.DispatchThreads(1, declaration.IfftSize / 4, k_CascadeCount);
            };

            sequence.AddDispatch(TickRowsPass,
                                 loom::RunPolicy::EveryFrame,
                                 loom::QueueAffinity::Graphics,
                                 tickRows);

            const auto columnsResolve = [&declaration](loom::DispatchBuilder& pass)
            {
                namespace entryPoint = host::OceanFft::OceanColumnsResolveCS;
                pass.Shader("OceanFft", "OceanColumnsResolveCS");
                pass.Bind(entryPoint::Derivatives, Derivatives, loom::AccessModifier::WriteOnly);
                pass.Bind(entryPoint::Displacement, Displacement, loom::AccessModifier::WriteOnly);
                pass.Bind(entryPoint::IfftInput, IfftInput, loom::AccessModifier::ReadOnly);
                pass.Bind(entryPoint::Whitecaps, Whitecaps, loom::AccessModifier::WriteOnly);
                pass.Params(ColumnsResolveParams);
                pass.DispatchThreads(1, declaration.IfftSize / 4, k_CascadeCount);
            };

            sequence.AddDispatch(ColumnsResolvePass,
                                 loom::RunPolicy::EveryFrame,
                                 loom::QueueAffinity::Graphics,
                                 columnsResolve);

            if (declaration.MipChains != nullptr)
            {
                pyramid::AddMipChain(sequence,
                                     DisplacementMipsPass,
                                     loom::RunPolicy::EveryFrame,
                                     declaration.MipChains->Displacement);
                pyramid::AddMipChain(sequence,
                                     DerivativesMipsPass,
                                     loom::RunPolicy::EveryFrame,
                                     declaration.MipChains->Derivatives);
                pyramid::AddMipChain(sequence,
                                     WhitecapsMipsPass,
                                     loom::RunPolicy::EveryFrame,
                                     declaration.MipChains->Whitecaps);
            }

            if (declaration.Foam == FoamMode::On)
            {
                const auto foamStep = [&declaration](loom::DispatchBuilder& pass)
                {
                    namespace entryPoint = host::OceanRender::OceanFoamStepCS;
                    pass.Shader("OceanRender", "OceanFoamStepCS");
                    pass.Bind(entryPoint::View, declaration.ViewParams);
                    pass.Bind(entryPoint::Frame, declaration.FrameParams);
                    pass.Bind(entryPoint::SeaStateMask, declaration.SeaStateMask, loom::AccessModifier::ReadOnly);
                    pass.Bind(entryPoint::Displacement, Displacement, loom::AccessModifier::ReadOnly);
                    pass.Bind(entryPoint::Derivatives, Derivatives, loom::AccessModifier::ReadOnly);
                    pass.Bind(entryPoint::Whitecaps, Whitecaps, loom::AccessModifier::ReadOnly);
                    pass.Bind(entryPoint::OceanSampler, declaration.OceanSampler);
                    pass.BindPrevious(entryPoint::FoamClipmapPrevious, FoamClipmap);
                    pass.Bind(entryPoint::FoamClipmapStorage, FoamClipmap, loom::AccessModifier::WriteOnly);
                    pass.Params(FoamStepParams);
                    pass.DispatchThreads(declaration.FoamResolution, declaration.FoamResolution, k_FoamClipmapLayers);
                };

                sequence.AddDispatch(FoamStepPass,
                                     loom::RunPolicy::EveryFrame,
                                     loom::QueueAffinity::Graphics,
                                     foamStep);
            }

            sequence.ExposeAnchor(SimDoneAnchor);
        };

        graph.AddSequence(SimSequence, simulationSequence);
    }

    loom::ResourceKey<loom::Image> OceanSimulationGraph::DisplacementKey() noexcept
    {
        return Displacement;
    }

    loom::ResourceKey<loom::Image> OceanSimulationGraph::DerivativesKey() noexcept
    {
        return Derivatives;
    }

    loom::ResourceKey<loom::Image> OceanSimulationGraph::WhitecapsKey() noexcept
    {
        return Whitecaps;
    }

    loom::ResourceKey<loom::Image> OceanSimulationGraph::FoamClipmapKey() noexcept
    {
        return FoamClipmap;
    }

    loom::ParamsKey<HostTickRowsParams> OceanSimulationGraph::TickRowsParamsKey() noexcept
    {
        return TickRowsParams;
    }

    loom::ParamsKey<HostColumnsResolveParams> OceanSimulationGraph::ColumnsResolveParamsKey() noexcept
    {
        return ColumnsResolveParams;
    }

    loom::ParamsKey<HostFoamStepParams> OceanSimulationGraph::FoamStepParamsKey() noexcept
    {
        return FoamStepParams;
    }

    loom::PassKey OceanSimulationGraph::FoamStepPassKey() noexcept
    {
        return FoamStepPass;
    }

    loom::AnchorKey OceanSimulationGraph::GetAnchor() noexcept
    {
        return SimDoneAnchor;
    }

    namespace
    {
        constexpr loom::BufferDeclaration ShaderSizedBuffer(loom::ResourceKey<loom::Buffer> key,
                                                            loom::ResourceLifetime lifetime) noexcept
        {
            return loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = lifetime,
                .Size = loom::SizeSource::Derived(),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            };
        }

        constexpr loom::ImageDeclaration CascadeImage(loom::ResourceKey<loom::Image> key) noexcept
        {
            return loom::ImageDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Persistent,
                .Format = lodestone::TextureFormat::RGBA16Float,
                .Extent = loom::ExtentSource::Derived(),
                .Mips = loom::MipSource::Full(),
                .Layers = loom::LayerSource::Derived(),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            };
        }

        constexpr loom::ImageDeclaration FoamClipmapDeclaration(int32_t resolution) noexcept
        {
            return loom::ImageDeclaration
            {
                .Key = FoamClipmap,
                .Lifetime = loom::ResourceLifetime::Persistent,
                .Format = lodestone::TextureFormat::RG16Float,
                .Extent = loom::ExtentSource::Fixed(resolution, resolution, 1),
                .Mips = loom::MipSource::One(),
                .Layers = loom::LayerSource::Fixed(k_FoamClipmapLayers),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 1,
                .NoHistoryAction = loom::OnNoHistory::Clear,
            };
        }
    }
}
