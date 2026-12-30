#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_PREVIEW_ATLAS_HPP
#define DIAMOND_DOGS_NOISE_LAB_PREVIEW_ATLAS_HPP
#include "GraphDocumentTypes.hpp"
#include "ArtifactTable.hpp"
#include "ResourceTypes.hpp"
#include "ResourceFuture.hpp"
#include "UiLayout.hpp"
#include "containers/DenseHashMap.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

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
 * tick of the graph: it retracts pending reads of images that their nodes no longer show, and re-supplies images whose wait changed because cc
 * evicted a program. The graph must be registered with GpuBatch::AddReader(). */
class PreviewAtlas
{
public:
    // Creates the images that the graph imports for the previews, and waits for them.
    PreviewAtlas(ResourceContext& resources, loom::Graph& graph);
    // False if an image could not be made. The object is then only good for Destroy().
    [[nodiscard]] bool IsValid() const noexcept;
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
    struct NodeIdHasher
    {
        [[nodiscard]] size_t operator()(graphdoc::NodeId id) const noexcept
        {
            return id.Value;
        }
    };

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
        // what the graph waits for before it reads the image
        rhi::GpuWait Ready;
        Preview Picture;
    };

    // Returns true if a lane was retracted.
    [[nodiscard]] bool checkLanes(const graphdoc::LiveGraph& live, const cc::Executor& executor, const cc::GpuBatch& batch);
    void supplyFiller(size_t lane);
    void setParams();
    [[nodiscard]] std::optional<int32_t> freeTile() const;

    ResourceContext* resources{ nullptr };
    loom::Graph* graph{ nullptr };
    GraphicsResource atlas;
    GraphicsResource filler;
    int32_t passIndex{ -1 };
    foundation::DenseHashMap<graphdoc::NodeId, Tile, NodeIdHasher> tiles;
    std::array<std::optional<Lane>, k_PreviewLanes> lanes;
    uint64_t shownGeneration{ 0 };
    bool isTriggered{ false };
    bool isBehind{ false };
    uint64_t revision{ 0 };
};

}

#endif // !DIAMOND_DOGS_NOISE_LAB_PREVIEW_ATLAS_HPP
