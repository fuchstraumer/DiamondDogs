#pragma once
#ifndef OCEAN_FFT_LOOM_DEFERRED_LOOM_HPP
#define OCEAN_FFT_LOOM_DEFERRED_LOOM_HPP
#include "LoomKeys.hpp"
#include "SceneDeferred.host.hpp"
#include <cstdint>
#include <optional>

namespace loom
{
    class GraphBuilder;
}

namespace ocean
{
    using HostSpecularAaParams =
        scene_deferred_shaders::OceanDeferred::OceanSpecularAaCS::Params<scene_deferred_shaders::CookProfile::Spirv>;
    using HostHiZParams =
        scene_deferred_shaders::OceanDeferred::OceanHiZDownsampleCS::Params<scene_deferred_shaders::CookProfile::Spirv>;
    using HostDeferredLightingParams =
        scene_deferred_shaders::OceanDeferred::OceanDeferredLightingCS::Params<scene_deferred_shaders::CookProfile::Spirv>;

    enum class DeferredSpecularAaMode : uint8_t
    {
        Invalid = 0,
        Disabled = 1,
        Enabled = 2,
    };

    enum class DeferredHiZMode : uint8_t
    {
        Invalid = 0,
        Disabled = 1,
        Enabled = 2,
    };

    enum class DeferredHistoryBinding : uint8_t
    {
        Invalid = 0,
        Current = 1,
        PreviousFrame = 2,
    };

    struct OceanDeferredDeclaration
    {
        loom::FrameTargetKey ExtentTarget;
        loom::ResourceKey<loom::Buffer> ViewParams;
        loom::ResourceKey<loom::Buffer> FrameConstants;
        loom::ResourceKey<loom::Buffer> AtmosphereParams;
        loom::ResourceKey<loom::Image> GBufferNormalSigma;
        loom::ResourceKey<loom::Image> GBufferFoamSss;
        loom::ResourceKey<loom::Image> GBufferMotionFoam;
        loom::ResourceKey<loom::Image> OceanDepth;
        loom::ResourceKey<loom::Image> SeabedColor;
        loom::ResourceKey<loom::Image> SeabedDepth;
        loom::ResourceKey<loom::Image> SkyDome;
        loom::ResourceKey<loom::Image> HistoryColor;
        loom::ResourceKey<loom::Image> TransmittanceLut;
        loom::ResourceKey<loom::Image> SkyViewLut;
        loom::ResourceKey<loom::Image> AerialPerspectiveLut;
        loom::ResourceKey<loom::Buffer> AtmosphereLighting;
        loom::ResourceKey<loom::Sampler> SkyDomeSampler;
        loom::ResourceKey<loom::Sampler> LinearClampSampler;
        loom::ResourceKey<loom::Sampler> PointClampSampler;
        loom::ResourceKey<loom::Sampler> AtmosphereLinearSampler;
        std::optional<loom::AnchorKey> AfterSurface{ std::nullopt };
        std::optional<loom::AnchorKey> AfterEnvironment{ std::nullopt };
        DeferredSpecularAaMode SpecularAa{ DeferredSpecularAaMode::Enabled };
        DeferredHiZMode HiZ{ DeferredHiZMode::Enabled };
        DeferredHistoryBinding HistoryBinding{ DeferredHistoryBinding::PreviousFrame };
    };

    // Declares the deferred ocean compute sequence: optional Toksvig/Kaplanyan specular AA normal filter, optional
    // half-resolution reverse-Z Hi-Z downsample, and the deferred ocean lighting pass (dual-depth refraction, SSR,
    // EON foam, and sky/atmosphere lighting) into an HDR RGBA16Float target.
    class OceanDeferredGraph
    {
    public:
        static void Declare(loom::GraphBuilder& graph, const OceanDeferredDeclaration& declaration);

        [[nodiscard]] static loom::ResourceKey<loom::Image> GBufferNormalSigmaFilteredKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> HiZDepthKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> HdrLightingKey() noexcept;

        [[nodiscard]] static loom::ParamsKey<HostSpecularAaParams> SpecularAaParamsKey() noexcept;
        [[nodiscard]] static loom::ParamsKey<HostHiZParams> HiZParamsKey() noexcept;
        [[nodiscard]] static loom::ParamsKey<HostDeferredLightingParams> DeferredLightingParamsKey() noexcept;

        [[nodiscard]] static loom::PassKey SpecularAaPassKey() noexcept;
        [[nodiscard]] static loom::PassKey HiZDownsamplePassKey() noexcept;
        [[nodiscard]] static loom::PassKey DeferredLightingPassKey() noexcept;
        [[nodiscard]] static loom::AnchorKey GetAnchor() noexcept;
    };
}

#endif // !OCEAN_FFT_LOOM_DEFERRED_LOOM_HPP
