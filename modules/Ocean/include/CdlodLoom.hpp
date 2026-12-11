#pragma once
#ifndef OCEAN_FFT_LOOM_CDLOD_LOOM_HPP
#define OCEAN_FFT_LOOM_CDLOD_LOOM_HPP
#include "LoomKeys.hpp"
#include "OceanTypes.hpp"
#include <cstdint>

namespace loom
{
    class GraphBuilder;
    class PathBuilder;
}

namespace ocean
{
    enum class CdlodWaveOps : uint8_t
    {
        Invalid = 0,
        Auto = 1,
        Disabled = 2,
        Enabled = 3,
    };

    enum class CdlodIndirectMode : uint8_t
    {
        Invalid = 0,
        DrawIndexed = 1,
        MeshTask = 2,
    };

    struct CdlodDeclaration
    {
        loom::ResourceKey<loom::Buffer> QuadtreeParams;
        loom::ResourceKey<loom::Buffer> SelectedPatches;
        CdlodWaveOps WaveOps{ CdlodWaveOps::Auto };
        CdlodSettings Settings{};
    };

    // Quadtree-based Continuous Level of Detail (CDLOD) selection in Loom. DeclareSelection runs the top-level and
    // subtree passes once, independent of how patches are drawn; AddBuildArgs adds the 1-thread indirect argument
    // builder inside a caller's mesh or vertex PathBuilder so capability-based path selection stays in sync.
    class QuadtreeCDLOD
    {
    public:
        static void DeclareSelection(loom::GraphBuilder& graph, const CdlodDeclaration& declaration);
        static void AddBuildArgs(loom::PathBuilder& path,
                                 loom::ResourceKey<loom::Buffer> quadtree_params,
                                 loom::ResourceKey<loom::Buffer> indirect_args,
                                 CdlodIndirectMode mode);

        [[nodiscard]] static loom::ResourceKey<loom::Buffer> NodeCountsKey() noexcept;
        [[nodiscard]] static loom::AnchorKey GetAnchor() noexcept;
    };
}

#endif // !OCEAN_FFT_LOOM_CDLOD_LOOM_HPP
