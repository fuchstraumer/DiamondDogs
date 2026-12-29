#include "PreviewAtlas.hpp"
#include "Executor.hpp"
#include "FramePlan.hpp"
#include "GpuBatch.hpp"
#include "GraphDocument.hpp"
#include "LabGraph.hpp"
#include "LiveGraph.hpp"
#include "LoomGraph.hpp"
#include "CompiledGraph.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include <algorithm>
#include <array>
#include <iostream>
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
    graph.Supply(k_PreviewAtlas, resources.ReferenceResource(atlas), ImageUsageBits::Discard);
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
    const auto isGone = [&document](const auto& entry)
    {
        return document.Find(entry.first) == nullptr;
    };
    std::erase_if(tiles, isGone);

    if (isTriggered)
    {
        bool hasTakenBack = false;

        for (size_t index = 0; index < lanes.size(); ++index)
        {
            std::optional<Lane>& lane = lanes[index];

            if (lane.has_value() && ResultOf(lane->Node, live, executor, batch) != lane->Source)
            {
                lane.reset();
                hasTakenBack = true;
                graph->Supply(k_PreviewSources[index], resources->ReferenceResource(filler), ImageUsageBits::Discard);
            }
        }

        if (hasTakenBack)
        {
            setParams();
        }

        return;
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
        lanes[used] = Lane{ .Node = node.Id, .Source = *source, .Picture = PictureIn(*tile, facts.Shape) };
        graph->Supply(k_PreviewSources[used], resources->ReferenceResource(facts.Image), ImageUsageBits::ComputeShaderUAV,
                      facts.Ready);
        ++used;
    }

    if (used == 0)
    {
        return;
    }

    // a lane that is not used must not keep an image that cc can destroy
    for (size_t index = used; index < lanes.size(); ++index)
    {
        graph->Supply(k_PreviewSources[index], resources->ReferenceResource(filler), ImageUsageBits::Discard);
    }

    setParams();
    isTriggered = graph->Trigger(k_PreviewPass);
}

void PreviewAtlas::AfterTick()
{
    if (!isTriggered || !std::ranges::contains(graph->LastPlan().Runs, passIndex))
    {
        return;
    }

    isTriggered = false;
    ++revision;

    for (std::optional<Lane>& lane : lanes)
    {
        const auto tile = lane.has_value() ? tiles.find(lane->Node) : tiles.end();

        if (tile != tiles.end())
        {
            tile->second.Shown = lane->Source;
            tile->second.Picture = lane->Picture;
        }

        lane.reset();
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
    for (int32_t index = 0; index < k_PreviewTilesPerRow * k_PreviewTileRows; ++index)
    {
        const auto isTaken = [index](const auto& entry)
        {
            return entry.second.Index == index;
        };

        if (std::ranges::none_of(tiles, isTaken))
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
