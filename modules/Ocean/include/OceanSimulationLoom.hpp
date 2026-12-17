#pragma once
#ifndef OCEAN_FFT_LOOM_OCEAN_SIMULATION_LOOM_HPP
#define OCEAN_FFT_LOOM_OCEAN_SIMULATION_LOOM_HPP
#include "GpuPyramidLoom.hpp"
#include "LoomKeys.hpp"
#include "Ocean.host.hpp"
#include <cstdint>

namespace loom
{
    class GraphBuilder;
}

namespace pyramid
{
    class MipGenerator;
}

namespace ocean
{
    using HostTickRowsParams =
        ocean_shaders::OceanFft::OceanTickRowsCS::Params<ocean_shaders::CookProfile::Spirv>;
    using HostColumnsResolveParams =
        ocean_shaders::OceanFft::OceanColumnsResolveCS::Params<ocean_shaders::CookProfile::Spirv>;
    using HostFoamStepParams =
        ocean_shaders::OceanRender::OceanFoamStepCS::Params<ocean_shaders::CookProfile::Spirv>;

    enum class FoamMode : uint8_t
    {
        Invalid = 0,
        Off = 1,
        On = 2,
    };

    /** @brief Owns the three GpuPyramid mip chains for the cascade outputs. Must outlive the compiled Loom graph. */
    struct OceanSimulationMipChains
    {
        pyramid::LoomMipChain Displacement;
        pyramid::LoomMipChain Derivatives;
        pyramid::LoomMipChain Whitecaps;

        explicit OceanSimulationMipChains(const pyramid::MipGenerator& generator) noexcept;
    };

    struct OceanSimulationDeclaration
    {
        loom::ResourceKey<loom::Buffer> CascadeParams;
        loom::ResourceKey<loom::Buffer> SpectrumParams;
        loom::ResourceKey<loom::Image> NormalizationLut;
        loom::ResourceKey<loom::Buffer> ViewParams;
        loom::ResourceKey<loom::Buffer> FrameParams;
        loom::ResourceKey<loom::Image> SeaStateMask;
        loom::AnchorKey AfterSeaStateMask;
        loom::ResourceKey<loom::Sampler> OceanSampler;
        OceanSimulationMipChains* MipChains{ nullptr };
        int32_t IfftSize{ 512 };
        FoamMode Foam{ FoamMode::Invalid };
        int32_t FoamResolution{ 1024 };
    };

    // Declares the ocean FFT simulation, its cascade mip chains, and the optional persistent foam step as one Loom
    // sequence. Modeled on QuadtreeCDLOD: stateless declaration builder with keys for downstream passes.
    class OceanSimulationGraph
    {
    public:
        static void Declare(loom::GraphBuilder& graph, const OceanSimulationDeclaration& declaration);

        [[nodiscard]] static loom::ResourceKey<loom::Image> DisplacementKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> DerivativesKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> WhitecapsKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> FoamClipmapKey() noexcept;

        [[nodiscard]] static loom::ParamsKey<HostTickRowsParams> TickRowsParamsKey() noexcept;
        [[nodiscard]] static loom::ParamsKey<HostColumnsResolveParams> ColumnsResolveParamsKey() noexcept;
        [[nodiscard]] static loom::ParamsKey<HostFoamStepParams> FoamStepParamsKey() noexcept;

        [[nodiscard]] static loom::PassKey FoamStepPassKey() noexcept;
        [[nodiscard]] static loom::AnchorKey GetAnchor() noexcept;
    };
}

#endif // !OCEAN_FFT_LOOM_OCEAN_SIMULATION_LOOM_HPP
