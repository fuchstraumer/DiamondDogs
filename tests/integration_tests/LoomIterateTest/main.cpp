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
#include "Iteration.hpp"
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
#include "RhiFlags.hpp"
#include "RhiSystem.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.host.hpp"
#include "SpineNeeds.hpp"
#include <algorithm>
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

// The worked example of Loom's iterated passes, on a real device, headless. One sequence, all of it in one pass group.
// The two SeedCS passes are independent, so they are in one parallel scope:
//  - Scan: SeedCS writes the input into the ping-pong's Initial() member. AddIterated then adds 13 ScanStepCS passes;
//    step i reads Read(it) and writes Write(it), with stride 2^i as StaticParams. After the family, Last() names the
//    member that holds the prefix sum.
//  - Sort: SeedCS writes the keys, and AddIterated adds the 78 (k, j) steps of a bitonic sort network, in place on one
//    buffer. A table built before the family gives each index its (k, j).
// Every pass is OnTrigger, and each frame fires them all with one Trigger of the group. The test also triggers a key
// that names nothing (LM706, once) and checks that Trigger of the family key finds it. Both results are compared with
// the CPU, word for word. Synchronization validation checks the barriers between the steps.

namespace
{
    namespace host = loom_iterate_test_shaders;
    using SeedParams = host::LoomIterate::SeedCS::Params<host::CookProfile::Spirv>;
    using ScanParams = host::LoomIterate::ScanStepCS::Params<host::CookProfile::Spirv>;
    using SortParams = host::LoomIterate::BitonicStepCS::Params<host::CookProfile::Spirv>;

    // not a multiple of the workgroup size: the bounds checks run too
    constexpr uint32_t k_ScanCount = 4099u;
    // the strides 1, 2, 4 .. 4096: the smallest power of two not below k_ScanCount is 2^13
    constexpr uint32_t k_ScanSteps = 13u;
    // the bitonic network needs a power of two
    constexpr uint32_t k_SortCount = 4096u;
    constexpr uint32_t k_ScanSeed = 0x9E3779B9u;
    constexpr uint32_t k_SortSeed = 0x2545F491u;
    // keeps each scan input below 2^12, so no sum overflows (the CPU wraps the same way in any case)
    constexpr uint32_t k_ScanShift = 20u;
    constexpr int32_t k_FrameSlots = 2;
    constexpr int32_t k_Ticks = 3;
    constexpr uint64_t k_TimeoutNs = 5'000'000'000ull;

    constexpr loom::ResourceKey<loom::Buffer> k_ScanValues{ "LoomIterate.ScanValues" };
    constexpr loom::ResourceKey<loom::Buffer> k_SortKeys{ "LoomIterate.SortKeys" };
    constexpr loom::SequenceKey k_Steps{ "LoomIterate.Steps" };
    constexpr loom::PassGroupKey k_Work{ "LoomIterate.Work" };
    constexpr loom::PassKey k_SeedScan{ "LoomIterate.SeedScan" };
    constexpr loom::PassKey k_ScanStep{ "LoomIterate.ScanStep" };
    constexpr loom::PassKey k_SeedSort{ "LoomIterate.SeedSort" };
    constexpr loom::PassKey k_SortStep{ "LoomIterate.SortStep" };
    constexpr loom::PassKey k_NoSuchPass{ "LoomIterate.NoSuchPass" };

    constexpr loom::RunPolicy k_OnTrigger = loom::RunPolicy::OnTrigger;
    constexpr loom::QueueAffinity k_Graphics = loom::QueueAffinity::Graphics;

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = LOOM_ITERATE_TEST_MANIFEST,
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

    std::vector<uint32_t> Seeded(uint32_t count, uint32_t seed, uint32_t shift)
    {
        std::vector<uint32_t> values(count);

        for (uint32_t index = 0u; index < count; ++index)
        {
            values[index] = PcgHash(index ^ seed) >> shift;
        }

        return values;
    }

    std::vector<uint32_t> ExpectedScan()
    {
        std::vector<uint32_t> values = Seeded(k_ScanCount, k_ScanSeed, k_ScanShift);
        uint32_t sum = 0u;

        for (uint32_t& value : values)
        {
            sum += value;
            value = sum;
        }

        return values;
    }

    std::vector<uint32_t> ExpectedSort()
    {
        std::vector<uint32_t> values = Seeded(k_SortCount, k_SortSeed, 0u);
        std::ranges::sort(values);
        return values;
    }

    // One step of the bitonic network: blockSize k is the size of the sequences being merged, distance j the gap
    // between the two values compared.
    struct BitonicStep
    {
        uint32_t BlockSize;
        uint32_t Distance;
    };

    // The nested (k, j) loops of the network, flattened, so that AddIterated's index picks one step
    std::vector<BitonicStep> BitonicSteps(uint32_t count)
    {
        std::vector<BitonicStep> steps;

        for (uint32_t blockSize = 2u; blockSize <= count; blockSize <<= 1u)
        {
            for (uint32_t distance = blockSize >> 1u; distance > 0u; distance >>= 1u)
            {
                steps.push_back(BitonicStep{ .BlockSize = blockSize, .Distance = distance });
            }
        }

        return steps;
    }

    loom::BufferDeclaration Values(loom::ResourceKey<loom::Buffer> key, uint32_t count)
    {
        return loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(int64_t{ count } * 4),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        };
    }

    // Builds the graph, and returns the key that holds the prefix sum: Last() of the ping-pong.
    loom::ResourceKey<loom::Buffer> BuildGraph(loom::GraphBuilder& graph)
    {
        const loom::PingPong<loom::Buffer> scan = graph.DeclarePingPong(Values(k_ScanValues, k_ScanCount));
        graph.Declare(Values(k_SortKeys, k_SortCount));
        const std::vector<BitonicStep> sortSteps = BitonicSteps(k_SortCount);

        const auto seedScan = [&scan](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomIterate", "SeedCS");
            pass.Bind("Seeded", scan.Initial(), loom::AccessModifier::WriteOnly);
            pass.StaticParams(SeedParams{ .seed = k_ScanSeed, .count = k_ScanCount, .shift = k_ScanShift });
            pass.DispatchThreads(static_cast<int32_t>(k_ScanCount), 1, 1);
        };

        const auto scanStep = [&scan](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
        {
            pass.Shader("LoomIterate", "ScanStepCS");
            pass.Bind("ScanIn", scan.Read(iteration), loom::AccessModifier::ReadOnly);
            pass.Bind("ScanOut", scan.Write(iteration), loom::AccessModifier::WriteOnly);
            pass.StaticParams(ScanParams{ .stride = 1u << iteration.Index, .count = k_ScanCount });
            pass.DispatchThreads(static_cast<int32_t>(k_ScanCount), 1, 1);
        };

        const auto seedSort = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomIterate", "SeedCS");
            pass.Bind("Seeded", k_SortKeys, loom::AccessModifier::WriteOnly);
            pass.StaticParams(SeedParams{ .seed = k_SortSeed, .count = k_SortCount, .shift = 0u });
            pass.DispatchThreads(static_cast<int32_t>(k_SortCount), 1, 1);
        };

        const auto sortStep = [&sortSteps](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
        {
            const BitonicStep& step = sortSteps[iteration.Index];
            pass.Shader("LoomIterate", "BitonicStepCS");
            pass.Bind("SortKeys", k_SortKeys);
            pass.StaticParams(SortParams{ .blockSize = step.BlockSize, .distance = step.Distance, .count = k_SortCount });
            pass.DispatchThreads(static_cast<int32_t>(k_SortCount), 1, 1);
        };

        const auto steps = [&](loom::SequenceBuilder& sequence)
        {
            const loom::PassGroupScope work = sequence.OpenGroup(k_Work);
            loom::ParallelScope seeds = sequence.OpenParallel();
            sequence.AddDispatch(k_SeedScan, k_OnTrigger, k_Graphics, seedScan);
            sequence.AddDispatch(k_SeedSort, k_OnTrigger, k_Graphics, seedSort);
            seeds.Close();
            sequence.AddIterated(k_ScanStep, k_ScanSteps, k_OnTrigger, k_Graphics, scanStep);
            sequence.AddIterated(k_SortStep, static_cast<uint32_t>(sortSteps.size()), k_OnTrigger, k_Graphics, sortStep);
        };

        graph.AddSequence(k_Steps, steps);
        return scan.Last();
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

    std::unique_ptr<loom::Graph> CompileAndRealize(HeadlessBoot& boot, loom::CollectingSink& sink,
                                                   const loom::GraphBuilder& builder)
    {
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();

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
            std::cerr << "Compile failed\n";
            PrintDiagnostics(sink);
            return nullptr;
        }

        const loom::RealizeInputs realizeInputs
        {
            .Resources = boot.Gpu.Resources(),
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

    // Each frame: one Trigger of the group, then Tick until that frame is submitted. A submitted Tick must run every
    // pass of the group.
    bool TickFrames(loom::Graph& graph, ResourceContext& resources)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);
        const int32_t passCount = graph.Compiled().PassCount();
        int32_t submitted = 0;

        while (!graph.Ready() && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
        }

        while (submitted < k_Ticks && std::chrono::steady_clock::now() < deadline)
        {
            if (!graph.Trigger(k_Work))
            {
                std::cerr << "Trigger of the group found no group\n";
                return false;
            }

            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });

            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

            switch (result.Status)
            {
            case loom::TickStatus::Submitted:
                if (result.Ran != passCount)
                {
                    std::cerr << std::format("a submitted Tick ran {} of {} passes:\n{}", result.Ran, passCount,
                                             graph.ExplainLastTick());
                    return false;
                }

                ++submitted;
                break;
            case loom::TickStatus::NoFrameSlot:
                if (!graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
                {
                    std::cerr << "the frame slot did not come free\n";
                    return false;
                }

                break;
            case loom::TickStatus::NothingToRun:
                std::this_thread::yield();
                break;
            case loom::TickStatus::Invalid:
                [[fallthrough]];
            case loom::TickStatus::TargetNotReady:
                [[fallthrough]];
            case loom::TickStatus::Failed:
                std::cerr << "Tick failed\n";
                return false;
            }
        }

        return submitted == k_Ticks;
    }

    // Copies `source` out behind the graph's last submit, and counts the words that differ from `expected`.
    int32_t CheckBuffer(ResourceContext& resources, const loom::Graph& graph, GraphicsResource source,
                        std::string_view name, std::span<const uint32_t> expected)
    {
        const uint64_t byteCount = expected.size_bytes();
        BufferCreateInfo readbackInfo{};
        readbackInfo.Domain = ResourceDomain::GPUToCPU;
        readbackInfo.Usage = BufferUsageBits::TransferDestination;
        readbackInfo.Size = byteCount;
        rhi::ResourceFuture<GraphicsResource> readbackReply = resources.CreateBuffer(readbackInfo, {});

        if (resources.Wait(readbackReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << std::format("the {} readback buffer was not created\n", name);
            return 1;
        }

        const GraphicsResource readback = readbackReply.Get();
        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        rhi::OperationFuture copyReply = resources.CopyBufferContents(source, readback, std::span{ &afterGraph, 1u });
        rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(readback, byteCount, 0u);

        if (resources.Wait(copyReply, k_TimeoutNs) != rhi::FutureState::Complete ||
            resources.Wait(mapReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << std::format("the {} copy or map failed\n", name);
            return 1;
        }

        const std::span<const uint32_t> words{ static_cast<const uint32_t*>(mapReply.Get()), expected.size() };
        int32_t mismatches = 0;

        for (size_t index = 0; index < expected.size(); ++index)
        {
            if (words[index] != expected[index])
            {
                if (mismatches < 8)
                {
                    std::cerr << std::format("{} word {}: expected {}, got {}\n", name, index, expected[index], words[index]);
                }

                ++mismatches;
            }
        }

        rhi::OperationFuture unmapReply = resources.UnmapBuffer(readback, byteCount, 0u);
        [[maybe_unused]] const rhi::FutureState unmapped = resources.Wait(unmapReply, k_TimeoutNs);

        if (!DestroyAndWait(resources, readback, k_TimeoutNs))
        {
            return 1;
        }

        if (mismatches != 0)
        {
            std::cerr << std::format("{}: {} of {} words differ from the CPU\n", name, mismatches, expected.size());
            return 1;
        }

        std::cout << std::format("{}: {} words match the CPU\n", name, expected.size());
        return 0;
    }

    // Trigger of a key that names nothing returns false and reports LM706 once; Trigger of a family key finds it.
    // CancelTrigger of the sequence or the group withdraws it, and finds nothing the second time.
    int32_t CheckTriggerKeys(loom::Graph& graph, const loom::CollectingSink& sink)
    {
        int32_t failures = 0;
        const bool unknownFirst = graph.Trigger(k_NoSuchPass);
        const bool unknownAgain = graph.Trigger(k_NoSuchPass);

        const auto isLm706 = [](const loom::Diagnostic& diagnostic)
        {
            return diagnostic.Code == loom::DiagnosticCode::LM706;
        };

        const int64_t reports = std::ranges::count_if(sink.Diagnostics(), isLm706);

        if (unknownFirst || unknownAgain || reports != 1)
        {
            std::cerr << std::format("an unknown Trigger key: returned {} and {}, {} LM706 report(s), expected false, "
                                     "false and 1\n", unknownFirst, unknownAgain, reports);
            ++failures;
        }

        if (!graph.Trigger(k_ScanStep))
        {
            std::cerr << "Trigger of the family key found no family\n";
            ++failures;
        }

        const bool sequenceCancelled = graph.CancelTrigger(k_Steps);
        const bool familyAgain = graph.CancelTrigger(k_ScanStep);
        graph.Trigger(k_Work);
        const bool groupCancelled = graph.CancelTrigger(k_Work);
        const bool sequenceAgain = graph.CancelTrigger(k_Steps);

        if (!sequenceCancelled || familyAgain || !groupCancelled || sequenceAgain)
        {
            std::cerr << std::format("CancelTrigger returned {} (sequence), {} (family again), {} (group) and {} "
                                     "(sequence again), expected true, false, true and false\n",
                                     sequenceCancelled, familyAgain, groupCancelled, sequenceAgain);
            ++failures;
        }

        return failures;
    }

    int32_t Run(HeadlessBoot& boot)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        loom::CollectingSink sink;
        loom::GraphBuilder builder{ "LoomIterate.Graph", "LoomIterate.Shaders" };
        const loom::ResourceKey<loom::Buffer> scanResult = BuildGraph(builder);
        std::unique_ptr<loom::Graph> graph = CompileAndRealize(boot, sink, builder);

        if (!graph)
        {
            return 1;
        }

        const int32_t expectedPasses = 2 + static_cast<int32_t>(k_ScanSteps + BitonicSteps(k_SortCount).size());
        int32_t failures = 0;

        if (graph->Compiled().PassCount() != expectedPasses)
        {
            std::cerr << std::format("the graph has {} passes, expected {}\n", graph->Compiled().PassCount(), expectedPasses);
            ++failures;
        }

        failures += CheckTriggerKeys(*graph, sink);
        failures += TickFrames(*graph, resources) ? 0 : 1;

        if (failures == 0)
        {
            const std::vector<uint32_t> scan = ExpectedScan();
            const std::vector<uint32_t> sorted = ExpectedSort();
            std::cout << std::format("the prefix sum is in {}\n", scanResult.Name);
            failures += CheckBuffer(resources, *graph, graph->BufferOf(scanResult), "Scan", scan);
            failures += CheckBuffer(resources, *graph, graph->BufferOf(k_SortKeys), "Sort", sorted);
        }

        graph.reset();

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
        .ApplicationName = "LoomIterateTest",
    };

    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, bootstrap::ShaderObjectNeeds(), config))
    {
        return 1;
    }

    const int32_t failures = Run(boot);

    if (failures != 0)
    {
        std::cerr << std::format("LoomIterateTest: {} failure(s)\n", failures);
        return 1;
    }

    std::cout << "LoomIterateTest: the ping-pong scan and the in-place bitonic sort match the CPU, and the group, family "
                 "and unknown-key triggers behave\n";
    return 0;
}
