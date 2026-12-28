#pragma once
#ifndef DIAMOND_DOGS_LOOM_IMPORT_PASSES_TEST_HPP
#define DIAMOND_DOGS_LOOM_IMPORT_PASSES_TEST_HPP
#include "LoomKeys.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "TargetExtents.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

class ResourceContext;

namespace loom
{
    class GraphBuilder;
}

// A draw over the whole of an imported image whose extent the graph does not know (AnyExtent), for LoomDrawTest and
// WebGpuLoomDrawTest. The render area must come from the supplied object, and follow it when Supply replaces it. A
// second pass reads the image as a copy source, so that each frame leaves it ready for a read-back.
namespace loom_import
{
    inline constexpr loom::ResourceKey<loom::Image> k_Imported{ "LoomImport.Image" };

    // The images in the order that the test supplies them. A row is a multiple of 256 bytes, as WebGPU copies want.
    inline constexpr std::array<loom::Extent2D, 2u> k_Extents
    {
        loom::Extent2D{ .Width = 64, .Height = 32 },
        loom::Extent2D{ .Width = 128, .Height = 48 },
    };

    void BuildImportGraph(loom::GraphBuilder& graph);
    [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateImported(ResourceContext& resources, loom::Extent2D extent);
    // Compares every pixel with the UV that the draw writes, within one code value. Prints the first miss.
    [[nodiscard]] bool ImportMatches(std::span<const std::byte> bytes, loom::Extent2D extent);
}

#endif // !DIAMOND_DOGS_LOOM_IMPORT_PASSES_TEST_HPP
