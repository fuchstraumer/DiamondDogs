#include "Compile.hpp"
#include "CommandBuffer.hpp"
#include "CommandPool.hpp"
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
#include "Queue.hpp"
#include "RecordContext.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiSystem.hpp"
#include "RhiTypes.hpp"
#include "Semaphore.hpp"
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
#include <vulkan/vulkan_core.h>

// Two graphs on two threads, with one device, one bundle and one ResourceContext. Each round, both threads Compile and
// Realize a graph and poll Ready at the same time. This thread then ticks the graphs one after the other, because every
// graph submits to the general queue, and checks each graph's words against the CPU. Then both threads destroy their
// graphs at the same time. The second part fills the context's timeline slots and expects LM709 from the graph past them.
//
// The other parts are for RealizeInputs::SoleQueue. A submit that waits for the test's own timeline blocks the general
// queue, and a graph on a compute queue must finish all the same: work that it sent to the general queue would not run.
// Then two graphs, one on each queue, tick at the same time on two threads. Last, the graphs and queues that Realize refuses.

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
    constexpr int32_t k_BlockedFrames = 6;
    constexpr int32_t k_OverlappedFrames = 400;

    constexpr loom::ResourceKey<loom::Buffer> k_Words{ "LoomThreads.Words" };
    constexpr loom::ResourceKey<loom::Buffer> k_FrameWords{ "LoomThreads.FrameWords" };
    constexpr loom::PassKey k_Fill{ "LoomThreads.Fill" };
    constexpr loom::PassKey k_FrameWordsPass{ "LoomThreads.FrameWordsPass" };
    constexpr loom::PassKey k_StorageRecord{ "LoomThreads.StorageRecord" };
    constexpr loom::PassKey k_VertexRecord{ "LoomThreads.VertexRecord" };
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

    using BuildFn = void (*)(loom::GraphBuilder&);

    // PCG hash, from Jarzynski and Olano, "Hash Functions for GPU Rendering" (JCGT, 2020)
    uint32_t PcgHash(uint32_t value) noexcept;

    loom::BufferDeclaration WordsDeclaration(loom::ResourceKey<loom::Buffer> key);

    void BuildGraph(loom::GraphBuilder& graph);

    // BuildGraph, a pass that writes LoomFrame's index, and a Record pass that reads the hashes: its storage use names the
    // graphics shader stages too, which a barrier on a compute queue must not have
    void BuildFrameGraph(loom::GraphBuilder& graph);

    void RecordNothing(loom::RecordContext& context);

    // BuildGraph, and a Record pass that uses its buffer as vertices: no compute queue can run it
    void BuildVertexRecordGraph(loom::GraphBuilder& graph);

    void PrintDiagnostics(const loom::CollectingSink& sink);

    std::optional<loom::CompiledGraph> CompileGraph(HeadlessBoot& boot, BuildFn build, loom::DiagnosticSink& sink);

    loom::RealizeInputs InputsOf(HeadlessBoot& boot, loom::DiagnosticSink& sink, rhi::QueueHandle sole_queue);

    // Compiles and realizes `out`, then polls Ready. Leaves out.Graph empty on a failure.
    void MakeGraph(HeadlessBoot& boot, BuildFn build, rhi::QueueHandle sole_queue, ThreadGraph& out);

    // Runs `work(index)` on k_ThreadCount threads that start together, and joins them
    template<typename Work>
    void RunTogether(const Work& work);

    // Copies a graph's buffer out behind its last submit. Empty on a failure.
    std::vector<uint32_t> ReadWords(ResourceContext& resources, const loom::Graph& graph, loom::ResourceKey<loom::Buffer> key);

    int32_t CheckHashes(ResourceContext& resources, const loom::Graph& graph, uint32_t seed);

    // Ticks one frame, then counts the words that differ from the CPU. Returns the failures.
    int32_t TickAndCheck(ResourceContext& resources, loom::Graph& graph, uint32_t seed);

    int32_t RunRound(HeadlessBoot& boot, int32_t round);

    int32_t CountOf(const loom::CollectingSink& sink, loom::DiagnosticCode code);

    // Each of the first k_MaxConsumerTimelines graphs gets a slot. The next one still runs, and reports LM709 once.
    int32_t RunTimelineLimit(HeadlessBoot& boot);

    // Ticks `frames` frames of k_FillParams, each with its own seed. Returns the last seed, or nothing on a failure.
    std::optional<uint32_t> TickFrames(ResourceContext& resources, loom::Graph& graph, int32_t frames, uint32_t first_seed);

    // Waits on the CPU until the graph's last submit finished
    bool WaitForLastSubmit(const rhi::Device& device, const loom::Graph& graph);

    int32_t RunBlockedGeneralQueue(HeadlessBoot& boot, rhi::QueueHandle sole_queue);

    int32_t RunOverlappedTicks(HeadlessBoot& boot, rhi::QueueHandle sole_queue);

    int32_t ExpectRefusal(HeadlessBoot& boot, BuildFn build, const loom::RealizeInputs& inputs, const loom::CollectingSink& sink,
                          loom::RealizeError expected, int32_t expected_reports);

    int32_t RunRefusals(HeadlessBoot& boot, rhi::QueueHandle sole_queue);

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
    const rhi::Device& device = *boot.Device.Rhi().GetDevice();

    if (device.GetComputeQueueCount() == 0u)
    {
        std::cerr << "LoomThreadsTest: the device has no separate compute queue\n";
        return 1;
    }

    const rhi::QueueHandle soleQueue = device.GetComputeQueue(0u);
    failures += RunBlockedGeneralQueue(boot, soleQueue);

    // a graph that reaches the general queue would race the other thread there
    if (failures == 0)
    {
        failures += RunOverlappedTicks(boot, soleQueue);
    }

    failures += RunRefusals(boot, soleQueue);

    if (failures != 0)
    {
        std::cerr << std::format("LoomThreadsTest: {} failure(s)\n", failures);
        return 1;
    }

    std::cout << std::format("LoomThreadsTest: {} rounds of two graphs on two threads match the CPU, LM709 reports the timeline limit, "
                             "and a SoleQueue graph never needs the general queue\n",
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

    loom::BufferDeclaration WordsDeclaration(loom::ResourceKey<loom::Buffer> key)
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
        graph.Declare(WordsDeclaration(k_Words));

        const auto fill = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.Bind("Output", k_Words, loom::AccessModifier::WriteOnly);
            pass.Params(k_FillParams);
            pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
        };

        graph.AddDispatch(k_Fill, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, fill);
    }

    void BuildFrameGraph(loom::GraphBuilder& graph)
    {
        BuildGraph(graph);
        graph.Declare(WordsDeclaration(k_FrameWords));

        const auto frameWords = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomFrameWords", "FrameWordsCS");
            pass.Bind("FrameWords", k_FrameWords, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
        };

        graph.AddDispatch(k_FrameWordsPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, frameWords);

        const auto record = [](loom::RecordBuilder& pass)
        {
            pass.Uses(k_Words, loom::ResourceAccess::Read, loom::BufferUse::Storage);
            pass.Record(Delegate<void(loom::RecordContext&)>::Create<&RecordNothing>());
        };

        graph.AddRecord(k_StorageRecord, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, record);
    }

    void RecordNothing([[maybe_unused]] loom::RecordContext& context)
    {
    }

    void BuildVertexRecordGraph(loom::GraphBuilder& graph)
    {
        BuildGraph(graph);

        const auto record = [](loom::RecordBuilder& pass)
        {
            pass.Uses(k_Words, loom::ResourceAccess::Read, loom::BufferUse::Vertex);
            pass.Record(Delegate<void(loom::RecordContext&)>::Create<&RecordNothing>());
        };

        graph.AddRecord(k_VertexRecord, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, record);
    }

    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("{} {}: {} ({})\n", loom::ToString(diagnostic.Code), loom::ToString(diagnostic.Severity),
                                     loom::SummaryOf(diagnostic.Code), diagnostic.Actual.Text);
        }
    }

    std::optional<loom::CompiledGraph> CompileGraph(HeadlessBoot& boot, BuildFn build, loom::DiagnosticSink& sink)
    {
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        loom::GraphBuilder builder{ "LoomThreads.Graph", "LoomThreads.Shaders" };
        build(builder);

        const loom::CompileInputs inputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
        };

        return loom::Compile(builder, inputs, sink);
    }

    loom::RealizeInputs InputsOf(HeadlessBoot& boot, loom::DiagnosticSink& sink, rhi::QueueHandle sole_queue)
    {
        return loom::RealizeInputs
        {
            .Resources = boot.Gpu.Resources(),
            .Device = *boot.Device.Rhi().GetDevice(),
            .FrameSlots = k_FrameSlots,
            .Timestamps = loom::PassTimestamps::On,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
            .SoleQueue = sole_queue,
        };
    }

    void MakeGraph(HeadlessBoot& boot, BuildFn build, rhi::QueueHandle sole_queue, ThreadGraph& out)
    {
        std::optional<loom::CompiledGraph> compiled = CompileGraph(boot, build, out.Sink);

        if (!compiled.has_value())
        {
            return;
        }

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), InputsOf(boot, out.Sink, sole_queue));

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

    std::vector<uint32_t> ReadWords(ResourceContext& resources, const loom::Graph& graph, loom::ResourceKey<loom::Buffer> key)
    {
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUToCPU;
        info.Usage = BufferUsageBits::TransferDestination;
        info.Size = k_Bytes;
        const rhi::ResourceFuture<GraphicsResource> created = resources.CreateBuffer(info, {});

        if (resources.Wait(created, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << "the readback buffer was not created\n";
            return {};
        }

        const GraphicsResource readback = created.Get();
        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        const rhi::OperationFuture copied = resources.CopyBufferContents(graph.BufferOf(key), readback, std::span{ &afterGraph, 1u });
        const rhi::ResourceFuture<void*> mapped = resources.MapBuffer(readback, k_Bytes, 0u);

        if (resources.Wait(copied, k_TimeoutNs) != rhi::FutureState::Complete ||
            resources.Wait(mapped, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << "the copy or the map failed\n";
            return {};
        }

        const uint32_t* const first = static_cast<const uint32_t*>(mapped.Get());
        std::vector<uint32_t> words(first, first + k_ElementCount);
        const rhi::OperationFuture unmapped = resources.UnmapBuffer(readback, k_Bytes, 0u);
        [[maybe_unused]] const rhi::FutureState unmapState = resources.Wait(unmapped, k_TimeoutNs);
        const rhi::OperationFuture destroyed = resources.DestroyResource(readback);

        if (resources.Wait(destroyed, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << "the readback buffer was not freed\n";
            return {};
        }

        return words;
    }

    int32_t CheckHashes(ResourceContext& resources, const loom::Graph& graph, uint32_t seed)
    {
        const std::vector<uint32_t> words = ReadWords(resources, graph, k_Words);

        if (words.empty())
        {
            return 1;
        }

        int32_t mismatches = 0;

        for (uint32_t index = 0u; index < k_ElementCount; ++index)
        {
            mismatches += words[index] == PcgHash(index ^ seed) ? 0 : 1;
        }

        if (mismatches != 0)
        {
            std::cerr << std::format("{} of {} words differ from the CPU\n", mismatches, k_ElementCount);
            return 1;
        }

        return 0;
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

        return CheckHashes(resources, graph, seed);
    }

    int32_t RunRound(HeadlessBoot& boot, int32_t round)
    {
        std::array<ThreadGraph, k_ThreadCount> graphs;

        const auto make = [&boot, &graphs](int32_t index)
        {
            MakeGraph(boot, &BuildGraph, rhi::QueueHandle{}, graphs[index]);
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
            MakeGraph(boot, &BuildGraph, rhi::QueueHandle{}, graph);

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

    std::optional<uint32_t> TickFrames(ResourceContext& resources, loom::Graph& graph, int32_t frames, uint32_t first_seed)
    {
        uint32_t seed = first_seed;
        int32_t submitted = 0;

        while (submitted < frames)
        {
            seed = first_seed + static_cast<uint32_t>(submitted);
            graph.Set(k_FillParams, FillParams{ .seed = seed, .count = k_ElementCount });
            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

            if (result.Status == loom::TickStatus::Submitted && result.Skipped == 0)
            {
                ++submitted;
                const ConsumerTimelineValue done{ graph.Timeline(), graph.LastSubmit().Value };
                resources.Tick(std::span{ &done, 1u });
                continue;
            }

            if (result.Status != loom::TickStatus::NoFrameSlot || !graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
            {
                std::cerr << std::format("frame {} did not run\n{}", submitted, graph.ExplainLastTick());
                return std::nullopt;
            }
        }

        return seed;
    }

    bool WaitForLastSubmit(const rhi::Device& device, const loom::Graph& graph)
    {
        const rhi::GpuWait last = graph.LastSubmit();
        const VkSemaphore semaphore = last.Semaphore.As<VkSemaphore>();

        const VkSemaphoreWaitInfo info
        {
            VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
            nullptr,
            0,
            1u,
            &semaphore,
            &last.Value
        };

        return vkWaitSemaphores(device.Handle().As<VkDevice>(), &info, k_TimeoutNs) == VK_SUCCESS;
    }

    int32_t RunBlockedGeneralQueue(HeadlessBoot& boot, rhi::QueueHandle sole_queue)
    {
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        ResourceContext& resources = boot.Gpu.Resources();
        ThreadGraph graph;
        MakeGraph(boot, &BuildFrameGraph, sole_queue, graph);

        if (!graph.Graph)
        {
            std::cerr << "blocked queue: the graph was not made\n";
            PrintDiagnostics(graph.Sink);
            return 1;
        }

        // the blocker: an empty command buffer that waits for the gate, and a signal that everything after it follows
        rhi::TimelineSemaphore gate{ device.Handle() };
        rhi::TimelineSemaphore passed{ device.Handle() };
        rhi::CommandPool pool(device.Handle(), rhi::CommandPool::Type::Graphics, device.GetQueueFamilyIndices().Graphics);

        if (pool.AllocateCommandBuffers(1u).IsFailure())
        {
            return 1;
        }

        rhi::CommandBuffer commands(pool.GetCommandBuffer(0u));

        if (commands.Begin().IsFailure() || commands.End().IsFailure())
        {
            return 1;
        }

        const rhi::CommandBufferHandle commandsHandle = commands.Handle();
        const rhi::SemaphoreSubmitInfo gateWait{ gate.Handle(), 1u, rhi::PipelineStage::AllCommands };
        const rhi::SemaphoreSubmitInfo passedSignal{ passed.Handle(), 1u, rhi::PipelineStage::AllCommands };
        const rhi::SubmitInfo blocker{ std::span{ &gateWait, 1u }, std::span{ &commandsHandle, 1u }, std::span{ &passedSignal, 1u } };

        if (rhi::QueueSubmit(device.GetGeneralQueue(), blocker).IsFailure())
        {
            return 1;
        }

        int32_t failures = 0;
        const std::optional<uint32_t> seed = TickFrames(resources, *graph.Graph, k_BlockedFrames, k_BaseSeed);

        if (!seed.has_value() || !WaitForLastSubmit(device, *graph.Graph))
        {
            std::cerr << "blocked queue: the graph did not finish, so some of its work is on the general queue\n";
            ++failures;
        }

        uint64_t passedValue = 0u;
        [[maybe_unused]] const rhi::Result read = passed.GetValue(passedValue);

        if (passedValue != 0u)
        {
            std::cerr << "blocked queue: the general queue was not blocked, so this test proves nothing\n";
            ++failures;
        }

        // always open the gate: the pool and the graph need an idle queue to go
        [[maybe_unused]] const rhi::Result opened = gate.SetValue(1u);
        const VkSemaphore passedSemaphore = passed.Handle().As<VkSemaphore>();
        constexpr uint64_t k_Passed = 1u;

        const VkSemaphoreWaitInfo waitInfo
        {
            VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
            nullptr,
            0,
            1u,
            &passedSemaphore,
            &k_Passed
        };

        [[maybe_unused]] const VkResult drained = vkWaitSemaphores(device.Handle().As<VkDevice>(), &waitInfo, k_TimeoutNs);

        if (failures != 0)
        {
            return failures;
        }

        failures += CheckHashes(resources, *graph.Graph, *seed);
        const std::vector<uint32_t> frameWords = ReadWords(resources, *graph.Graph, k_FrameWords);
        constexpr uint32_t k_LastFrame = static_cast<uint32_t>(k_BlockedFrames - 1);

        if (frameWords.empty() || frameWords.front() != k_LastFrame || frameWords.back() != k_LastFrame + k_ElementCount - 1u)
        {
            std::cerr << "blocked queue: LoomFrame does not hold the last frame's index\n";
            ++failures;
        }

        if (graph.Sink.ErrorCount() != 0)
        {
            PrintDiagnostics(graph.Sink);
            ++failures;
        }

        return failures;
    }

    int32_t RunOverlappedTicks(HeadlessBoot& boot, rhi::QueueHandle sole_queue)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        std::array<ThreadGraph, k_ThreadCount> graphs;
        std::array<std::optional<uint32_t>, k_ThreadCount> seeds;

        // thread 0 has the general queue, as an editor does, and thread 1 the compute queue
        const auto run = [&boot, &resources, &graphs, &seeds, sole_queue](int32_t index)
        {
            const rhi::QueueHandle queue = index == 0 ? rhi::QueueHandle{} : sole_queue;
            MakeGraph(boot, &BuildFrameGraph, queue, graphs[index]);

            if (graphs[index].Graph)
            {
                seeds[index] = TickFrames(resources, *graphs[index].Graph, k_OverlappedFrames, k_BaseSeed * static_cast<uint32_t>(index + 1));
            }
        };

        RunTogether(run);
        int32_t failures = 0;

        for (int32_t index = 0; index < k_ThreadCount; ++index)
        {
            const bool checked = seeds[index].has_value() && CheckHashes(resources, *graphs[index].Graph, *seeds[index]) == 0;

            if (!checked || graphs[index].Sink.ErrorCount() != 0)
            {
                std::cerr << std::format("overlapped ticks: thread {} failed\n", index);
                PrintDiagnostics(graphs[index].Sink);
                ++failures;
            }
        }

        return failures;
    }

    int32_t ExpectRefusal(HeadlessBoot& boot, BuildFn build, const loom::RealizeInputs& inputs, const loom::CollectingSink& sink,
                          loom::RealizeError expected, int32_t expected_reports)
    {
        std::optional<loom::CompiledGraph> compiled = CompileGraph(boot, build, inputs.Sink);

        if (!compiled.has_value())
        {
            std::cerr << "refusals: Compile failed\n";
            PrintDiagnostics(sink);
            return 1;
        }

        const loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), inputs);
        const int32_t reported = CountOf(sink, loom::DiagnosticCode::LM710);

        if (realized.has_value() || realized.error() != expected || reported != expected_reports)
        {
            std::cerr << std::format("refusals: expected {} with {} LM710, got {} with {}\n", loom::ToString(expected),
                                     expected_reports, realized.has_value() ? "a graph" : loom::ToString(realized.error()), reported);
            return 1;
        }

        return 0;
    }

    int32_t RunRefusals(HeadlessBoot& boot, rhi::QueueHandle sole_queue)
    {
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        int32_t failures = 0;

        loom::CollectingSink generalSink;
        const loom::RealizeInputs general = InputsOf(boot, generalSink, device.GetGeneralQueue());
        failures += ExpectRefusal(boot, &BuildGraph, general, generalSink, loom::RealizeError::SoleQueueUnusable, 0);

        loom::CollectingSink bothSink;
        loom::RealizeInputs both = InputsOf(boot, bothSink, sole_queue);
        both.AsyncComputeQueue = sole_queue;
        failures += ExpectRefusal(boot, &BuildGraph, both, bothSink, loom::RealizeError::SoleQueueUnusable, 0);

        loom::CollectingSink vertexSink;
        const loom::RealizeInputs vertex = InputsOf(boot, vertexSink, sole_queue);
        failures += ExpectRefusal(boot, &BuildVertexRecordGraph, vertex, vertexSink, loom::RealizeError::SoleQueueGraphicsWork, 1);
        return failures;
    }

}
