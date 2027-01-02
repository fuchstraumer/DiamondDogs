#include "TileScenario.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "GraphBuilder.hpp"
#include "HandleTestSupport.hpp"
#include "HeadlessBoot.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiSystem.hpp"
#include "Semaphore.hpp"
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <memory>
#include <span>
#include <thread>
#include <utility>
#include <vector>

namespace handle_test
{

namespace
{

    constexpr int32_t k_TileSize = 8;
    constexpr int32_t k_TileCount = 16;
    constexpr int32_t k_Texels = k_TileSize * k_TileCount;
    constexpr int32_t k_Frames = 60;
    // every check reads back, which makes the CPU wait for the GPU, so most frames run without one
    constexpr int32_t k_FramesPerCheck = 7;
    constexpr int32_t k_PaintedTile = 0;

    constexpr loom::ResourceKey<loom::Image> k_Painted{ "LoomTiles.Painted" };
    constexpr loom::ResourceKey<loom::Buffer> k_Table{ "LoomTiles.Table" };
    constexpr loom::ResourceKey<loom::Sampler> k_Point{ "LoomTiles.Point" };
    constexpr loom::ResourceKey<loom::Buffer> k_Out{ "LoomTiles.Out" };
    constexpr loom::PassKey k_PaintPass{ "LoomTiles.PaintPass" };
    constexpr loom::PassKey k_TilePass{ "LoomTiles.TilePass" };

    // LoomTiles.slang's Tile
    struct TileRecord
    {
        BindlessHandle Height;
        std::array<uint32_t, 2u> Unused{};
    };

    static_assert(sizeof(TileRecord) == 16u);

    struct TileParams
    {
        uint32_t TexelsPerTile{ 0u };
        uint32_t Count{ 0u };
    };

    struct PaintParams
    {
        uint32_t Seed{ 0u };
    };

    constexpr loom::ParamsKey<PaintParams> k_PaintParams{ "LoomTiles.PaintParams" };

    // One streamed tile: what its handle names now, and the texture that loads to replace it
    struct StreamedTile
    {
        GraphicsResource Shown;
        int32_t ShownValue{ 0 };
        rhi::ResourceFuture<GraphicsResource> Next;
        int32_t NextValue{ 0 };
    };

    struct TileTest
    {
        ResourceContext& Resources;
        loom::Graph& Graph;
        std::array<StreamedTile, k_TileCount> Tiles;
        std::vector<GraphicsResource> Evicted;      // their handles are out of the table, and the next submit still has to go
        int32_t Loaded{ 0 };
        int32_t Waiting{ 0 };                       // the frames in which a tile kept its old texture
    };

    void BuildTileGraph(loom::GraphBuilder& graph);

    // A texture of one value, so that a read of another tile's texture shows
    rhi::ResourceFuture<GraphicsResource> CreateTile(ResourceContext& resources, int32_t value);

    // Evicts a tile each frame, and shows the textures whose upload is done
    void StreamTiles(TileTest& test, int32_t frame);

    void WriteTable(TileTest& test);

    // The handle of the painted image exists only when the image does. False on a timeout.
    bool WaitForPaintedImage(const loom::Graph& graph);

    math::Float4 ExpectedTexel(const TileTest& test, int32_t frame, size_t index);

    void DestroyTiles(TileTest& test);

    // WaitForUpload must say no to a value that the GPU has not reached, and must not wait for it
    int32_t CheckUnreachedUpload(const HeadlessBoot& boot, loom::Graph& graph, ResourceContext& resources);

}

int32_t RunTiles(HeadlessBoot& boot)
{
    ResourceContext& resources = boot.Gpu.Resources();
    loom::CollectingSink sink;
    loom::GraphBuilder builder{ "LoomTiles.Graph", "LoomTiles.Shaders" };
    BuildTileGraph(builder);
    loom::RealizeResult realized = BuildGraph(boot, builder, k_TileBundle, resources, {}, sink);

    if (!realized.has_value())
    {
        std::cerr << std::format("TILES: Realize refused the graph: {}\n", loom::ToString(realized.error()));
        return 1;
    }

    loom::Graph& graph = **realized;

    if (!WaitForPaintedImage(graph))
    {
        std::cerr << "TILES: the painted image was not created\n";
        return 1;
    }

    TileTest test{ .Resources = resources, .Graph = graph };
    int32_t failures = 0;

    for (int32_t frame = 0; frame < k_Frames; ++frame)
    {
        graph.Set(k_PaintParams, PaintParams{ .Seed = static_cast<uint32_t>(frame) });
        StreamTiles(test, frame);
        WriteTable(test);

        if (!SubmitFrame(graph, resources).has_value())
        {
            ++failures;
            break;
        }

        // the frames before this one can still read the evicted textures
        for (const GraphicsResource& evicted : test.Evicted)
        {
            [[maybe_unused]] const rhi::OperationFuture destroyed = resources.DestroyResource(evicted, graph.LastSubmit());
        }

        test.Evicted.clear();

        if (frame % k_FramesPerCheck != 0 && frame + 1 != k_Frames)
        {
            continue;
        }

        const auto expected = [&test, frame](size_t index)
        {
            return ExpectedTexel(test, frame, index);
        };

        failures += CheckTexels(resources, graph, graph.BufferOf(k_Out), k_Texels, k_Texels,
                                std::format("TILES frame {}", frame), expected);
    }

    if (failures == 0 && test.Loaded < k_TileCount)
    {
        std::cerr << std::format("TILES: only {} textures were shown, so the test proved little\n", test.Loaded);
        ++failures;
    }

    failures += CheckUnreachedUpload(boot, graph, resources);
    DestroyTiles(test);
    realized->reset();

    if (sink.ErrorCount() != 0)
    {
        PrintDiagnostics(sink);
        ++failures;
    }

    if (failures == 0)
    {
        std::cout << std::format("TILES: {} frames match the CPU, {} textures loaded, {} tile frames on the old texture\n", k_Frames,
                                 test.Loaded, test.Waiting);
    }

    return failures;
}

namespace
{

    void BuildTileGraph(loom::GraphBuilder& graph)
    {
        graph.Declare(loom::ImageDeclaration
        {
            .Key = k_Painted,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::RGBA32Float,
            .Extent = loom::ExtentSource::Fixed(k_TileSize, k_TileSize, 1),
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        graph.Declare(loom::BufferDeclaration
        {
            .Key = k_Table,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(static_cast<int64_t>(sizeof(TileRecord)) * k_TileCount),
            .Cpu = loom::CpuAccess::Upload,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        graph.Declare(loom::BufferDeclaration
        {
            .Key = k_Out,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(static_cast<int64_t>(sizeof(math::Float4)) * k_Texels),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        SamplerCreateInfo point{};
        point.MagFilter = ImageFilteringMode::Nearest;
        point.MinFilter = ImageFilteringMode::Nearest;
        point.MipFilter = ImageFilteringMode::Nearest;
        point.AddressU = SamplerCreateInfo::AddressMode::ClampToEdge;
        point.AddressV = SamplerCreateInfo::AddressMode::ClampToEdge;
        point.AddressW = SamplerCreateInfo::AddressMode::ClampToEdge;
        point.Name = k_Point.Name;
        graph.Declare(loom::SamplerDeclaration{ .Key = k_Point, .CreateInfo = point });

        const auto paint = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomTiles", "TilePaintCS");
            pass.Bind("Painted", k_Painted, loom::AccessModifier::WriteOnly);
            pass.Params(k_PaintParams);
            pass.DispatchThreads(k_TileSize, k_TileSize, 1);
        };

        const auto tiles = [](loom::DispatchBuilder& pass)
        {
            constexpr std::array k_GraphTiles{ k_Painted };
            pass.Shader("LoomTiles", "TileCS");
            pass.Bind("Tiles", k_Table);
            pass.Bind("PointSampler", k_Point);
            pass.Bind("TileOut", k_Out, loom::AccessModifier::WriteOnly);
            pass.ReadsByHandle(k_GraphTiles);
            pass.StaticParams(TileParams{ .TexelsPerTile = k_TileSize, .Count = k_Texels });
            pass.DispatchThreads(k_Texels, 1, 1);
        };

        graph.AddDispatch(k_PaintPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, paint);
        graph.AddDispatch(k_TilePass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, tiles);
    }

    rhi::ResourceFuture<GraphicsResource> CreateTile(ResourceContext& resources, int32_t value)
    {
        const auto texel = [value](int32_t x, int32_t y)
        {
            return math::Float4{ static_cast<float>(value), static_cast<float>(x), static_cast<float>(y), 1.0f };
        };

        return CreateTexture(resources, k_TileSize, std::format("LoomTiles.Tile{}", value), texel);
    }

    void StreamTiles(TileTest& test, int32_t frame)
    {
        // tile 0 is the painted one. The first frame starts every tile, then each frame replaces one
        for (int32_t index = 1; index < k_TileCount; ++index)
        {
            StreamedTile& tile = test.Tiles[index];
            const bool chosen = frame == 0 || frame % (k_TileCount - 1) == index - 1;

            if (chosen && tile.Next.State() == rhi::FutureState::Invalid)
            {
                tile.NextValue = 1000 * (frame + 1) + index;
                tile.Next = CreateTile(test.Resources, tile.NextValue);
            }

            if (tile.Next.State() == rhi::FutureState::Invalid)
            {
                continue;
            }

            const rhi::FutureState state = tile.Next.State();
            const bool exists = state == rhi::FutureState::Created || state == rhi::FutureState::Complete;

            if (!exists || !test.Graph.WaitForUpload(tile.Next.Completion()))
            {
                ++test.Waiting;
                continue;
            }

            if (tile.Shown)
            {
                test.Evicted.push_back(tile.Shown);
            }

            tile.Shown = tile.Next.Get();
            tile.ShownValue = tile.NextValue;
            tile.Next = rhi::ResourceFuture<GraphicsResource>{};
            ++test.Loaded;
        }
    }

    void WriteTable(TileTest& test)
    {
        std::array<TileRecord, k_TileCount> table{};
        table[k_PaintedTile].Height = test.Resources.SampledHandle(test.Graph.ImageOf(k_Painted));

        for (int32_t index = 1; index < k_TileCount; ++index)
        {
            const GraphicsResource& shown = test.Tiles[index].Shown;
            table[index].Height = shown ? test.Resources.SampledHandle(shown) : k_PendingTextureHandle;
        }

        test.Graph.Write(k_Table, std::as_bytes(std::span{ table }));
    }

    bool WaitForPaintedImage(const loom::Graph& graph)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (!graph.ImageOf(k_Painted) && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
        }

        return static_cast<bool>(graph.ImageOf(k_Painted));
    }

    math::Float4 ExpectedTexel(const TileTest& test, int32_t frame, size_t index)
    {
        const int32_t tile = static_cast<int32_t>(index) / k_TileSize;
        // the shader samples the diagonal of the tile
        const int32_t texel = static_cast<int32_t>(index) % k_TileSize;
        const float coordinate = static_cast<float>(texel);

        if (tile == k_PaintedTile)
        {
            return math::Float4{ static_cast<float>(frame), coordinate, coordinate, 2.0f };
        }

        if (!test.Tiles[tile].Shown)
        {
            // the grey filler: 128 of 255 in sRGB, as the sampler returns it
            constexpr float k_PendingGrey = 0.21586f;
            return math::Float4{ k_PendingGrey, k_PendingGrey, k_PendingGrey, 1.0f };
        }

        return math::Float4{ static_cast<float>(test.Tiles[tile].ShownValue), coordinate, coordinate, 1.0f };
    }

    void DestroyTiles(TileTest& test)
    {
        for (StreamedTile& tile : test.Tiles)
        {
            if (tile.Next.State() != rhi::FutureState::Invalid &&
                test.Resources.Wait(tile.Next, k_TimeoutNs) == rhi::FutureState::Complete)
            {
                DestroyImport(test.Resources, tile.Next.Get());
            }

            if (tile.Shown)
            {
                [[maybe_unused]] const rhi::OperationFuture destroyed = test.Resources.DestroyResource(tile.Shown, test.Graph.LastSubmit());
            }
        }
    }

    int32_t CheckUnreachedUpload(const HeadlessBoot& boot, loom::Graph& graph, ResourceContext& resources)
    {
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        rhi::TimelineSemaphore upload{ device.Handle() };
        const rhi::GpuWait unreached{ .Semaphore = upload.Handle(), .Value = 1u, .Submitted = true };

        if (graph.WaitForUpload(unreached))
        {
            std::cerr << "TILES: WaitForUpload accepted a value that the GPU has not reached\n";
            [[maybe_unused]] const rhi::Result released = upload.SetValue(1u);
            return 1;
        }

        // one frame more than there are frame slots: the last one needs the first to finish, which a wait would stop
        for (int32_t frame = 0; frame <= k_FrameSlots; ++frame)
        {
            if (!SubmitFrame(graph, resources).has_value())
            {
                std::cerr << "TILES: a frame waited for an upload that WaitForUpload refused\n";
                [[maybe_unused]] const rhi::Result released = upload.SetValue(1u);
                return 1;
            }
        }

        // the semaphore goes at the end of this function, and no submit named it
        return 0;
    }

}

}
