#pragma once
#ifndef OCEAN_FFT_LOOM_CDLOD_LOOM_HPP
#define OCEAN_FFT_LOOM_CDLOD_LOOM_HPP
#include "OceanTypes.hpp"
#include "LoomKeys.hpp"
#include <cstdint>

namespace loom
{
    class GraphBuilder;
}

namespace ocean
{
    // Pass this in to bind an instance of the QuadtreeCDLOD system to the graph, using
    // the contained resources to write results into or read results from (QuadtreeParams)
    struct CdlodDeclaration
    {
        loom::ResourceKey<loom::Buffer> QuadtreeParams;
        loom::ResourceKey<loom::Buffer> SelectedPatches;
        loom::ResourceKey<loom::Buffer> IndirectDrawArgs;
        CdlodSettings Settings;
    };

    // If true, selects waveops-enabled variants
    enum class CdlodWaveOps : uint8_t
    {
        Invalid = 0,
        False = 1,
        True = 2,
    };

    // If true, writes VkDrawMeshTasksIndirectCommandEXT instead of IndirectDrawArgs.
    enum class CdlodMeshShaders : uint8_t
    {
        Invalid = 0,
        False = 1,
        True = 2
    };

    // Class representing a quadtree-based Continuous Level of Detail (CDLOD) system for rendering,
    // now generalized via the rendergraph for use elsewhere (thus the new name). It sits in this
    // ocean namespace and file only temporarily, as once this app is "done" it will be moved into
    // a module of it's own.
    class QuadtreeCDLOD
    {
    public:
        static void Configure(CdlodWaveOps wave_ops, CdlodMeshShaders mesh_shaders);
        static void Declare(loom::GraphBuilder& builder, const CdlodDeclaration& declaration);
        [[nodiscard]] static loom::AnchorKey GetAnchor() noexcept;
    };
}

#endif // OCEAN_FFT_LOOM_CDLOD_LOOM_HPP
