#pragma once
#ifndef DIAMOND_DOGS_SCENE_DEFERRED_LOOM_HPP
#define DIAMOND_DOGS_SCENE_DEFERRED_LOOM_HPP
#include "LoomKeys.hpp"
#include "SceneDeferred.host.hpp"
#include <optional>
#include <span>

namespace loom
{
    class GraphBuilder;
}

namespace scene
{
    // Each entry point has its own Params type, so each pass has its own key. The tile pair and the lighting pair
    // hold the same push constants (SceneTilePushConstants and SceneLightingPushConstants).
    using HostSceneClassifyParams =
        scene_deferred_shaders::SceneDeferred::SceneTileClassifyCS::Params<scene_deferred_shaders::CookProfile::Spirv>;
    using HostSceneDepthCopyParams =
        scene_deferred_shaders::SceneDeferred::SceneOpaqueDepthCopyCS::Params<scene_deferred_shaders::CookProfile::Spirv>;
    using HostSceneSkyParams =
        scene_deferred_shaders::SceneDeferred::SceneSkyCS::Params<scene_deferred_shaders::CookProfile::Spirv>;
    using HostSceneStandardParams =
        scene_deferred_shaders::SceneDeferred::SceneStandardLightingCS::Params<scene_deferred_shaders::CookProfile::Spirv>;

    struct SceneGBufferDeclaration
    {
        loom::FrameTargetKey ExtentTarget;
    };

    struct SceneLightingDeclaration
    {
        loom::FrameTargetKey ExtentTarget;
        loom::ResourceKey<loom::Buffer> AtmosphereParams;
        loom::ResourceKey<loom::Image> TransmittanceLut;
        loom::ResourceKey<loom::Image> SkyViewLut;
        loom::ResourceKey<loom::Image> AerialPerspectiveLut;
        loom::ResourceKey<loom::Buffer> AtmosphereLighting;
        loom::ResourceKey<loom::Sampler> SkyViewSampler;
        loom::ResourceKey<loom::Sampler> LinearSampler;
        std::optional<loom::AnchorKey> AfterEnvironment;
        // The anchor of each opaque producer's last pass. The application wires them: producers do not know each other.
        std::span<const loom::AnchorKey> AfterProducers;
    };

    // The shared opaque deferred scene (README). DeclareGBuffer declares the GBuffer, SceneEmissive and the scene depth,
    // and a clear pass that exposes GBufferOpenAnchor. Each opaque producer draws after that anchor. DeclareLighting
    // classifies 8x8 tiles by shading class, lights each class into SceneColor, copies the opaque depth, and exposes
    // OpaqueLitAnchor. Water and volumetric layers come after it.
    class SceneDeferredGraph
    {
    public:
        static void DeclareGBuffer(loom::GraphBuilder& graph, const SceneGBufferDeclaration& declaration);
        static void DeclareLighting(loom::GraphBuilder& graph, const SceneLightingDeclaration& declaration);

        // RT0 to RT4, as the GBuffer section of the README lists them
        [[nodiscard]] static loom::ResourceKey<loom::Image> BaseColorKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> NormalKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> MaterialKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> MotionKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> ClassKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> EmissiveKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> DepthKey() noexcept;

        [[nodiscard]] static loom::ResourceKey<loom::Image> SceneColorKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> OpaqueDepthKey() noexcept;

        [[nodiscard]] static loom::ParamsKey<HostSceneClassifyParams> ClassifyParamsKey() noexcept;
        [[nodiscard]] static loom::ParamsKey<HostSceneDepthCopyParams> DepthCopyParamsKey() noexcept;
        [[nodiscard]] static loom::ParamsKey<HostSceneSkyParams> SkyParamsKey() noexcept;
        [[nodiscard]] static loom::ParamsKey<HostSceneStandardParams> StandardParamsKey() noexcept;

        [[nodiscard]] static loom::PassKey ClearPassKey() noexcept;
        [[nodiscard]] static loom::PassKey SkyPassKey() noexcept;
        [[nodiscard]] static loom::PassKey StandardLightingPassKey() noexcept;

        [[nodiscard]] static loom::AnchorKey GBufferOpenAnchor() noexcept;
        [[nodiscard]] static loom::AnchorKey OpaqueLitAnchor() noexcept;
    };
}

#endif // !DIAMOND_DOGS_SCENE_DEFERRED_LOOM_HPP
