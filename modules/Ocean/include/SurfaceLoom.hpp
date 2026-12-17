#pragma once
#ifndef OCEAN_FFT_LOOM_SURFACE_LOOM_HPP
#define OCEAN_FFT_LOOM_SURFACE_LOOM_HPP
#include "LoomKeys.hpp"
#include <cstdint>

namespace loom
{
    class GraphBuilder;
}

namespace ocean
{
    enum class SurfaceMeshShaderMode : uint8_t
    {
        Invalid = 0,
        Disabled = 1,
        Enabled = 2,
    };

    enum class SurfaceWaveOpsMode : uint8_t
    {
        Invalid = 0,
        Auto = 1,
        Disabled = 2,
        Enabled = 3,
    };

    enum class SurfaceWireframeMode : uint8_t
    {
        Invalid = 0,
        Fill = 1,
        Wireframe = 2,
    };

    struct OceanSurfaceDeclaration
    {
        loom::FrameTargetKey ExtentTarget;
        loom::ResourceKey<loom::Buffer> ViewParams;
        loom::ResourceKey<loom::Buffer> FrameConstants;
        loom::ResourceKey<loom::Buffer> QuadtreeParams;
        loom::ResourceKey<loom::Buffer> SelectedPatches;
        loom::ResourceKey<loom::Image> Displacement;
        loom::ResourceKey<loom::Image> Derivatives;
        loom::ResourceKey<loom::Image> Whitecaps;
        loom::ResourceKey<loom::Image> FoamClipmap;
        loom::ResourceKey<loom::Image> FoamSurface;
        loom::ResourceKey<loom::Image> FoamNormal;
        // the wind sea's energy scale (OceanSeaStateMaskGraph, or a weather simulation's image)
        loom::ResourceKey<loom::Image> SeaStateMask;
        loom::ResourceKey<loom::Sampler> OceanSampler;
        // The shared scene depth and motion (SceneDeferred). The water tests against the opaque depth and writes both.
        loom::ResourceKey<loom::Image> SceneDepth;
        loom::ResourceKey<loom::Image> SceneMotion;
        // SceneDeferred's OpaqueLit: the water draws after the opaque scene is lit and its depth is copied
        loom::AnchorKey AfterOpaque;
        loom::AnchorKey AfterSimulation;
        loom::AnchorKey AfterCdlod;
        loom::AnchorKey AfterSeaStateMask;
        SurfaceMeshShaderMode MeshShaders{ SurfaceMeshShaderMode::Enabled };
        SurfaceWaveOpsMode WaveOps{ SurfaceWaveOpsMode::Auto };
        SurfaceWireframeMode Wireframe{ SurfaceWireframeMode::Fill };
    };

    // Declares the ocean surface G-buffer pass and its Loom PathList. The ocean's own G-buffer is private to the water
    // layer; the depth and motion are the shared scene targets. When MeshShaders is Enabled, both the task/mesh
    // path and the classic indexed-indirect vertex path are registered; Loom picks the mesh path at compile time when
    // the device supports DeviceCapability::MeshShader, and falls back to the vertex path otherwise.
    class OceanSurfaceGraph
    {
    public:
        static void Declare(loom::GraphBuilder& graph, const OceanSurfaceDeclaration& declaration);

        [[nodiscard]] static loom::ResourceKey<loom::Image> GBufferNormalSigmaKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> GBufferFoamSssKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> GBufferMotionFoamKey() noexcept;

        // Path-local imports, required only when Compile chooses VertexPathKey()
        [[nodiscard]] static loom::ResourceKey<loom::Buffer> PatchVerticesKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Buffer> PatchIndicesKey() noexcept;

        [[nodiscard]] static loom::PathListKey PathListKey() noexcept;
        [[nodiscard]] static loom::PathKey MeshPathKey() noexcept;
        [[nodiscard]] static loom::PathKey VertexPathKey() noexcept;
        [[nodiscard]] static loom::PassKey SurfaceGBufferPassKey() noexcept;
        [[nodiscard]] static loom::AnchorKey GetAnchor() noexcept;
    };
}

#endif // !OCEAN_FFT_LOOM_SURFACE_LOOM_HPP
