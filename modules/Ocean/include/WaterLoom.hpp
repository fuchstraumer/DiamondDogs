#pragma once
#ifndef OCEAN_WATER_LOOM_HPP
#define OCEAN_WATER_LOOM_HPP
#include "LoomKeys.hpp"
#include "OceanWater.host.hpp"
#include <cstdint>
#include <optional>

namespace loom
{
    class GraphBuilder;
}

namespace ocean
{
    using HostSpecularAaParams =
        ocean_water_shaders::OceanDeferred::OceanSpecularAaCS::Params<ocean_water_shaders::CookProfile::Spirv>;
    using HostDeferredLightingParams =
        ocean_water_shaders::OceanDeferred::OceanDeferredLightingCS::Params<ocean_water_shaders::CookProfile::Spirv>;

    enum class DeferredSpecularAaMode : uint8_t
    {
        Invalid = 0,
        Enabled = 1,
        Disabled = 2,
    };

    enum class DeferredHistoryBinding : uint8_t
    {
        Invalid = 0,
        Current = 1,
        PreviousFrame = 2,
    };

    struct OceanWaterDeclaration
    {
        loom::FrameTargetKey ExtentTarget;
        loom::ResourceKey<loom::Buffer> ViewParams;
        loom::ResourceKey<loom::Buffer> FrameConstants;
        loom::ResourceKey<loom::Buffer> AtmosphereParams;
        loom::ResourceKey<loom::Image> GBufferNormalSigma;
        loom::ResourceKey<loom::Image> GBufferFoamSss;
        loom::ResourceKey<loom::Image> GBufferMotionFoam;
        // SceneDeferred: the scene depth after the water draw, the opaque depth from before it, and the lit opaque colour
        loom::ResourceKey<loom::Image> SceneDepth;
        loom::ResourceKey<loom::Image> OpaqueDepth;
        loom::ResourceKey<loom::Image> OpaqueColor;
        loom::ResourceKey<loom::Image> SkyDome;
        loom::ResourceKey<loom::Image> HistoryColor;
        loom::ResourceKey<loom::Image> SkyViewLut;
        loom::ResourceKey<loom::Image> AerialPerspectiveLut;
        loom::ResourceKey<loom::Buffer> AtmosphereLighting;
        loom::ResourceKey<loom::Sampler> SkyDomeSampler;
        loom::ResourceKey<loom::Sampler> LinearClampSampler;
        loom::ResourceKey<loom::Sampler> PointClampSampler;
        loom::ResourceKey<loom::Sampler> AtmosphereLinearSampler;
        std::optional<loom::AnchorKey> AfterSurface;
        std::optional<loom::AnchorKey> AfterEnvironment;
        DeferredSpecularAaMode SpecularAa{ DeferredSpecularAaMode::Enabled };
        DeferredHistoryBinding HistoryBinding{ DeferredHistoryBinding::PreviousFrame };
    };

    // Declares the ocean water layer, after the opaque scene is lit: the optional Toksvig/Kaplanyan specular AA normal
    // filter, then the water lighting pass (refraction of the opaque colour, SSR, EON foam, sky and atmosphere) into
    // an HDR RGBA16Float target. Pixels with no water copy the opaque colour.
    class OceanWaterGraph
    {
    public:
        static void Declare(loom::GraphBuilder& graph, const OceanWaterDeclaration& declaration);

        [[nodiscard]] static loom::ResourceKey<loom::Image> GBufferNormalSigmaFilteredKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> HdrLightingKey() noexcept;

        [[nodiscard]] static loom::ParamsKey<HostSpecularAaParams> SpecularAaParamsKey() noexcept;
        [[nodiscard]] static loom::ParamsKey<HostDeferredLightingParams> DeferredLightingParamsKey() noexcept;

        [[nodiscard]] static loom::PassKey SpecularAaPassKey() noexcept;
        [[nodiscard]] static loom::PassKey DeferredLightingPassKey() noexcept;
        [[nodiscard]] static loom::AnchorKey GetAnchor() noexcept;
    };
}

#endif // !OCEAN_WATER_LOOM_HPP
