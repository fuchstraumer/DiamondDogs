#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceStage.hpp"
#include "FramePlan.hpp"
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
#include <array>
#include <atomic>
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

// Two graphs on two threads, with one device, one bundle and one ResourceContext. Each round, both threads Compile and
// Realize a graph and poll Ready at the same time. This thread then ticks the graphs one after the other, because every
// graph submits to the general queue, and checks each graph's words against the CPU. Then both threads destroy their
// graphs at the same time. The second part fills the context's timeline slots and expects LM709 from the graph past them.

namespace
{
    namespace host = loom_threads_test_shaders;
    using FillParams = host::LoomHashFill::HashFillCS::Params<host::CookProfile::Spirv>;

    constexpr uint32_t k_ElementCount = 4096u;
    constexpr size_t k_Bytes = sizeof(uint32_t) * k_ElementCount;
    constexpr uint32_t k_BaseSeed = 0x9E3779B9u;
    constexpr int32_t k_FrameSlots = 2;
    constexpr int32_t k_ThreadCount = 2;
    constexpr int32_t k_Rounds = 24;
    constexpr uint64_t k_TimeoutNs = 5'000'000'000ull;

    constexpr loom::ResourceKey<loom::Buffer> k_Words{ "LoomThreads.Words" };
    constexpr loom::PassKey k_Fill{ "LoomThreads.Fill" };
    constexpr loom::ParamsKey<FillParams> k_FillParams{ "LoomThreads.FillParams" };

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = LOOM_THREADS_TEST_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    // One thread's graph and its own sink. The sink is declared first, so that it outlives the graph.
    struct ThreadGraph
    {
        loom::CollectingSink Sink;
        std::unique_ptr<loom::Graph> Graph;
    };

    // PCG hash, from Jarzynski and Olano, "Hash Functions for GPU Rendering" (JCGT, 2020)
    uint32_t PcgHash(uint32_t value) noexcept;

    void BuildGraph(loom::GraphBuilder& graph);

    void PrintDiagnostics(const loom::CollectingSink& sink);

    // Compiles and realizes `out`, then polls Ready. Leaves out.Graph empty on a failure.
    void MakeGraph(HeadlessBoot& boot, ThreadGraph& out);

    // Runs `work(index)` on k_ThreadCount threads that start together, and joins them
    template<typename Work>
    void RunTogether(const Work& work);

    // Ticks one frame, then counts the words that differ from the CPU. Returns the failures.
    int32_t TickAndCheck(ResourceContext& resources, loom::Graph& graph, uint32_t seed);

    int32_t RunRound(HeadlessBoot& boot, int32_t round);

    int32_t CountOf(const loom::CollectingSink& sink, loom::DiagnosticCode code);

    // Each of the first k_MaxConsumerTimelines graphs gets a slot. The next one still runs, and reports LM709 once.
    int32_t RunTimelineLimit(HeadlessBoot& boot);

}

int main(int argc, char* argv[])
{
    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
        .ApplicationName = "LoomThreadsTest",
    };

    const std::span<const bootstrap::Need> needs = bootstrap::ShaderObjectNeeds();
    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, needs, config))
    {
        return 1;
    }

    int32_t failures = 0;

    for (int32_t round = 0; round < k_Rounds && failures == 0; ++round)
    {
        failures += RunRound(boot, round);
    }

    failures += RunTimelineLimit(boot);

    if (failures != 0)
    {
        std::cerr << std::format("LoomThreadsTest: {} failure(s)\n", failures);
        return 1;
    }

    std::cout << std::format("LoomThreadsTest: {} rounds of two graphs on two threads match the CPU, and LM709 reports the timeline limit\n",
                             k_Rounds);
    return 0;
}

namespace
{

    uint32_t PcgHash(uint32_t value) noexcept
    {
        const uint32_t state = value * 747796405u + 2891336453u;
        const uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
        return (word >> 22u) ^ word;
    }

    void BuildGraph(loom::GraphBuilder& graph)
    {
        graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));

        graph.Declare(loom::BufferDeclaration
        {
            .Key = k_Words,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(static_cast<int64_t>(k_Bytes)),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        });

        const auto fill = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.Bind("Output", k_Words, loom::AccessModifier::WriteOnly);
            pass.Params(k_FillParams);
            pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
        };

        graph.AddDispatch(k_Fill, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, fill);
    }

    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("{} {}: {} ({})\n", loom::ToString(diagnostic.Code), loom::ToString(diagnostic.Severity),
                                     loom::SummaryOf(diagnostic.Code), diagnostic.Actual.Text);
        }
    }

    void MakeGraph(HeadlessBoot& boot, ThreadGraph& out)
    {
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        loom::GraphBuilder builder{ "LoomThreads.Graph", "LoomThreads.Shaders" };
        BuildGraph(builder);

        const loom::CompileInputs inputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, inputs, out.Sink);

        if (!compiled.has_value())
        {
            return;
        }

        const loom::RealizeInputs realizeInputs
        {
            .Resources = boot.Gpu.Resources(),
            .Device = device,
            .FrameSlots = k_FrameSlots,
            .Timestamps = loom::PassTimestamps::On,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = out.Sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            return;
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (!(*realized)->Ready())
        {
            if (std::chrono::steady_clock::now() >= deadline)
            {
                return;
            }

            std::this_thread::yield();
        }

        out.Graph = std::move(*realized);
    }

    template<typename Work>
    void RunTogether(const Work& work)
    {
        std::atomic<int32_t> waiting{ k_ThreadCount };
        std::array<std::jthread, k_ThreadCount> threads;

        const auto startTogether = [&waiting, &work](int32_t index)
        {
            waiting.fetch_sub(1, std::memory_order_acq_rel);

            while (waiting.load(std::memory_order_acquire) > 0)
            {
                std::this_thread::yield();
            }

            work(index);
        };

        for (int32_t index = 0; index < k_ThreadCount; ++index)
        {
            threads[index] = std::jthread{ startTogether, index };
        }
    }

    int32_t TickAndCheck(ResourceContext& resources, loom::Graph& graph, uint32_t seed)
    {
        graph.Set(k_FillParams, FillParams{ .seed = seed, .count = k_ElementCount });
        const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

        if (result.Status != loom::TickStatus::Submitted || result.Ran != 1)
        {
            std::cerr << "Tick did not run the frame\n" << graph.ExplainLastTick();
            return 1;
        }

        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUToCPU;
        info.Usage = BufferUsageBits::TransferDestination;
        info.Size = k_Bytes;
        const rhi::ResourceFuture<GraphicsResource> created = resources.CreateBuffer(info, {});

        if (resources.Wait(created, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << "the readback buffer was not created\n";
            return 1;
        }

        const GraphicsResource readback = created.Get();
        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        const rhi::OperationFuture copied = resources.CopyBufferContents(graph.BufferOf(k_Words), readback, std::span{ &afterGraph, 1u });
        const rhi::ResourceFuture<void*> mapped = resources.MapBuffer(readback, k_Bytes, 0u);
        int32_t mismatches = 0;

        if (resources.Wait(copied, k_TimeoutNs) != rhi::FutureState::Complete ||
            resources.Wait(mapped, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << "the copy or the map failed\n";
            return 1;
        }

        const std::span<const uint32_t> words{ static_cast<const uint32_t*>(mapped.Get()), k_ElementCount };

        for (uint32_t index = 0u; index < k_ElementCount; ++index)
        {
            mismatches += words[index] == PcgHash(index ^ seed) ? 0 : 1;
        }

        const rhi::OperationFuture unmapped = resources.UnmapBuffer(readback, k_Bytes, 0u);
        [[maybe_unused]] const rhi::FutureState unmapState = resources.Wait(unmapped, k_TimeoutNs);
        const rhi::OperationFuture destroyed = resources.DestroyResource(readback);

        if (resources.Wait(destroyed, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << "the readback buffer was not freed\n";
            return 1;
        }

        if (mismatches != 0)
        {
            std::cerr << std::format("{} of {} words differ from the CPU\n", mismatches, k_ElementCount);
            return 1;
        }

        return 0;
    }

    int32_t RunRound(HeadlessBoot& boot, int32_t round)
    {
        std::array<ThreadGraph, k_ThreadCount> graphs;

        const auto make = [&boot, &graphs](int32_t index)
        {
            MakeGraph(boot, graphs[index]);
        };

        const auto destroy = [&graphs](int32_t index)
        {
            graphs[index].Graph.reset();
        };

        RunTogether(make);
        int32_t failures = 0;

        for (int32_t index = 0; index < k_ThreadCount; ++index)
        {
            if (!graphs[index].Graph)
            {
                std::cerr << std::format("round {}: thread {} made no graph\n", round, index);
                ++failures;
                continue;
            }

            const uint32_t seed = k_BaseSeed + static_cast<uint32_t>(round * k_ThreadCount + index);
            failures += TickAndCheck(boot.Gpu.Resources(), *graphs[index].Graph, seed);
        }

        RunTogether(destroy);

        for (const ThreadGraph& graph : graphs)
        {
            if (graph.Sink.ErrorCount() != 0 || graph.Sink.WarningCount() != 0)
            {
                PrintDiagnostics(graph.Sink);
                ++failures;
            }
        }

        return failures;
    }

    int32_t CountOf(const loom::CollectingSink& sink, loom::DiagnosticCode code)
    {
        int32_t count = 0;

        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            count += diagnostic.Code == code ? 1 : 0;
        }

        return count;
    }

    int32_t RunTimelineLimit(HeadlessBoot& boot)
    {
        std::array<ThreadGraph, k_MaxConsumerTimelines + 1> graphs;
        int32_t failures = 0;

        for (int32_t index = 0; index <= k_MaxConsumerTimelines; ++index)
        {
            ThreadGraph& graph = graphs[index];
            MakeGraph(boot, graph);

            if (!graph.Graph)
            {
                std::cerr << std::format("timeline limit: graph {} was not made\n", index);
                PrintDiagnostics(graph.Sink);
                return failures + 1;
            }

            failures += TickAndCheck(boot.Gpu.Resources(), *graph.Graph, k_BaseSeed + static_cast<uint32_t>(index));
            const int32_t expected = index == k_MaxConsumerTimelines ? 1 : 0;
            const int32_t reported = CountOf(graph.Sink, loom::DiagnosticCode::LM709);

            if (reported != expected || graph.Sink.ErrorCount() != 0)
            {
                std::cerr << std::format("timeline limit: graph {} reported LM709 {} time(s), expected {}\n", index, reported, expected);
                PrintDiagnostics(graph.Sink);
                ++failures;
            }
        }

        return failures;
    }

}
