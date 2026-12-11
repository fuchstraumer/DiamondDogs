#pragma once
#ifndef OCEAN_FFT_LOOM_TEMPORAL_LOOM_HPP
#define OCEAN_FFT_LOOM_TEMPORAL_LOOM_HPP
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
    using HostTaaParams =
        scene_deferred_shaders::OceanDeferred::OceanTaaResolveCS::Params<scene_deferred_shaders::CookProfile::Spirv>;
    using HostAutoExposureParams =
        scene_deferred_shaders::OceanDeferred::OceanAutoExposureCS::Params<scene_deferred_shaders::CookProfile::Spirv>;
    using HostExposureReduceParams =
        scene_deferred_shaders::OceanDeferred::OceanExposureReduceCS::Params<scene_deferred_shaders::CookProfile::Spirv>;

    enum class TemporalTaaMode : uint8_t
    {
        Invalid = 0,
        Disabled = 1,
        Enabled = 2,
    };

    enum class TemporalAutoExposureMode : uint8_t
    {
        Invalid = 0,
        Disabled = 1,
        Enabled = 2,
    };

    enum class TemporalAutoExposureWaveOps : uint8_t
    {
        Invalid = 0,
        Disabled = 1,
        Enabled = 2,
    };

    struct OceanTemporalDeclaration
    {
        loom::FrameTargetKey ExtentTarget;
        loom::ResourceKey<loom::Buffer> FrameConstants;
        loom::ResourceKey<loom::Image> HdrLighting;
        loom::ResourceKey<loom::Image> GBufferMotionFoam;
        loom::ResourceKey<loom::Sampler> LinearClampSampler;
        std::optional<loom::AnchorKey> AfterDeferred{ std::nullopt };
        TemporalTaaMode Taa{ TemporalTaaMode::Enabled };
        TemporalAutoExposureMode AutoExposure{ TemporalAutoExposureMode::Enabled };
        TemporalAutoExposureWaveOps WaveOps{ TemporalAutoExposureWaveOps::Enabled };
    };

    // Declares the temporal post-lighting compute sequence: optional Karis-weighted YCoCg TAA resolve with a
    // HistoryDepth = 1 persistent history ring (also read by DeferredLoom SSR via BindPrevious) and optional
    // two-stage log2 luminance auto-exposure (per-tile partial sums, then one group adapts) with an in-place
    // persistent adaptation state buffer.
    class OceanTemporalGraph
    {
    public:
        static void Declare(loom::GraphBuilder& graph, const OceanTemporalDeclaration& declaration);

        [[nodiscard]] static loom::ResourceKey<loom::Image> HdrResolvedKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> HdrHistoryKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Buffer> ExposureStateKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Buffer> CompositeExposureEvKey() noexcept;

        [[nodiscard]] static loom::ParamsKey<HostTaaParams> TaaParamsKey() noexcept;
        [[nodiscard]] static loom::ParamsKey<HostAutoExposureParams> AutoExposureParamsKey() noexcept;
        [[nodiscard]] static loom::ParamsKey<HostExposureReduceParams> ExposureReduceParamsKey() noexcept;

        [[nodiscard]] static loom::PassKey TaaResolvePassKey() noexcept;
        [[nodiscard]] static loom::PassKey AutoExposurePassKey() noexcept;
        [[nodiscard]] static loom::PassKey ExposureReducePassKey() noexcept;
        [[nodiscard]] static loom::AnchorKey GetAnchor() noexcept;
    };
}

#endif // !OCEAN_FFT_LOOM_TEMPORAL_LOOM_HPP
