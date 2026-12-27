#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceStage.hpp"
#include "FramePlan.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "DestroyAndWait.hpp"
#include "ImageDataFormats.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomFormats.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "ResourceContext.hpp"
#include "ResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiFlags.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "ShaderProgram.hpp"
#include "SpineNeeds.hpp"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// Loom's graph-declared image views on a real device, headless: two plane views of one imported NV12 image. LumaCS
// and ChromaCS write the planes, each with DispatchThreadsOver its view (an import of any extent, so the backend sizes
// both dispatches at Tick, and the chroma one covers the half-size plane). ReadPlanesCS samples both views into
// buffers, and every byte must match the CPU, with zero validation messages.

namespace
{
    constexpr int32_t k_Size = 64;
    constexpr int32_t k_ChromaSize = k_Size / 2;
    constexpr int32_t k_FrameSlots = 2;
    constexpr uint64_t k_TimeoutNs = 5'000'000'000ull;

    constexpr loom::ResourceKey<loom::Image> k_Nv12{ "LoomView.Nv12" };
    constexpr loom::ResourceKey<loom::Image> k_Luma{ "LoomView.Luma" };
    constexpr loom::ResourceKey<loom::Image> k_Chroma{ "LoomView.Chroma" };
    constexpr loom::ResourceKey<loom::Buffer> k_LumaOut{ "LoomView.LumaOut" };
    constexpr loom::ResourceKey<loom::Buffer> k_ChromaOut{ "LoomView.ChromaOut" };

    constexpr loom::PassKey k_LumaPass{ "LoomView.LumaPass" };
    constexpr loom::PassKey k_ChromaPass{ "LoomView.ChromaPass" };
    constexpr loom::PassKey k_ReadPass{ "LoomView.ReadPass" };

    // A view is a bind of its parent, so the two plane writers write one row. Order makes data-flow edges only for a
    // row with one writer, so with two it needs the writers and the reader ordered by hand (else LM502), as for any
    // resource with two writers. Per-plane state in Order would lift this later.
    constexpr loom::AnchorKey k_LumaWritten{ "LoomView.LumaWritten" };
    constexpr loom::AnchorKey k_PlanesWritten{ "LoomView.PlanesWritten" };

    // the passes in declaration order, which is their pass index
    constexpr int32_t k_PassCount = 3;

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = LOOM_VIEW_TEST_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    // shader objects, and storage on the r8 and rg8 plane formats
    constexpr bootstrap::Need k_Needs[]
    {
        bootstrap::Need
        {
            .Name = rhi::k_ShaderObjectFeature,
            .Kind = bootstrap::NeedKind::DeviceFeature,
            .Level = bootstrap::NeedLevel::Required,
        },
        bootstrap::Need
        {
            .Name = "VkPhysicalDeviceFeatures.shaderStorageImageExtendedFormats",
            .Kind = bootstrap::NeedKind::DeviceFeature,
            .Level = bootstrap::NeedLevel::Required,
        },
    };

    uint32_t ByteOf(uint32_t n) noexcept
    {
        return n & 255u;
    }

    uint32_t LumaByte(uint32_t x, uint32_t y) noexcept
    {
        return ByteOf(x * 7u + y * 13u);
    }

    // the chroma texel's two bytes, packed as ReadPlanesCS packs them
    uint32_t ChromaWord(uint32_t x, uint32_t y) noexcept
    {
        return ByteOf(x * 5u + y * 3u + 1u) | (ByteOf(x * 11u + y * 17u + 2u) << 8u);
    }

    loom::BufferDeclaration ReadbackBuffer(loom::ResourceKey<loom::Buffer> key, int64_t byte_count)
    {
        return loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(byte_count),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        };
    }

    void DeclareResources(loom::GraphBuilder& graph)
    {
        constexpr lodestone::TextureFormat k_Format = lodestone::TextureFormat::G8B8R8TwoPlane420Unorm;
        const loom::ImageExpectation nv12 = loom::ImageExpectation::AnyExtent(k_Format, 1);
        graph.Import(loom::ImportDeclaration{ .Key = k_Nv12, .Expectation = nv12 });
        graph.Declare(loom::ImageViewDeclaration::OfPlane(k_Luma, k_Nv12, 0));
        graph.Declare(loom::ImageViewDeclaration::OfPlane(k_Chroma, k_Nv12, 1));
        graph.Declare(ReadbackBuffer(k_LumaOut, int64_t{ k_Size } * k_Size * 4));
        graph.Declare(ReadbackBuffer(k_ChromaOut, int64_t{ k_ChromaSize } * k_ChromaSize * 4));
    }

    void WriteLuma(loom::DispatchBuilder& pass)
    {
        pass.Shader("LoomViews", "LumaCS");
        pass.Bind("Luma", k_Luma, loom::AccessModifier::WriteOnly);
        pass.DispatchThreadsOver(k_Luma);
        pass.Before(k_LumaWritten);
    }

    void WriteChroma(loom::DispatchBuilder& pass)
    {
        pass.Shader("LoomViews", "ChromaCS");
        pass.Bind("Chroma", k_Chroma, loom::AccessModifier::WriteOnly);
        pass.DispatchThreadsOver(k_Chroma);
        pass.After(k_LumaWritten);
        pass.Before(k_PlanesWritten);
    }

    void ReadPlanes(loom::DispatchBuilder& pass)
    {
        pass.Shader("LoomViews", "ReadPlanesCS");
        pass.Bind("LumaIn", k_Luma);
        pass.Bind("ChromaIn", k_Chroma);
        pass.Bind("LumaOut", k_LumaOut, loom::AccessModifier::WriteOnly);
        pass.Bind("ChromaOut", k_ChromaOut, loom::AccessModifier::WriteOnly);
        pass.DispatchThreads(k_Size, k_Size, 1);
        pass.After(k_PlanesWritten);
    }

    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("{} {}: {} (pass '{}', resource '{}')\n", loom::ToString(diagnostic.Code),
                                     loom::ToString(diagnostic.Severity), loom::SummaryOf(diagnostic.Code),
                                     diagnostic.Pass.Name, diagnostic.Resource.Name);
        }
    }

    std::unique_ptr<loom::Graph> BuildAndRealize(HeadlessBoot& boot, loom::CollectingSink& sink)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();

        loom::GraphBuilder builder{ "LoomView.Graph", "LoomView.Shaders" };
        DeclareResources(builder);
        builder.DeclareAnchor(k_LumaWritten);
        builder.DeclareAnchor(k_PlanesWritten);
        builder.AddDispatch(k_LumaPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, WriteLuma);
        builder.AddDispatch(k_ChromaPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, WriteChroma);
        builder.AddDispatch(k_ReadPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, ReadPlanes);

        const loom::CompileInputs inputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
            .Capabilities = filter.Capabilities,
            .ForcedPaths = {},
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, inputs, sink);

        if (!compiled.has_value())
        {
            std::cerr << "Compile failed\n";
            PrintDiagnostics(sink);
            return nullptr;
        }

        const loom::RealizeInputs realizeInputs
        {
            .Resources = resources,
            .Device = device,
            .FrameSlots = k_FrameSlots,
            .Timestamps = loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            std::cerr << std::format("Realize refused the graph: {}\n", loom::ToString(realized.error()));
            return nullptr;
        }

        return std::move(*realized);
    }

    // The NV12 image: storage through the plane views, sampled by ReadPlanesCS. RhiResources gives a multi-planar
    // image the mutable-format and extended-usage flags, and no default view.
    rhi::ResourceFuture<GraphicsResource> CreateNv12(ResourceContext& resources)
    {
        ImageCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = ImageUsageBits::ComputeShaderUAV | ImageUsageBits::ComputeShaderSRV;
        info.Type = ImageType::Type2D;
        info.Format = ImageFormat{ ImageComponentFormats::G8_B8R8_2Plane420, ImageDataType::UNorm };
        info.Width = static_cast<uint32_t>(k_Size);
        info.Height = static_cast<uint32_t>(k_Size);
        info.Depth = 1u;
        info.Name = "LoomView.Nv12";
        return resources.CreateImage(info);
    }

    // Ticks until a submitted frame ran all three passes. False on a timeout or a failed Tick.
    bool TickUntilAllRan(loom::Graph& graph, ResourceContext& resources)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (std::chrono::steady_clock::now() < deadline)
        {
            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });

            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

            if (result.Status == loom::TickStatus::Submitted && result.Ran == k_PassCount)
            {
                return true;
            }

            if (result.Status == loom::TickStatus::Failed || result.Status == loom::TickStatus::TargetNotReady)
            {
                std::cerr << "Tick failed\n" << graph.ExplainLastTick();
                return false;
            }

            if (result.Status == loom::TickStatus::NoFrameSlot && !graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
            {
                std::cerr << "the frame slot did not come free\n";
                return false;
            }

            std::this_thread::yield();
        }

        std::cerr << "timed out before a frame ran every pass\n" << graph.ExplainLastTick();
        return false;
    }

    std::vector<uint32_t> ReadWords(ResourceContext& resources, const loom::Graph& graph, GraphicsResource source,
                                    size_t word_count)
    {
        const size_t bytes = word_count * sizeof(uint32_t);
        BufferCreateInfo readbackInfo{};
        readbackInfo.Domain = ResourceDomain::GPUToCPU;
        readbackInfo.Usage = BufferUsageBits::TransferDestination;
        readbackInfo.Size = bytes;
        rhi::ResourceFuture<GraphicsResource> readbackReply = resources.CreateBuffer(readbackInfo, {});

        if (resources.Wait(readbackReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return {};
        }

        const GraphicsResource readback = readbackReply.Get();
        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        rhi::OperationFuture copyReply = resources.CopyBufferContents(source, readback, std::span{ &afterGraph, 1u });
        rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(readback, bytes, 0u);
        std::vector<uint32_t> words;

        const bool copied = resources.Wait(copyReply, k_TimeoutNs) == rhi::FutureState::Complete &&
                            resources.Wait(mapReply, k_TimeoutNs) == rhi::FutureState::Complete;

        if (copied)
        {
            words.resize(word_count);
            std::memcpy(words.data(), mapReply.Get(), bytes);
        }

        rhi::OperationFuture unmapReply = resources.UnmapBuffer(readback, bytes, 0u);
        [[maybe_unused]] const rhi::FutureState unmapped = resources.Wait(unmapReply, k_TimeoutNs);

        if (!DestroyAndWait(resources, readback, k_TimeoutNs))
        {
            return {};
        }

        return words;
    }

    // Counts the words that differ from `expected(x, y)` over a `side` x `side` plane. Prints the first few.
    template<typename Expected>
    int32_t CheckPlane(std::span<const uint32_t> words, std::string_view name, int32_t side, Expected&& expected)
    {
        if (words.size() != static_cast<size_t>(side) * static_cast<size_t>(side))
        {
            std::cerr << std::format("{}: no readback\n", name);
            return 1;
        }

        int32_t mismatches = 0;

        for (int32_t y = 0; y < side; ++y)
        {
            for (int32_t x = 0; x < side; ++x)
            {
                const uint32_t want = expected(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                const uint32_t got = words[static_cast<size_t>(y) * side + x];

                if (got == want)
                {
                    continue;
                }

                if (mismatches < 4)
                {
                    std::cerr << std::format("{} ({}, {}): {:#x}, expected {:#x}\n", name, x, y, got, want);
                }

                ++mismatches;
            }

        }

        std::cout << std::format("{}: {} of {} texels match the CPU\n", name, side * side - mismatches, side * side);
        return mismatches == 0 ? 0 : 1;
    }

    void DestroyImport(ResourceContext& resources, GraphicsResource resource)
    {
        if (!resource)
        {
            return;
        }

        rhi::OperationFuture destroyReply = resources.DestroyResource(resource);
        [[maybe_unused]] const rhi::FutureState destroyed = resources.Wait(destroyReply, k_TimeoutNs);
    }

    int32_t RunTest(HeadlessBoot& boot)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        loom::CollectingSink sink;
        std::unique_ptr<loom::Graph> graph = BuildAndRealize(boot, sink);

        if (!graph)
        {
            return 1;
        }

        // a new image has no contents: Discard gives the graph's first barrier an Undefined layout
        graph->Supply(k_Nv12, CreateNv12(resources), ImageUsageBits::Discard);

        while (!graph->Ready())
        {
            std::this_thread::yield();
        }

        int32_t failures = TickUntilAllRan(*graph, resources) ? 0 : 1;

        if (failures == 0)
        {
            const std::vector<uint32_t> luma = ReadWords(resources, *graph, graph->BufferOf(k_LumaOut),
                                                         static_cast<size_t>(k_Size) * k_Size);
            const std::vector<uint32_t> chroma = ReadWords(resources, *graph, graph->BufferOf(k_ChromaOut),
                                                           static_cast<size_t>(k_ChromaSize) * k_ChromaSize);
            failures += CheckPlane(luma, "Luma", k_Size, LumaByte);
            failures += CheckPlane(chroma, "Chroma", k_ChromaSize, ChromaWord);
        }

        const GraphicsResource nv12 = graph->ImageOf(k_Nv12);

        // the graph destroys its views and waits for its work; the test owns the import
        graph.reset();
        DestroyImport(resources, nv12);

        if (sink.ErrorCount() != 0)
        {
            PrintDiagnostics(sink);
            ++failures;
        }

        return failures;
    }

}

int main(int argc, char* argv[])
{
    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
        .ApplicationName = "LoomViewTest",
    };

    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, k_Needs, config))
    {
        return 1;
    }

    const int32_t failures = RunTest(boot);

    if (failures != 0)
    {
        std::cerr << std::format("LoomViewTest: {} failure(s)\n", failures);
        return 1;
    }

    std::cout << "LoomViewTest: both NV12 plane views, written and read through Loom, match the CPU\n";
    return 0;
}
