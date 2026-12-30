#include "PreviewAtlas.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "FramePlan.hpp"
#include "GpuBatch.hpp"
#include "GpuKindTypes.hpp"
#include "GraphDocument.hpp"
#include "GraphDocumentTypes.hpp"
#include "ImageDataFormats.hpp"
#include "LabGraph.hpp"
#include "LiveGraph.hpp"
#include "LoomGraph.hpp"
#include "CompiledGraph.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "UiLayout.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <span>

namespace noise_lab
{

namespace
{
    constexpr int64_t k_TimeoutNs = 5'000'000'000;

    [[nodiscard]] GraphicsResource CreateImage(ResourceContext& resources, ImageFormat format, uint32_t width,
                                               uint32_t height, ImageUsageBits usage, const char* name);
    // What the node shows now, if the GPU has the work of it.
    [[nodiscard]] std::optional<cc::GpuArtifactId> ResultOf(graphdoc::NodeId node, const graphdoc::LiveGraph& live,
                                                            const cc::Executor& executor, const cc::GpuBatch& batch);
    [[nodiscard]] Preview PictureIn(int32_t tile, const cc::GpuImageShape& shape) noexcept;
}

PreviewAtlas::PreviewAtlas(ResourceContext& resources, loom::Graph& graph) :
    resources{ &resources },
    graph{ &graph },
    passIndex{ graph.Compiled().PassIndexOf(k_PreviewPass) }
{
    atlas = CreateImage(resources, ImageFormat{ ImageComponentFormats::RGBA8, ImageDataType::UNorm },
                        static_cast<uint32_t>(k_PreviewTilesPerRow * k_PreviewTileSize),
                        static_cast<uint32_t>(k_PreviewTileRows * k_PreviewTileSize),
                        ImageUsageBits::ComputeShaderUAV | ImageUsageBits::FragmentShaderSRV, "NoiseLab.PreviewAtlas");
    filler = CreateImage(resources, ImageFormat{ ImageComponentFormats::R32, ImageDataType::Float }, 1u, 1u,
                         ImageUsageBits::ComputeShaderUAV, "NoiseLab.PreviewFiller");

    if (!IsValid())
    {
        return;
    }

    graph.Supply(k_PreviewAtlas, resources.ReferenceResource(atlas), ImageUsageBits::Discard);

    for (size_t lane = 0; lane < lanes.size(); ++lane)
    {
        supplyFiller(lane);
    }
}

bool PreviewAtlas::IsValid() const noexcept
{
    return static_cast<bool>(atlas) && static_cast<bool>(filler);
}

void PreviewAtlas::Destroy()
{
    for (GraphicsResource* const image : { &atlas, &filler })
    {
        if (*image)
        {
            [[maybe_unused]] const rhi::OperationFuture destroyed = resources->DestroyResource(*image);
            *image = GraphicsResource::Null();
        }
    }
}

void PreviewAtlas::Update(const graphdoc::GraphDocument& document, const graphdoc::LiveGraph& live,
                          const cc::Executor& executor, const cc::GpuBatch& batch)
{
    if (shownGeneration != document.Generation())
    {
        // the ids of these pictures are other nodes now
        shownGeneration = document.Generation();
        tiles.clear();
        ++revision;
    }

    for (auto iter = tiles.begin(); iter != tiles.end();)
    {
        if (document.Find(iter->first) == nullptr)
        {
            iter = tiles.erase(iter);
        }
        else
        {
            ++iter;
        }
    }

    if (isTriggered)
    {
        const bool hasTakenBack = checkLanes(live, executor, batch);
        const auto isUsed = [](const std::optional<Lane>& lane)
        {
            return lane.has_value();
        };

        if (std::ranges::any_of(lanes, isUsed))
        {
            if (hasTakenBack)
            {
                setParams();
            }

            return;
        }

        // nothing is left to draw, so the lanes are free for the results that are there now
        graph->CancelTrigger(k_PreviewPass);
        isTriggered = false;
    }

    isBehind = false;
    size_t used = 0;

    for (const graphdoc::DocumentNode& node : document.Nodes())
    {
        const std::optional<cc::GpuArtifactId> source = ResultOf(node.Id, live, executor, batch);
        const auto found = tiles.find(node.Id);

        if (!source.has_value() || (found != tiles.end() && found->second.Shown == *source))
        {
            continue;
        }

        const std::optional<int32_t> tile = found != tiles.end() ? found->second.Index : freeTile();

        // more nodes than tiles: the rest have no picture
        if (!tile.has_value())
        {
            continue;
        }

        isBehind = true;

        if (used == lanes.size())
        {
            break;
        }

        const cc::GpuArtifactFacts facts = batch.FactsOf(*source);
        tiles.try_emplace(node.Id, Tile{ .Index = *tile, .Shown = {}, .Picture = {} });
        lanes[used] = Lane{ .Node = node.Id, .Source = *source, .Ready = facts.Ready,
                            .Picture = PictureIn(*tile, facts.Shape) };
        graph->Supply(k_PreviewSources[used], resources->ReferenceResource(facts.Image), ImageUsageBits::ComputeShaderUAV,
                      facts.Ready);
        ++used;
    }

    if (used == 0)
    {
        return;
    }

    setParams();
    isTriggered = graph->Trigger(k_PreviewPass);
}

bool PreviewAtlas::checkLanes(const graphdoc::LiveGraph& live, const cc::Executor& executor, const cc::GpuBatch& batch)
{
    bool hasTakenBack = false;

    for (size_t index = 0; index < lanes.size(); ++index)
    {
        std::optional<Lane>& lane = lanes[index];

        if (!lane.has_value())
        {
            continue;
        }

        if (ResultOf(lane->Node, live, executor, batch) != lane->Source)
        {
            lane.reset();
            hasTakenBack = true;
            supplyFiller(index);

            continue;
        }

        // cc evicted the program that made the image, so the supplied wait is stale
        const cc::GpuArtifactFacts facts = batch.FactsOf(lane->Source);

        if (facts.Ready.Semaphore != lane->Ready.Semaphore || facts.Ready.Value != lane->Ready.Value)
        {
            lane->Ready = facts.Ready;
            graph->Supply(k_PreviewSources[index], resources->ReferenceResource(facts.Image),
                          ImageUsageBits::ComputeShaderUAV, facts.Ready);
        }
    }

    return hasTakenBack;
}

void PreviewAtlas::supplyFiller(size_t lane)
{
    graph->Supply(k_PreviewSources[lane], resources->ReferenceResource(filler), ImageUsageBits::Discard);
}

void PreviewAtlas::AfterTick()
{
    if (!isTriggered || !std::ranges::contains(graph->LastPlan().Runs, passIndex))
    {
        return;
    }

    isTriggered = false;
    ++revision;

    for (size_t index = 0; index < lanes.size(); ++index)
    {
        std::optional<Lane>& lane = lanes[index];
        const auto tile = lane.has_value() ? tiles.find(lane->Node) : tiles.end();

        if (tile != tiles.end())
        {
            tile->second.Shown = lane->Source;
            tile->second.Picture = lane->Picture;
        }

        if (lane.has_value())
        {
            // cc can destroy the image from now on, so the graph must not reference it
            supplyFiller(index);
            lane.reset();
        }
    }
}

std::optional<Preview> PreviewAtlas::Of(graphdoc::NodeId node) const
{
    const auto found = tiles.find(node);

    if (found == tiles.end() || !found->second.Shown.IsValid())
    {
        return std::nullopt;
    }

    return found->second.Picture;
}

uint64_t PreviewAtlas::Revision() const noexcept
{
    return revision;
}

bool PreviewAtlas::IsBehind() const noexcept
{
    return isBehind || isTriggered;
}

void PreviewAtlas::setParams()
{
    PreviewParams params;

    for (size_t index = 0; index < lanes.size(); ++index)
    {
        const auto tile = lanes[index].has_value() ? tiles.find(lanes[index]->Node) : tiles.end();
        params.Tiles[index] = tile != tiles.end() ? static_cast<uint32_t>(tile->second.Index) : k_NoPreviewTile;
    }

    params.TilesPerRow = static_cast<uint32_t>(k_PreviewTilesPerRow);
    graph->Set(k_PreviewParams, params);
}

std::optional<int32_t> PreviewAtlas::freeTile() const
{
    constexpr int32_t k_TileCount = k_PreviewTilesPerRow * k_PreviewTileRows;
    std::array<bool, static_cast<size_t>(k_TileCount)> occupied{};

    for (const auto& entry : tiles)
    {
        occupied[static_cast<size_t>(entry.second.Index)] = true;
    }

    for (int32_t index = 0; index < k_TileCount; ++index)
    {
        if (!occupied[static_cast<size_t>(index)])
        {
            return index;
        }
    }

    return std::nullopt;
}

namespace
{
    GraphicsResource CreateImage(ResourceContext& resources, ImageFormat format, uint32_t width, uint32_t height,
                                 ImageUsageBits usage, const char* name)
    {
        ImageCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Type = ImageType::Type2D;
        info.Format = format;
        info.Usage = usage;
        info.Width = width;
        info.Height = height;
        info.Depth = 1u;
        info.ViewInfo = ImageViewCreateInfo{};
        info.ViewInfo->ViewType = ImageViewType::Type2D;
        info.ViewInfo->Range.AspectMask = ImageAspectFlags::Color;
        info.Name = name;
        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateImage(info);

        if (resources.Wait(reply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << "NoiseLab: could not create " << name << "\n";

            return GraphicsResource::Null();
        }

        return reply.Get();
    }

    std::optional<cc::GpuArtifactId> ResultOf(graphdoc::NodeId node, const graphdoc::LiveGraph& live,
                                              const cc::Executor& executor, const cc::GpuBatch& batch)
    {
        const cc::Root* const root = live.RootOf(node);

        if (root == nullptr)
        {
            return std::nullopt;
        }

        const cc::RootView view = root->View();

        if (view.Outputs.empty())
        {
            return std::nullopt;
        }

        const cc::GpuArtifactId artifact = executor.Artifacts().Get(view.Outputs.front()).Gpu;

        if (!artifact.IsValid() || batch.FactsOf(artifact).State != cc::GpuArtifactState::Ready)
        {
            return std::nullopt;
        }

        return artifact;
    }

    Preview PictureIn(int32_t tile, const cc::GpuImageShape& shape) noexcept
    {
        // FieldPreview.slang, PictureSize()
        const uint32_t largest = std::max(shape.Width, shape.Height);
        const uint32_t tileSize = static_cast<uint32_t>(k_PreviewTileSize);
        const float width = static_cast<float>(std::max(shape.Width * tileSize / largest, 1u));
        const float height = static_cast<float>(std::max(shape.Height * tileSize / largest, 1u));
        const float atlasWidth = static_cast<float>(k_PreviewTilesPerRow * k_PreviewTileSize);
        const float atlasHeight = static_cast<float>(k_PreviewTileRows * k_PreviewTileSize);
        const float left = static_cast<float>((tile % k_PreviewTilesPerRow) * k_PreviewTileSize);
        const float top = static_cast<float>((tile / k_PreviewTilesPerRow) * k_PreviewTileSize);

        // half a texel inside, so that the filter does not read the tile beside this one
        return Preview
        {
            .Uv = dd::ui::Rect{ (left + 0.5f) / atlasWidth, (top + 0.5f) / atlasHeight,
                                (left + width - 0.5f) / atlasWidth, (top + height - 0.5f) / atlasHeight },
            .Aspect = width / height,
        };
    }
}

}
