#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceStage.hpp"
#include "FramePlan.hpp"
#include "GpuTimers.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.host.hpp"
#include "SpineNeeds.hpp"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// Loom's async compute on a real device, headless. Three passes, each a read after the write of the pass before it:
//  - Fill (AsyncCompute) hashes each index with this frame's seed into A;
//  - Again (Graphics) hashes A into B: a graphics read of a compute write;
//  - AgainAsync (AsyncCompute) hashes B into C: a compute read of a graphics write.
// From the second frame on, Fill's write of A also waits for the last frame's graphics read (a write after a read on
// the other queue). The seed changes every frame, so a read of the last frame's data shows in the words, and
// synchronization validation (ValidationLayers::Full) reports a missing wait as a hazard. The graph runs twice: with a
// compute queue (two lanes), and with none (the fallback, one lane). A, B and C are then copied out behind the graph's
// timeline, which the frame's last batch signals only after the compute lane's last segment.

namespace
{
    namespace host = loom_async_test_shaders;
    using FillParams = host::LoomHashFill::HashFillCS::Params<host::CookProfile::Spirv>;
    using AgainParams = host::LoomHashFill::HashAgainCS::Params<host::CookProfile::Spirv>;

    // large enough that the passes of one frame overlap the work around them
    constexpr uint32_t k_ElementCount = 1u << 20u;
    constexpr size_t k_Bytes = sizeof(uint32_t) * k_ElementCount;
    constexpr uint32_t k_BaseSeed = 0x9E3779B9u;
    constexpr int32_t k_FrameSlots = 2;
    // A long run, and a one-frame run: in the first frame nothing delays the graphics queue, so a graphics pass with a
    // missing wait reads the compute pass's buffer before the compute pass writes it
    constexpr int32_t k_LongRun = 8;
    constexpr int32_t k_FirstFrameOnly = 1;
    constexpr int32_t k_PassCount = 3;
    constexpr uint64_t k_TimeoutNs = 5'000'000'000ull;

    constexpr loom::ResourceKey<loom::Buffer> k_A{ "LoomAsync.A" };
    constexpr loom::ResourceKey<loom::Buffer> k_B{ "LoomAsync.B" };
    constexpr loom::ResourceKey<loom::Buffer> k_C{ "LoomAsync.C" };
    constexpr loom::PassKey k_Fill{ "LoomAsync.Fill" };
    constexpr loom::PassKey k_Again{ "LoomAsync.Again" };
    constexpr loom::PassKey k_AgainAsync{ "LoomAsync.AgainAsync" };
    constexpr loom::ParamsKey<FillParams> k_FillParams{ "LoomAsync.FillParams" };
    constexpr loom::ParamsKey<AgainParams> k_AgainParams{ "LoomAsync.AgainParams" };

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = LOOM_ASYNC_TEST_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    // PCG hash, from Jarzynski and Olano, "Hash Functions for GPU Rendering" (JCGT, 2020)
    uint32_t PcgHash(uint32_t value) noexcept
    {
        const uint32_t state = value * 747796405u + 2891336453u;
        const uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
        return (word >> 22u) ^ word;
    }

    // The words of A, B and C after a frame with `seed`: one, two and three hashes
    uint32_t Expected(uint32_t index, uint32_t seed, int32_t hashes) noexcept
    {
        uint32_t value = index ^ seed;

        for (int32_t hash = 0; hash < hashes; ++hash)
        {
            value = PcgHash(value);
        }

        return value;
    }

    loom::BufferDeclaration ChainBuffer(loom::ResourceKey<loom::Buffer> key)
    {
        return loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(static_cast<int64_t>(k_Bytes)),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        };
    }

    void BuildGraph(loom::GraphBuilder& graph)
    {
        graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
        graph.Declare(ChainBuffer(k_A));
        graph.Declare(ChainBuffer(k_B));
        graph.Declare(ChainBuffer(k_C));

        const auto fill = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.Bind("Output", k_A, loom::AccessModifier::WriteOnly);
            pass.Params(k_FillParams);
            pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
        };

        const auto again = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashAgainCS");
            pass.Bind("Hashed", k_A);
            pass.Bind("Output2", k_B, loom::AccessModifier::WriteOnly);
            pass.Params(k_AgainParams);
            pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
        };

        const auto againAsync = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashAgainCS");
            pass.Bind("Hashed", k_B);
            pass.Bind("Output2", k_C, loom::AccessModifier::WriteOnly);
            pass.Params(k_AgainParams);
            pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
        };

        graph.AddDispatch(k_Fill, loom::RunPolicy::EveryFrame, loom::QueueAffinity::AsyncCompute, fill);
        graph.AddDispatch(k_Again, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, again);
        graph.AddDispatch(k_AgainAsync, loom::RunPolicy::EveryFrame, loom::QueueAffinity::AsyncCompute, againAsync);
    }

    void PrintDiagnostics(const loom::CollectingSink& sink, std::string_view name)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("[{}] {} {}: {} (pass '{}', resource '{}')\n", name, loom::ToString(diagnostic.Code),
                                     loom::ToString(diagnostic.Severity), loom::SummaryOf(diagnostic.Code),
                                     diagnostic.Pass.Name, diagnostic.Resource.Name);
        }
    }

    std::unique_ptr<loom::Graph> CompileAndRealize(HeadlessBoot& boot, loom::CollectingSink& sink, rhi::QueueHandle compute_queue,
                                                   std::string_view name)
    {
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        loom::GraphBuilder builder{ "LoomAsync.Graph", "LoomAsync.Shaders" };
        BuildGraph(builder);

        const loom::CompileInputs inputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, inputs, sink);

        if (!compiled.has_value())
        {
            std::cerr << std::format("[{}] Compile failed\n", name);
            PrintDiagnostics(sink, name);
            return nullptr;
        }

        const loom::RealizeInputs realizeInputs
        {
            .Resources = boot.Gpu.Resources(),
            .Device = device,
            .FrameSlots = k_FrameSlots,
            .Timestamps = loom::PassTimestamps::On,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
            .Debug = loom::LoomDebugModes{},
            .AsyncComputeQueue = compute_queue,
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            std::cerr << std::format("[{}] Realize refused the graph: {}\n", name, loom::ToString(realized.error()));
            return nullptr;
        }

        return std::move(*realized);
    }

    // Ticks `frames` whole frames, each with its own seed. Returns the seed of the last one, or nothing on a failure.
    std::optional<uint32_t> TickFrames(loom::Graph& graph, ResourceContext& resources, int32_t frames, std::string_view name)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);
        int32_t submitted = 0;
        uint32_t seed = k_BaseSeed;

        while (!graph.Ready() && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
        }

        while (submitted < frames && std::chrono::steady_clock::now() < deadline)
        {
            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });
            seed = k_BaseSeed + static_cast<uint32_t>(submitted);
            graph.Set(k_FillParams, FillParams{ .seed = seed, .count = k_ElementCount });

            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

            if (result.Status == loom::TickStatus::Submitted && result.Ran == k_PassCount)
            {
                ++submitted;
                continue;
            }

            if (result.Status == loom::TickStatus::NoFrameSlot)
            {
                if (!graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
                {
                    std::cerr << std::format("[{}] the frame slot did not come free\n", name);
                    return std::nullopt;
                }

                continue;
            }

            std::cerr << std::format("[{}] Tick did not run the whole frame\n{}", name, graph.ExplainLastTick());
            return std::nullopt;
        }

        if (submitted != frames)
        {
            std::cerr << std::format("[{}] timed out after {} frames\n", name, submitted);
            return std::nullopt;
        }

        return seed;
    }

    // Copies `source` out behind the graph's last submit, and counts the words that differ from the CPU
    int32_t CheckBuffer(ResourceContext& resources, const loom::Graph& graph, GraphicsResource source, std::string_view buffer,
                        std::string_view name, uint32_t seed, int32_t hashes)
    {
        BufferCreateInfo readbackInfo{};
        readbackInfo.Domain = ResourceDomain::GPUToCPU;
        readbackInfo.Usage = BufferUsageBits::TransferDestination;
        readbackInfo.Size = k_Bytes;
        rhi::ResourceFuture<GraphicsResource> readbackReply = resources.CreateBuffer(readbackInfo, {});

        if (resources.Wait(readbackReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << std::format("[{}] the {} readback buffer was not created\n", name, buffer);
            return 1;
        }

        const GraphicsResource readback = readbackReply.Get();
        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        rhi::OperationFuture copyReply = resources.CopyBufferContents(source, readback, std::span{ &afterGraph, 1u });
        rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(readback, k_Bytes, 0u);
        int32_t mismatches = 0;

        if (resources.Wait(copyReply, k_TimeoutNs) != rhi::FutureState::Complete ||
            resources.Wait(mapReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << std::format("[{}] the {} copy or map failed\n", name, buffer);
            mismatches = 1;
        }
        else
        {
            const std::span<const uint32_t> words{ static_cast<const uint32_t*>(mapReply.Get()), k_ElementCount };

            for (uint32_t index = 0u; index < k_ElementCount; ++index)
            {
                const uint32_t want = Expected(index, seed, hashes);

                if (words[index] == want)
                {
                    continue;
                }

                if (mismatches < 8)
                {
                    std::cerr << std::format("[{}] {} word {}: expected 0x{:08X}, got 0x{:08X}\n", name, buffer, index, want,
                                             words[index]);
                }

                ++mismatches;
            }

            rhi::OperationFuture unmapReply = resources.UnmapBuffer(readback, k_Bytes, 0u);
            [[maybe_unused]] const rhi::FutureState unmapped = resources.Wait(unmapReply, k_TimeoutNs);
        }

        rhi::OperationFuture destroyReply = resources.DestroyResource(readback);
        [[maybe_unused]] const rhi::FutureState destroyed = resources.Wait(destroyReply, k_TimeoutNs);

        if (mismatches != 0)
        {
            std::cerr << std::format("[{}] {}: {} of {} words differ from the CPU\n", name, buffer, mismatches, k_ElementCount);
            return 1;
        }

        std::cout << std::format("[{}] {}: {} words match the CPU\n", name, buffer, k_ElementCount);
        return 0;
    }

    // With timestamps on, the latest frame's merged block has one scope per pass, from both lanes
    int32_t CheckTimings(const loom::Graph& graph, std::string_view name)
    {
        const std::optional<rhi::GpuTimingBlock> timings = graph.LatestTimings();

        if (!timings.has_value())
        {
            std::cerr << std::format("[{}] no timings were collected\n", name);
            return 1;
        }

        for (const rhi::GpuTiming& timing : timings->Timings)
        {
            std::cout << std::format("[{}] pass time: {:.1f} us\n", name, timing.Nanoseconds / 1000.0);
        }

        if (timings->Timings.size() != static_cast<size_t>(k_PassCount))
        {
            std::cerr << std::format("[{}] {} timer scopes, expected {}\n", name, timings->Timings.size(), k_PassCount);
            return 1;
        }

        return 0;
    }

    int32_t RunScenario(HeadlessBoot& boot, rhi::QueueHandle compute_queue, bool expect_async, int32_t frames,
                        std::string_view name)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        loom::CollectingSink sink;
        std::unique_ptr<loom::Graph> graph = CompileAndRealize(boot, sink, compute_queue, name);

        if (!graph)
        {
            return 1;
        }

        int32_t failures = 0;

        if (graph->RunsAsyncCompute() != expect_async)
        {
            std::cerr << std::format("[{}] RunsAsyncCompute is {}, expected {}\n", name, graph->RunsAsyncCompute(), expect_async);
            ++failures;
        }

        graph->Set(k_AgainParams, AgainParams{ .count = k_ElementCount });
        const std::optional<uint32_t> seed = TickFrames(*graph, resources, frames, name);

        if (seed.has_value())
        {
            std::cout << std::format("[{}] the last frame:\n{}", name, graph->ExplainLastTick());
            failures += CheckBuffer(resources, *graph, graph->BufferOf(k_A), "A", name, *seed, 1);
            failures += CheckBuffer(resources, *graph, graph->BufferOf(k_B), "B", name, *seed, 2);
            failures += CheckBuffer(resources, *graph, graph->BufferOf(k_C), "C", name, *seed, 3);

            // a later Tick collects the timer blocks of the frames that finished
            const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
            resources.Tick(std::span{ &pending, 1u });
            [[maybe_unused]] const bool slotFree = graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs));
            [[maybe_unused]] const loom::TickResult collect = graph->Tick(std::chrono::duration<double>{ 1.0 / 60.0 });
            failures += CheckTimings(*graph, name);
        }
        else
        {
            ++failures;
        }

        // the graph waits for its own work, on both queues, then frees A, B and C
        graph.reset();

        if (sink.ErrorCount() != 0)
        {
            PrintDiagnostics(sink, name);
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
        .ApplicationName = "LoomAsyncTest",
    };

    const std::span<const bootstrap::Need> needs = bootstrap::ShaderObjectNeeds();
    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, needs, config))
    {
        return 1;
    }

    const rhi::Device& device = *boot.Device.Rhi().GetDevice();

    if (device.GetComputeQueueCount() == 0u)
    {
        std::cerr << "LoomAsyncTest: the device has no separate compute queue\n";
        return 1;
    }

    int32_t failures = 0;
    failures += RunScenario(boot, device.GetComputeQueue(0u), true, k_LongRun, "async");
    failures += RunScenario(boot, device.GetComputeQueue(0u), true, k_FirstFrameOnly, "async-first-frame");
    failures += RunScenario(boot, rhi::QueueHandle{}, false, k_LongRun, "fallback");

    if (failures != 0)
    {
        std::cerr << std::format("LoomAsyncTest: {} failure(s)\n", failures);
        return 1;
    }

    std::cout << "LoomAsyncTest: the chain across the compute and graphics queues matches the CPU, with and without a compute queue\n";
    return 0;
}
