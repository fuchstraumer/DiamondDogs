#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_PREVIEW_ATLAS_HPP
#define DIAMOND_DOGS_NOISE_LAB_PREVIEW_ATLAS_HPP
#include "GraphDocumentTypes.hpp"
#include "ArtifactTable.hpp"
#include "ResourceTypes.hpp"
#include "UiLayout.hpp"
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

class ResourceContext;

namespace cc
{
    class Executor;
    class GpuBatch;
}

namespace graphdoc
{
    class GraphDocument;
    class LiveGraph;
}

namespace loom
{
    class Graph;
}

namespace noise_lab
{

inline constexpr int32_t k_PreviewLanes{ 8 };
inline constexpr int32_t k_PreviewTileSize{ 256 };
inline constexpr int32_t k_PreviewTilesPerRow{ 16 };
inline constexpr int32_t k_PreviewTileRows{ 8 };

struct Preview
{
    dd::ui::Rect Uv;
    float Aspect{ 1.0f };
};

/** A small picture of the result of each node, in one image. It reads cc's images in the graph of the app, up to
 * k_PreviewLanes in a frame. cc can release an image in any frame, so Update() must run after cc's tick and before the
 * tick of the graph: it takes back every read of an image that its node no longer shows. */
class PreviewAtlas
{
public:
    // Creates the images that the graph imports for the previews, and waits for them.
    PreviewAtlas(ResourceContext& resources, loom::Graph& graph);
    // Call Destroy() after the graph is gone.
    void Destroy();

    void Update(const graphdoc::GraphDocument& document, const graphdoc::LiveGraph& live, const cc::Executor& executor,
                const cc::GpuBatch& batch);
    void AfterTick();

    // Null until the first picture of a node is ready. An old picture stays until the new one is ready.
    [[nodiscard]] std::optional<Preview> Of(graphdoc::NodeId node) const;
    /** Grows when a picture changes, so that the UI knows when to draw again. */
    [[nodiscard]] uint64_t Revision() const noexcept;
    /** True while a node shows a result that has no picture yet. */
    [[nodiscard]] bool IsBehind() const noexcept;

private:
    struct Tile
    {
        int32_t Index{ 0 };
        cc::GpuArtifactId Shown;
        Preview Picture;
    };

    struct Lane
    {
        graphdoc::NodeId Node;
        cc::GpuArtifactId Source;
        Preview Picture;
    };

    void setParams();
    [[nodiscard]] std::optional<int32_t> freeTile() const;

    ResourceContext* resources{ nullptr };
    loom::Graph* graph{ nullptr };
    GraphicsResource atlas;
    GraphicsResource filler;
    int32_t passIndex{ -1 };
    std::map<graphdoc::NodeId, Tile> tiles;
    std::array<std::optional<Lane>, k_PreviewLanes> lanes;
    bool isTriggered{ false };
    bool isBehind{ false };
    uint64_t revision{ 0 };
};

}

#endif // !DIAMOND_DOGS_NOISE_LAB_PREVIEW_ATLAS_HPP
