#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceStage.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "FieldKinds.hpp"
#include "GpuBatch.hpp"
#include "GpuFieldKinds.hpp"
#include "GpuKind.hpp"
#include "GpuKindTypes.hpp"
#include "GpuGraphBinder.hpp"
#include "GraphBuilder.hpp"
#include "GraphDocument.hpp"
#include "GraphJson.hpp"
#include "HeadlessBoot.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "LiveGraph.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "PassBuilders.hpp"
#include "RecipeTable.hpp"
#include "RecordContext.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiSystem.hpp"
#include "Queue.hpp"
#include "Semaphore.hpp"
#include "ShaderBundle.hpp"
#include "ShaderRefusal.hpp"
#include "SpineNeeds.hpp"
#include "async/Scheduler.hpp"
#include "async/Task.hpp"
#include "utility/Delegate.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(_MSC_VER)
#include <crtdbg.h>
#include <cstdlib>
#endif

// The content compiler's GPU kinds on a real device, headless (the ContentCompiler README, section "GPU kinds"). A
// graph file runs through the executor and records into one Loom graph per program. Every sample is read back and
// must equal the CPU field kinds' result on the same file, bit for bit. The scenarios:
//  1. The first run: three nodes, three runs, one submit.
//  2. An edit (Scale 2 to 3): ground keeps its recipe, two nodes run again.
//  3. An undo (Scale 3 to 2): every recipe is cached, nothing runs, and the root shows the first result again.
//  4. Two edits in one frame: the second run of raised finds its node busy, yields, and records on the next Tick.
//  5. A structure change: Bind refuses it (GpuGraphShapeChanged), and a new program runs it; a size mismatch in Add
//     fails the run and names both sizes.
//  6. A re-supply: a cached producer whose row holds a newer image. The batch supplies the cached image to the row
//     again (ResourceContext::ReferenceResource), only the consumer runs, and it matches the CPU.
//  7. No transient budget: an image is freed as soon as nobody wants it, also between the record and the submit of a
//     pass that reads it. A step back runs every node again. Each result matches the CPU.
//  8. A busy GPU: the queue waits for the CPU while an image that the waiting work reads is freed. The batch has more
//     programs by now than ResourceContext has timeline slots, so the batch must hold the image itself. The validation
//     layer reports an image that is destroyed in use. Then every freed image must give its memory back.
//  9. Two equal nodes: they are one recipe, so one of them runs, and the readers of both get its image.
// 10. Two programs with a shared recipe: one of them runs it. A pass of the other reads the image while the GPU is
//     blocked and the image is freed.
// 11. An image that the context refuses: the run fails after it was recorded, and so does the run that reads it. The
//     program works again afterwards. Then the same failure in a program whose rows still hold images that are freed.
// 12. The stated GPU memory of a run stays held until the GPU has finished, also when the result is shown already.
// 13. A shader that the driver refuses: the run and its reader fail. A good image from another program can still be read
//     in the program with the bad shader.
// 14. A long scrub over two programs: the batch forgets the recipes and the images of old steps, and a slot that is used
//     again never shows the image that had it before.
// 15. Many wire edits: the programs of old graph shapes go, also when a cached image of theirs is still read. An undo of a
//     wire finds its program again, a graph that stays open keeps its program, and nothing goes while the GPU is busy.
// 16. Random edits of a graph document through LiveGraph, while runs are in progress: every node shows what a direct
//     computation gives, and the batch keeps few programs.
// 17. A graph of the application reads an image of cc: the program that made the image is removed while the submit of
//     that graph is on the GPU, and while it is still to come. Its timeline goes only when nothing waits for it.
// Synchronization validation is on, so a missing barrier prints a message, and the run fails.

namespace
{
    constexpr uint64_t k_TimeoutNs = 10'000'000'000ull;
    constexpr int32_t k_MaxSchedulerTicks = 100;
    // LM705 of scenario 13
    constexpr int32_t k_ExpectedLoomErrors = 1;
    constexpr std::chrono::seconds k_FreeTimeout{ 2 };
    constexpr std::chrono::duration<double> k_DeltaTime{ 1.0 / 60.0 };

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = CONTENT_GPU_TEST_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    // The README example at 13 x 7 (not a multiple of the 8 x 8 groups). @K@ is the kind prefix (gpufield. or
    // field.), @SCALE@ the Scale of raised.
    constexpr std::string_view k_ChainFile = R"json(
{
  "schema": "cc.AuthoredGraph",
  "version": 1,
  "data": {
    "nodes": [
      { "name": "ground", "kind": "@K@Const", "params": { "Width": 13, "Height": 7, "Value": 1.0 } },
      { "name": "raised", "kind": "@K@ScaleBias", "params": { "Scale": @SCALE@, "Bias": 0.5 } },
      { "name": "total", "kind": "@K@Add" }
    ],
    "edges": [
      { "from": "ground", "output": "Field", "to": "raised", "slot": "Source" },
      { "from": "ground", "output": "Field", "to": "total", "slot": "Left" },
      { "from": "raised", "output": "Field", "to": "total", "slot": "Right" }
    ]
  }
}
)json";

    // Add of a 4 x 4 and a 2 x 2 field: the run must fail before it records.
    constexpr std::string_view k_MismatchFile = R"json(
{
  "schema": "cc.AuthoredGraph",
  "version": 1,
  "data": {
    "nodes": [
      { "name": "large", "kind": "gpufield.Const", "params": { "Width": 4, "Height": 4, "Value": 1.0 } },
      { "name": "small", "kind": "gpufield.Const", "params": { "Width": 2, "Height": 2, "Value": 1.0 } },
      { "name": "sum", "kind": "gpufield.Add" }
    ],
    "edges": [
      { "from": "large", "output": "Field", "to": "sum", "slot": "Left" },
      { "from": "small", "output": "Field", "to": "sum", "slot": "Right" }
    ]
  }
}
)json";

    // ground, then raised (Scale @S@), then final (Scale @T@) on raised. Scenario 6 runs S 2 T 1, then S 3 T 1, then
    // S 2 T 5: raised with Scale 2 is cached, but its row holds the Scale 3 image.
    constexpr std::string_view k_TwoStepFile = R"json(
{
  "schema": "cc.AuthoredGraph",
  "version": 1,
  "data": {
    "nodes": [
      { "name": "ground", "kind": "@K@Const", "params": { "Width": 8, "Height": 8, "Value": 1.0 } },
      { "name": "raised", "kind": "@K@ScaleBias", "params": { "Scale": @S@, "Bias": 0.5 } },
      { "name": "final", "kind": "@K@ScaleBias", "params": { "Scale": @T@, "Bias": 0.0 } }
    ],
    "edges": [
      { "from": "ground", "output": "Field", "to": "raised", "slot": "Source" },
      { "from": "raised", "output": "Field", "to": "final", "slot": "Source" }
    ]
  }
}
)json";

    // left and right are equal, so they are one recipe. total reads both, and scaled reads left only
    constexpr std::string_view k_TwinsFile = R"json(
{
  "schema": "cc.AuthoredGraph",
  "version": 1,
  "data": {
    "nodes": [
      { "name": "left", "kind": "@K@Const", "params": { "Width": 9, "Height": 5, "Value": 1.0 } },
      { "name": "right", "kind": "@K@Const", "params": { "Width": 9, "Height": 5, "Value": 1.0 } },
      { "name": "total", "kind": "@K@Add" },
      { "name": "scaled", "kind": "@K@ScaleBias", "params": { "Scale": @S@, "Bias": 0.5 } },
      { "name": "final", "kind": "@K@Add" }
    ],
    "edges": [
      { "from": "left", "output": "Field", "to": "total", "slot": "Left" },
      { "from": "right", "output": "Field", "to": "total", "slot": "Right" },
      { "from": "left", "output": "Field", "to": "scaled", "slot": "Source" },
      { "from": "total", "output": "Field", "to": "final", "slot": "Left" },
      { "from": "scaled", "output": "Field", "to": "final", "slot": "Right" }
    ]
  }
}
)json";

    // an image with a width of 0 is refused by the resource context, after the run was recorded
    constexpr std::string_view k_RefusedImageFile = R"json(
{
  "schema": "cc.AuthoredGraph",
  "version": 1,
  "data": {
    "nodes": [
      { "name": "made", "kind": "gputest.Unchecked", "params": { "Width": @W@, "Height": 4, "Value": 3.0 } },
      { "name": "below", "kind": "gputest.FixedSize", "params": { "Scale": 2.0, "Bias": 0.0 } }
    ],
    "edges": [
      { "from": "made", "output": "Field", "to": "below", "slot": "Source" }
    ]
  }
}
)json";

    // gpufield.Const without the check of its size
    struct UncheckedKind : cc::gpufield::ConstKind
    {
        static constexpr std::string_view Name{ "gputest.Unchecked" };

        static std::expected<std::array<cc::GpuImageShape, 1>, std::string> OutputShapes(
            const Params& params, std::span<const cc::GpuImageShape> inputs);
        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    // gpufield.ScaleBias with an output of 4 x 4, so that its own image works when its input has failed
    struct FixedSizeKind : cc::gpufield::ScaleBiasKind
    {
        static constexpr std::string_view Name{ "gputest.FixedSize" };

        static std::expected<std::array<cc::GpuImageShape, 1>, std::string> OutputShapes(
            const Params& params, std::span<const cc::GpuImageShape> inputs);
        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    // Its output is 4 x 4, and the resource context refuses it when Bias is negative
    struct RefusableKind : cc::gpufield::ScaleBiasKind
    {
        static constexpr std::string_view Name{ "gputest.Refusable" };

        static std::expected<std::array<cc::GpuImageShape, 1>, std::string> OutputShapes(
            const Params& params, std::span<const cc::GpuImageShape> inputs);
        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    // The chain file's node indices
    constexpr uint32_t k_Ground = 0;
    constexpr uint32_t k_Raised = 1;
    constexpr uint32_t k_Total = 2;

    std::string ReplaceAll(std::string text, std::string_view from, std::string_view to)
    {
        for (size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size()))
        {
            text.replace(at, from.size(), to);
        }

        return text;
    }

    std::string ChainFile(std::string_view prefix, std::string_view scale)
    {
        return ReplaceAll(ReplaceAll(std::string{ k_ChainFile }, "@K@", prefix), "@SCALE@", scale);
    }

    std::string TwoStepFile(std::string_view prefix, std::string_view first_scale, std::string_view second_scale)
    {
        const std::string kinds = ReplaceAll(std::string{ k_TwoStepFile }, "@K@", prefix);

        return ReplaceAll(ReplaceAll(kinds, "@S@", first_scale), "@T@", second_scale);
    }

    void PrintDiagnostics(std::string_view what, std::span<const cc::Diagnostic> diagnostics)
    {
        for (const cc::Diagnostic& diagnostic : diagnostics)
        {
            std::cerr << std::format("{}: code {}: {}\n", what, static_cast<int32_t>(diagnostic.Code), diagnostic.Message);
        }
    }

    void PrintLoomDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("{} {}: {} (pass '{}', resource '{}')\n", loom::ToString(diagnostic.Code),
                                     loom::ToString(diagnostic.Severity), loom::SummaryOf(diagnostic.Code),
                                     diagnostic.Pass.Name, diagnostic.Resource.Name);
        }
    }

    // Everything one test run needs: the batch, the executor on one scheduler, and the context to tick.
    class ContentLoop
    {
    public:
        ContentLoop(ResourceContext& resources, cc::GpuBatch& batch, cc::KindRegistry& registry)
            : resources{ &resources }, batch{ &batch }, registry{ &registry },
              executor{ scheduler, registry, recipes, cc::GpuSeam{ .Batch = &batch, .Owner = &batch } }
        {
        }

        ~ContentLoop()
        {
            executor.Shutdown();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

            while (!executor.Idle() && std::chrono::steady_clock::now() < deadline)
            {
                Tick();
                std::this_thread::yield();
            }

            // one more, so that the scheduler destroys the roots of the runs that finished
            scheduler.Tick();
        }

        ContentLoop(const ContentLoop&) = delete;
        ContentLoop& operator=(const ContentLoop&) = delete;

        // A refusal prints its diagnostics, and the file is empty.
        std::optional<cc::GraphFile> Read(std::string_view text)
        {
            std::expected<cc::GraphFile, std::vector<cc::Diagnostic>> file = cc::ReadGraphJson(text, *registry);

            if (!file.has_value())
            {
                PrintDiagnostics("ReadGraphJson", file.error());

                return std::nullopt;
            }

            return std::move(*file);
        }

        std::optional<cc::IngestResult> Ingest(const cc::AuthoredGraph& graph)
        {
            std::expected<cc::IngestResult, std::vector<cc::Diagnostic>> ingest =
                cc::Ingest(graph, *registry, recipes);

            if (!ingest.has_value())
            {
                PrintDiagnostics("Ingest", ingest.error());

                return std::nullopt;
            }

            return std::move(*ingest);
        }

        // One frame: the runs record, the batch submits, the context hears the pending values.
        void Tick()
        {
            scheduler.Tick();
            batch->Tick(k_DeltaTime);

            std::vector<ConsumerTimelineValue> pending;
            batch->AppendPendingValues(pending);
            resources->Tick(pending);
        }

        void TickSchedulerOnly()
        {
            scheduler.Tick();
        }

        // Ticks until the root shows its target and every output is Ready on the GPU, or the target failed.
        bool TickUntilShown(const cc::Root& root, cc::RecipeId target)
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

            while (std::chrono::steady_clock::now() < deadline)
            {
                Tick();

                const cc::RootView view = root.View();

                if (view.Error.Code != cc::ContentErrorCode::Invalid)
                {
                    return false;
                }

                if (view.Shown == target && !view.Stale && allReady(view))
                {
                    return true;
                }

                std::this_thread::yield();
            }

            std::cerr << "timed out before the root showed its target\n";

            return false;
        }

        // The samples of the first output of the root's view, read back from the GPU. Empty when a step failed.
        std::vector<float> ReadShown(const cc::Root& root)
        {
            const cc::RootView view = root.View();

            if (view.Outputs.empty())
            {
                return {};
            }

            const cc::Artifact& artifact = executor.Artifacts().Get(view.Outputs[0]);

            return readImage(batch->FactsOf(artifact.Gpu));
        }

        cc::Executor& GetExecutor() noexcept
        {
            return executor;
        }

        cc::RecipeTable& Recipes() noexcept
        {
            return recipes;
        }

        foundation::Scheduler& GetScheduler() noexcept
        {
            return scheduler;
        }

    private:
        bool allReady(const cc::RootView& view) const
        {
            for (const cc::ArtifactRef output : view.Outputs)
            {
                const cc::Artifact& artifact = executor.Artifacts().Get(output);

                if (batch->FactsOf(artifact.Gpu).State != cc::GpuArtifactState::Ready)
                {
                    return false;
                }
            }

            return true;
        }

        std::vector<float> readImage(const cc::GpuArtifactFacts& facts)
        {
            const size_t bytes = size_t{ facts.Shape.Width } * facts.Shape.Height * sizeof(float);

            BufferCreateInfo readbackInfo{};
            readbackInfo.Domain = ResourceDomain::GPUToCPU;
            readbackInfo.Usage = BufferUsageBits::TransferDestination;
            readbackInfo.Size = bytes;
            rhi::ResourceFuture<GraphicsResource> readbackReply = resources->CreateBuffer(readbackInfo, {});

            if (resources->Wait(readbackReply, k_TimeoutNs) != rhi::FutureState::Complete)
            {
                return {};
            }

            const GraphicsResource readback = readbackReply.Get();
            const rhi::TransferWait afterGraph{ facts.Ready.Semaphore, facts.Ready.Value };
            // empty when the program that made the image is gone
            const std::span<const rhi::TransferWait> waits{ &afterGraph, facts.Ready.Submitted ? 1u : 0u };
            // every field image stays in GENERAL, the layout of storage use
            const rhi::ImageUsageTransition usage{ .Before = ImageUsageBits::ComputeShaderUAV,
                                                   .After = ImageUsageBits::ComputeShaderUAV };
            rhi::OperationFuture copyReply = resources->CopyImageToBuffer(facts.Image, usage, readback,
                                                                         waits);
            rhi::ResourceFuture<void*> mapReply = resources->MapBuffer(readback, bytes, 0u);
            std::vector<float> samples;

            const bool copied = resources->Wait(copyReply, k_TimeoutNs) == rhi::FutureState::Complete &&
                                resources->Wait(mapReply, k_TimeoutNs) == rhi::FutureState::Complete;

            if (copied)
            {
                samples.resize(bytes / sizeof(float));
                std::memcpy(samples.data(), mapReply.Get(), bytes);
            }

            rhi::OperationFuture unmapReply = resources->UnmapBuffer(readback, bytes, 0u);
            [[maybe_unused]] const rhi::FutureState unmapped = resources->Wait(unmapReply, k_TimeoutNs);

            // no wait: the last Tick reported the value of the next submit, and settled content submits nothing more.
            // the context frees the buffer once the graph's timeline goes
            [[maybe_unused]] const rhi::OperationFuture destroyed = resources->DestroyResource(readback);

            return samples;
        }

        ResourceContext* resources{ nullptr };
        cc::GpuBatch* batch{ nullptr };
        cc::KindRegistry* registry{ nullptr };
        cc::RecipeTable recipes;
        foundation::Scheduler scheduler;
        cc::Executor executor;
    };

    // The CPU field kinds on the same file: the reference. Empty when a step failed.
    std::vector<float> CpuReference(const cc::KindRegistry& registry, std::string_view text, uint32_t node)
    {
        cc::RecipeTable recipes;
        foundation::Scheduler scheduler;
        std::vector<float> samples;

        std::expected<cc::GraphFile, std::vector<cc::Diagnostic>> file = cc::ReadGraphJson(text, registry);

        if (!file.has_value())
        {
            PrintDiagnostics("CPU ReadGraphJson", file.error());

            return samples;
        }

        std::expected<cc::IngestResult, std::vector<cc::Diagnostic>> ingest =
            cc::Ingest(file->Graph, registry, recipes);

        if (!ingest.has_value())
        {
            PrintDiagnostics("CPU Ingest", ingest.error());

            return samples;
        }

        cc::Executor executor{ scheduler, registry, recipes };

        {
            cc::Root root{ executor };
            root.Retarget(ingest->NodeRecipes[node], cc::Transience::Committed);

            for (int32_t tick = 0; tick < k_MaxSchedulerTicks && !executor.Idle(); ++tick)
            {
                scheduler.Tick();
            }

            const cc::RootView view = root.View();

            if (view.Shown == ingest->NodeRecipes[node] && !view.Outputs.empty())
            {
                const std::expected<cc::field::FieldSamples, std::string> field =
                    cc::field::ReadFieldArtifact(executor.Artifacts().Get(view.Outputs[0]));

                if (field.has_value())
                {
                    samples = field->Samples;
                }
            }
        }

        executor.Shutdown();

        for (int32_t tick = 0; tick < k_MaxSchedulerTicks && !executor.Idle(); ++tick)
        {
            scheduler.Tick();
        }

        scheduler.Tick();

        return samples;
    }

    // Counts the samples that differ from the reference, bit for bit. Prints the first few.
    int32_t CheckSamples(std::string_view name, std::span<const float> gpu, std::span<const float> cpu, float expected)
    {
        if (gpu.empty() || gpu.size() != cpu.size())
        {
            std::cerr << std::format("{}: the GPU gave {} samples and the CPU {}\n", name, gpu.size(), cpu.size());

            return 1;
        }

        int32_t mismatches = 0;

        for (size_t index = 0; index < gpu.size(); ++index)
        {
            uint32_t gpuBits = 0;
            uint32_t cpuBits = 0;
            std::memcpy(&gpuBits, &gpu[index], sizeof(uint32_t));
            std::memcpy(&cpuBits, &cpu[index], sizeof(uint32_t));

            if (gpuBits == cpuBits && cpu[index] == expected)
            {
                continue;
            }

            if (mismatches < 8)
            {
                std::cerr << std::format("{} sample {}: GPU {}, CPU {}, expected {}\n", name, index, gpu[index],
                                         cpu[index], expected);
            }

            ++mismatches;
        }

        if (mismatches != 0)
        {
            std::cerr << std::format("{}: {} of {} samples differ\n", name, mismatches, gpu.size());

            return 1;
        }

        std::cout << std::format("{}: {} samples of {} match the CPU\n", name, gpu.size(), expected);

        return 0;
    }

    int32_t Fail(std::string_view message)
    {
        std::cerr << message << "\n";

        return 1;
    }

    // Scenarios 1 to 4 on the chain file.
    int32_t CheckChain(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry)
    {
        const std::optional<cc::GraphFile> first = loop.Read(ChainFile("gpufield.", "2.0"));
        const std::optional<cc::IngestResult> firstIngest = first.has_value() ? loop.Ingest(first->Graph) : std::nullopt;

        if (!firstIngest.has_value())
        {
            return Fail("chain: the first file did not ingest");
        }

        std::expected<cc::GpuProgramId, std::vector<cc::Diagnostic>> program = batch.AddProgram(first->Graph, registry);

        if (!program.has_value())
        {
            PrintDiagnostics("AddProgram", program.error());

            return Fail("chain: AddProgram refused the chain");
        }

        const std::vector<cc::Diagnostic> bound = batch.Bind(*program, first->Graph, *firstIngest);

        if (!bound.empty())
        {
            PrintDiagnostics("Bind", bound);

            return Fail("chain: Bind refused the first ingest");
        }

        int32_t failures = 0;
        cc::Root root{ loop.GetExecutor() };

        // 1. the first run
        root.Retarget(firstIngest->NodeRecipes[k_Total], cc::Transience::Transient);

        if (!loop.TickUntilShown(root, firstIngest->NodeRecipes[k_Total]))
        {
            return Fail("chain 1: the first run did not show");
        }

        const std::vector<float> cpuFirst = CpuReference(registry, ChainFile("field.", "2.0"), k_Total);
        failures += CheckSamples("chain 1 (Scale 2)", loop.ReadShown(root), cpuFirst, 3.5f);

        if (loop.GetExecutor().RunsStarted() != 3)
        {
            failures += Fail(std::format("chain 1: {} runs started, not 3", loop.GetExecutor().RunsStarted()));
        }

        // 2. an edit: ground keeps its recipe, raised and total run again
        const std::optional<cc::GraphFile> second = loop.Read(ChainFile("gpufield.", "3.0"));
        const std::optional<cc::IngestResult> secondIngest = second.has_value() ? loop.Ingest(second->Graph) : std::nullopt;

        if (!secondIngest.has_value() || !batch.Bind(*program, second->Graph, *secondIngest).empty())
        {
            return failures + Fail("chain 2: the edit did not ingest or bind");
        }

        if (secondIngest->NodeRecipes[k_Ground] != firstIngest->NodeRecipes[k_Ground])
        {
            failures += Fail("chain 2: ground has a new recipe");
        }

        if (secondIngest->NodeRecipes[k_Raised] == firstIngest->NodeRecipes[k_Raised])
        {
            failures += Fail("chain 2: raised kept its old recipe after the edit");
        }

        root.Retarget(secondIngest->NodeRecipes[k_Total], cc::Transience::Transient);

        if (!loop.TickUntilShown(root, secondIngest->NodeRecipes[k_Total]))
        {
            return failures + Fail("chain 2: the edit did not show");
        }

        failures += CheckSamples("chain 2 (Scale 3)", loop.ReadShown(root),
                                 CpuReference(registry, ChainFile("field.", "3.0"), k_Total), 4.5f);

        if (loop.GetExecutor().RunsStarted() != 5)
        {
            failures += Fail(std::format("chain 2: {} runs started, not 5", loop.GetExecutor().RunsStarted()));
        }

        // 3. an undo: the first recipes again, all cached; nothing runs, and the first images are read again
        root.Retarget(firstIngest->NodeRecipes[k_Total], cc::Transience::Transient);

        if (!loop.TickUntilShown(root, firstIngest->NodeRecipes[k_Total]))
        {
            return failures + Fail("chain 3: the undo did not show");
        }

        failures += CheckSamples("chain 3 (undo to Scale 2)", loop.ReadShown(root), cpuFirst, 3.5f);

        if (loop.GetExecutor().RunsStarted() != 5)
        {
            failures += Fail(std::format("chain 3: {} runs started, not 5", loop.GetExecutor().RunsStarted()));
        }

        // 4. two edits in one frame: Scale 4 records, then Scale 5 finds raised busy, yields, and records next Tick
        const std::optional<cc::GraphFile> fourth = loop.Read(ChainFile("gpufield.", "4.0"));
        const std::optional<cc::IngestResult> fourthIngest = fourth.has_value() ? loop.Ingest(fourth->Graph) : std::nullopt;
        const std::optional<cc::GraphFile> fifth = loop.Read(ChainFile("gpufield.", "5.0"));
        const std::optional<cc::IngestResult> fifthIngest = fifth.has_value() ? loop.Ingest(fifth->Graph) : std::nullopt;

        if (!fourthIngest.has_value() || !fifthIngest.has_value() ||
            !batch.Bind(*program, fourth->Graph, *fourthIngest).empty() ||
            !batch.Bind(*program, fifth->Graph, *fifthIngest).empty())
        {
            return failures + Fail("chain 4: the edits did not ingest or bind");
        }

        root.Retarget(fourthIngest->NodeRecipes[k_Total], cc::Transience::Transient);
        loop.TickSchedulerOnly();
        root.Retarget(fifthIngest->NodeRecipes[k_Total], cc::Transience::Transient);

        if (!loop.TickUntilShown(root, fifthIngest->NodeRecipes[k_Total]))
        {
            return failures + Fail("chain 4: the second edit did not show");
        }

        failures += CheckSamples("chain 4 (Scale 4, then 5 in one frame)", loop.ReadShown(root),
                                 CpuReference(registry, ChainFile("field.", "5.0"), k_Total), 6.5f);

        return failures;
    }

    // Scenario 5: a structure change, and an Add of two sizes.
    int32_t CheckStructure(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry)
    {
        const std::optional<cc::GraphFile> chain = loop.Read(ChainFile("gpufield.", "2.0"));
        const std::optional<cc::GraphFile> mismatch = loop.Read(k_MismatchFile);
        const std::optional<cc::IngestResult> mismatchIngest = mismatch.has_value() ? loop.Ingest(mismatch->Graph)
                                                                                    : std::nullopt;

        if (!chain.has_value() || !mismatchIngest.has_value())
        {
            return Fail("structure: a file did not read or ingest");
        }

        std::expected<cc::GpuProgramId, std::vector<cc::Diagnostic>> chainProgram = batch.AddProgram(chain->Graph,
                                                                                                     registry);

        if (!chainProgram.has_value())
        {
            return Fail("structure: AddProgram refused the chain");
        }

        int32_t failures = 0;
        const std::vector<cc::Diagnostic> refused = batch.Bind(*chainProgram, mismatch->Graph, *mismatchIngest);

        if (refused.size() != 1 || refused[0].Code != cc::DiagnosticCode::GpuGraphShapeChanged)
        {
            failures += Fail("structure: Bind took a graph of another shape");
        }

        std::expected<cc::GpuProgramId, std::vector<cc::Diagnostic>> program = batch.AddProgram(mismatch->Graph,
                                                                                                registry);

        if (!program.has_value() || !batch.Bind(*program, mismatch->Graph, *mismatchIngest).empty())
        {
            return failures + Fail("structure: the new program was refused");
        }

        cc::Root root{ loop.GetExecutor() };
        const cc::RecipeId sum = mismatchIngest->NodeRecipes[2];
        root.Retarget(sum, cc::Transience::Transient);
        [[maybe_unused]] const bool shown = loop.TickUntilShown(root, sum);

        const cc::RootView view = root.View();

        if (view.Error.Code != cc::ContentErrorCode::KindFailed || view.Error.Origin != sum)
        {
            return failures + Fail("structure: the Add of two sizes did not fail");
        }

        const std::span<const cc::Diagnostic> diagnostics = loop.GetExecutor().FailureDiagnostics(view.Error.Failure);
        const bool named = diagnostics.size() == 1 &&
                           diagnostics[0].Message.find("Left is 4 x 4 and Right is 2 x 2") != std::string::npos;

        if (!named)
        {
            PrintDiagnostics("structure", diagnostics);
            failures += Fail("structure: the failure does not name both sizes");
        }

        if (failures == 0)
        {
            std::cout << "structure: Bind refused the other shape, and Add of 4 x 4 and 2 x 2 failed with both sizes\n";
        }

        return failures;
    }

    // Scenario 6: a cached producer whose row holds a newer image. Its image goes back to the row as a reference.
    int32_t CheckResupply(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry)
    {
        const std::optional<cc::GraphFile> a = loop.Read(TwoStepFile("gpufield.", "2.0", "1.0"));
        const std::optional<cc::GraphFile> b = loop.Read(TwoStepFile("gpufield.", "3.0", "1.0"));
        const std::optional<cc::GraphFile> c = loop.Read(TwoStepFile("gpufield.", "2.0", "5.0"));

        if (!a.has_value() || !b.has_value() || !c.has_value())
        {
            return Fail("re-supply: a file did not read");
        }

        std::expected<cc::GpuProgramId, std::vector<cc::Diagnostic>> program = batch.AddProgram(a->Graph, registry);

        if (!program.has_value())
        {
            return Fail("re-supply: AddProgram refused the file");
        }

        cc::Root root{ loop.GetExecutor() };
        constexpr uint32_t k_Final = 2;

        for (const cc::GraphFile* file : { &*a, &*b })
        {
            const std::optional<cc::IngestResult> ingest = loop.Ingest(file->Graph);

            if (!ingest.has_value() || !batch.Bind(*program, file->Graph, *ingest).empty())
            {
                return Fail("re-supply: a step did not ingest or bind");
            }

            root.Retarget(ingest->NodeRecipes[k_Final], cc::Transience::Transient);

            if (!loop.TickUntilShown(root, ingest->NodeRecipes[k_Final]))
            {
                return Fail("re-supply: a step did not show");
            }
        }

        const std::optional<cc::IngestResult> ingest = loop.Ingest(c->Graph);

        if (!ingest.has_value() || !batch.Bind(*program, c->Graph, *ingest).empty())
        {
            return Fail("re-supply: the last step did not ingest or bind");
        }

        // raised has the recipe of step A again, so only final runs, and it reads A's cached image
        const int64_t runsBefore = static_cast<int64_t>(loop.GetExecutor().RunsStarted());
        const cc::RecipeId finalRecipe = ingest->NodeRecipes[k_Final];
        root.Retarget(finalRecipe, cc::Transience::Transient);

        if (!loop.TickUntilShown(root, finalRecipe))
        {
            const cc::RootView view = root.View();

            if (view.Error.Code == cc::ContentErrorCode::KindFailed)
            {
                PrintDiagnostics("re-supply", loop.GetExecutor().FailureDiagnostics(view.Error.Failure));
            }

            return Fail("re-supply: the step back to A's raised did not show");
        }

        int32_t failures = 0;
        const int64_t runs = static_cast<int64_t>(loop.GetExecutor().RunsStarted()) - runsBefore;

        if (runs != 1)
        {
            failures += Fail(std::format("re-supply: {} runs started, not 1 (final only)", runs));
        }

        failures += CheckSamples("re-supply (A's raised, then Scale 5)", loop.ReadShown(root),
                                 CpuReference(registry, TwoStepFile("field.", "2.0", "5.0"), k_Final), 12.5f);

        return failures;
    }

    // Scenario 7: images are freed while passes that read them wait for their submit.
    int32_t CheckFreedImages(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry)
    {
        struct Step
        {
            std::string_view First;
            std::string_view Second;
            float Expected;
            int64_t Runs;
        };

        constexpr Step k_Steps[]
        {
            Step{ "6.0", "1.0", 6.5f, 3 },
            // raised is cached and Ready. the budget goes to 0 once final wants it, so it is freed when final has
            // recorded, before the batch submits final
            Step{ "6.0", "2.0", 13.0f, 1 },
            Step{ "7.0", "1.0", 7.5f, 3 },
            Step{ "6.0", "1.0", 6.5f, 3 },
        };

        const std::optional<cc::GraphFile> shape = loop.Read(TwoStepFile("gpufield.", "6.0", "1.0"));

        if (!shape.has_value())
        {
            return Fail("freed images: the file did not read");
        }

        std::expected<cc::GpuProgramId, std::vector<cc::Diagnostic>> program = batch.AddProgram(shape->Graph, registry);

        if (!program.has_value())
        {
            return Fail("freed images: AddProgram refused the file");
        }

        // start with nothing cached from the scenarios before
        cc::Executor& executor = loop.GetExecutor();
        executor.SetTransientBudget(0);
        executor.SetTransientBudget(cc::k_DefaultTransientBudgetBytes);

        cc::Root root{ executor };
        constexpr uint32_t k_Final = 2;
        int32_t failures = 0;

        for (size_t index = 0; index < std::size(k_Steps); ++index)
        {
            const Step& step = k_Steps[index];
            const std::optional<cc::GraphFile> file = loop.Read(TwoStepFile("gpufield.", step.First, step.Second));
            const std::optional<cc::IngestResult> ingest = file.has_value() ? loop.Ingest(file->Graph) : std::nullopt;

            if (!ingest.has_value() || !batch.Bind(*program, file->Graph, *ingest).empty())
            {
                return failures + Fail("freed images: a step did not ingest or bind");
            }

            const int64_t runsBefore = static_cast<int64_t>(executor.RunsStarted());
            root.Retarget(ingest->NodeRecipes[k_Final], cc::Transience::Transient);

            if (index > 0)
            {
                executor.SetTransientBudget(0);
            }

            if (!loop.TickUntilShown(root, ingest->NodeRecipes[k_Final]))
            {
                return failures + Fail("freed images: a step did not show");
            }

            const int64_t runs = static_cast<int64_t>(executor.RunsStarted()) - runsBefore;

            if (runs != step.Runs)
            {
                failures += Fail(std::format("freed images: {} runs started, not {}", runs, step.Runs));
            }

            failures += CheckSamples(std::format("freed images ({} then {})", step.First, step.Second),
                                     loop.ReadShown(root),
                                     CpuReference(registry, TwoStepFile("field.", step.First, step.Second), k_Final),
                                     step.Expected);
        }

        return failures;
    }

    // Scenario 8: an image is freed while the GPU has not yet run the pass that reads it.
    int32_t CheckBusyGpu(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry,
                         const rhi::Device& device, ResourceContext& resources)
    {
        constexpr uint32_t k_Final = 2;
        const std::optional<cc::GraphFile> before = loop.Read(TwoStepFile("gpufield.", "8.0", "1.0"));
        const std::optional<cc::GraphFile> after = loop.Read(TwoStepFile("gpufield.", "8.0", "2.0"));

        if (!before.has_value() || !after.has_value())
        {
            return Fail("busy GPU: a file did not read");
        }

        std::expected<cc::GpuProgramId, std::vector<cc::Diagnostic>> program = batch.AddProgram(before->Graph, registry);
        const std::optional<cc::IngestResult> beforeIngest = loop.Ingest(before->Graph);
        const std::optional<cc::IngestResult> afterIngest = loop.Ingest(after->Graph);

        if (!program.has_value() || !beforeIngest.has_value() || !afterIngest.has_value() ||
            !batch.Bind(*program, before->Graph, *beforeIngest).empty())
        {
            return Fail("busy GPU: the first step did not ingest or bind");
        }

        cc::Executor& executor = loop.GetExecutor();
        executor.SetTransientBudget(cc::k_DefaultTransientBudgetBytes);
        cc::Root root{ executor };
        root.Retarget(beforeIngest->NodeRecipes[k_Final], cc::Transience::Transient);

        if (!loop.TickUntilShown(root, beforeIngest->NodeRecipes[k_Final]) ||
            !batch.Bind(*program, after->Graph, *afterIngest).empty())
        {
            return Fail("busy GPU: the first step did not show");
        }

        // everything submitted after this waits for SetValue below
        rhi::TimelineSemaphore gate{ device.Handle() };
        const rhi::SemaphoreSubmitInfo gateWait{ gate.Handle(), 1u, rhi::PipelineStage::AllCommands };
        const rhi::SubmitInfo blocked{ std::span{ &gateWait, 1u }, {}, {} };

        if (rhi::QueueSubmit(device.GetGeneralQueue(), blocked).IsFailure())
        {
            return Fail("busy GPU: the blocking submit failed");
        }

        // final reads the cached raised, and raised is freed once final has recorded
        root.Retarget(afterIngest->NodeRecipes[k_Final], cc::Transience::Transient);
        executor.SetTransientBudget(0);

        for (int32_t tick = 0; tick < 10; ++tick)
        {
            loop.Tick();
        }

        // the worker takes messages in order, so this future proves that it has seen each destroy before it
        BufferCreateInfo markerInfo{};
        markerInfo.Domain = ResourceDomain::GPUToCPU;
        markerInfo.Usage = BufferUsageBits::TransferDestination;
        markerInfo.Size = sizeof(float);
        rhi::ResourceFuture<GraphicsResource> marker = resources.CreateBuffer(markerInfo, {});
        const bool workerCaughtUp = resources.Wait(marker, k_TimeoutNs) == rhi::FutureState::Complete;
        const bool opened = gate.SetValue(1u).IsSuccess();
        int32_t failures = 0;

        if (!workerCaughtUp || !opened)
        {
            failures += Fail("busy GPU: the worker or the gate failed");
        }

        if (!loop.TickUntilShown(root, afterIngest->NodeRecipes[k_Final]))
        {
            return failures + Fail("busy GPU: the second step did not show");
        }

        failures += CheckSamples("busy GPU (8 then 2)", loop.ReadShown(root),
                                 CpuReference(registry, TwoStepFile("field.", "8.0", "2.0"), k_Final), 17.0f);
        [[maybe_unused]] const rhi::OperationFuture destroyed = resources.DestroyResource(marker.Get());

        // with every submit finished, the memory of the freed images must come back while the programs still live
        const auto deadline = std::chrono::steady_clock::now() + k_FreeTimeout;

        while (resources.Counters().RetirementsPending > 0 && std::chrono::steady_clock::now() < deadline)
        {
            loop.Tick();
            std::this_thread::yield();
        }

        const int64_t pending = resources.Counters().RetirementsPending;

        if (pending > 0)
        {
            failures += Fail(std::format("busy GPU: {} destroyed resources still wait for a timeline", pending));
        }

        // the gate's submit must finish before the semaphore goes, and the shown result was submitted after it
        return failures;
    }

    std::expected<std::array<cc::GpuImageShape, 1>, std::string> UncheckedKind::OutputShapes(
        const Params& params, std::span<const cc::GpuImageShape>)
    {
        return std::array{ cc::GpuImageShape{ .Width = params.Width, .Height = params.Height } };
    }

    foundation::Task<cc::KindResult> UncheckedKind::Run(const Params& params, cc::Inputs inputs, cc::Context& context)
    {
        return cc::GpuRun<UncheckedKind>(params, inputs, context);
    }

    std::expected<std::array<cc::GpuImageShape, 1>, std::string> FixedSizeKind::OutputShapes(
        const Params&, std::span<const cc::GpuImageShape>)
    {
        return std::array{ cc::GpuImageShape{ .Width = 4, .Height = 4 } };
    }

    foundation::Task<cc::KindResult> FixedSizeKind::Run(const Params& params, cc::Inputs inputs, cc::Context& context)
    {
        return cc::GpuRun<FixedSizeKind>(params, inputs, context);
    }

    // Reads, ingests and binds a file. A refusal prints its reason, and the result is empty.
    std::optional<cc::IngestResult> BindFile(ContentLoop& loop, cc::GpuBatch& batch, cc::GpuProgramId program,
                                             std::string_view text)
    {
        const std::optional<cc::GraphFile> file = loop.Read(text);
        const std::optional<cc::IngestResult> ingest = file.has_value() ? loop.Ingest(file->Graph) : std::nullopt;

        if (!ingest.has_value())
        {
            return std::nullopt;
        }

        const std::vector<cc::Diagnostic> refused = batch.Bind(program, file->Graph, *ingest);
        PrintDiagnostics("Bind", refused);

        return refused.empty() ? ingest : std::nullopt;
    }

    std::optional<cc::GpuProgramId> AddProgramOf(ContentLoop& loop, cc::GpuBatch& batch,
                                                 const cc::KindRegistry& registry, std::string_view text)
    {
        const std::optional<cc::GraphFile> file = loop.Read(text);

        if (!file.has_value())
        {
            return std::nullopt;
        }

        const std::expected<cc::GpuProgramId, std::vector<cc::Diagnostic>> program = batch.AddProgram(file->Graph,
                                                                                                       registry);

        if (!program.has_value())
        {
            PrintDiagnostics("AddProgram", program.error());

            return std::nullopt;
        }

        return *program;
    }

    int32_t CheckRunCount(std::string_view name, const cc::Executor& executor, uint64_t runs_before, uint64_t expected)
    {
        const uint64_t runs = executor.RunsStarted() - runs_before;

        return runs == expected ? 0 : Fail(std::format("{}: {} runs started, not {}", name, runs, expected));
    }

    // Scenario 9: two equal nodes, each with readers of its own.
    int32_t CheckEqualNodes(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry)
    {
        constexpr uint32_t k_Final = 4;
        const auto twinsFile = [](std::string_view prefix, std::string_view scale)
        {
            return ReplaceAll(ReplaceAll(std::string{ k_TwinsFile }, "@K@", prefix), "@S@", scale);
        };

        const std::optional<cc::GpuProgramId> program = AddProgramOf(loop, batch, registry, twinsFile("gpufield.", "2.0"));
        const std::optional<cc::IngestResult> first =
            program.has_value() ? BindFile(loop, batch, *program, twinsFile("gpufield.", "2.0")) : std::nullopt;

        if (!first.has_value())
        {
            return Fail("equal nodes: the file was refused");
        }

        cc::Executor& executor = loop.GetExecutor();
        executor.SetTransientBudget(cc::k_DefaultTransientBudgetBytes);
        cc::Root root{ executor };
        int32_t failures = 0;
        uint64_t runsBefore = executor.RunsStarted();
        root.Retarget(first->NodeRecipes[k_Final], cc::Transience::Transient);

        if (!loop.TickUntilShown(root, first->NodeRecipes[k_Final]))
        {
            return Fail("equal nodes: the first run did not show");
        }

        failures += CheckRunCount("equal nodes", executor, runsBefore, 4);
        failures += CheckSamples("equal nodes (Scale 2)", loop.ReadShown(root),
                                 CpuReference(registry, twinsFile("field.", "2.0"), k_Final), 4.5f);

        const std::optional<cc::IngestResult> second = BindFile(loop, batch, *program, twinsFile("gpufield.", "3.0"));

        if (!second.has_value())
        {
            return failures + Fail("equal nodes: the edit was refused");
        }

        runsBefore = executor.RunsStarted();
        root.Retarget(second->NodeRecipes[k_Final], cc::Transience::Transient);

        if (!loop.TickUntilShown(root, second->NodeRecipes[k_Final]))
        {
            return failures + Fail("equal nodes: the edit did not show");
        }

        failures += CheckRunCount("equal nodes, edit", executor, runsBefore, 2);
        failures += CheckSamples("equal nodes (Scale 3)", loop.ReadShown(root),
                                 CpuReference(registry, twinsFile("field.", "3.0"), k_Final), 5.5f);

        return failures;
    }

    std::expected<std::array<cc::GpuImageShape, 1>, std::string> RefusableKind::OutputShapes(
        const Params& params, std::span<const cc::GpuImageShape>)
    {
        return std::array{ cc::GpuImageShape{ .Width = params.Bias < 0.0f ? 0u : 4u, .Height = 4u } };
    }

    foundation::Task<cc::KindResult> RefusableKind::Run(const Params& params, cc::Inputs inputs, cc::Context& context)
    {
        return cc::GpuRun<RefusableKind>(params, inputs, context);
    }

    // Blocks the general queue until Open().
    class QueueGate
    {
    public:
        explicit QueueGate(const rhi::Device& device) : gate{ device.Handle() }
        {
            const rhi::SemaphoreSubmitInfo wait{ gate.Handle(), 1u, rhi::PipelineStage::AllCommands };
            const rhi::SubmitInfo blocked{ std::span{ &wait, 1u }, {}, {} };
            isClosed = !rhi::QueueSubmit(device.GetGeneralQueue(), blocked).IsFailure();
        }

        bool IsClosed() const noexcept
        {
            return isClosed;
        }

        bool Open()
        {
            return gate.SetValue(1u).IsSuccess();
        }

    private:
        rhi::TimelineSemaphore gate;
        bool isClosed{ false };
    };

    // Scenario 10: two programs share ground and raised, and only the program that was bound last runs them.
    int32_t CheckSharedRecipe(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry,
                              const rhi::Device& device)
    {
        constexpr uint32_t k_Final = 2;
        const std::string firstFile = TwoStepFile("gpufield.", "9.0", "1.0");
        const std::string secondFile = TwoStepFile("gpufield.", "9.0", "2.0");
        const std::optional<cc::GpuProgramId> firstProgram = AddProgramOf(loop, batch, registry, firstFile);
        const std::optional<cc::GpuProgramId> secondProgram = AddProgramOf(loop, batch, registry, secondFile);

        if (!firstProgram.has_value() || !secondProgram.has_value())
        {
            return Fail("shared recipe: a program was refused");
        }

        const std::optional<cc::IngestResult> first = BindFile(loop, batch, *firstProgram, firstFile);
        const std::optional<cc::IngestResult> second = BindFile(loop, batch, *secondProgram, secondFile);

        if (!first.has_value() || !second.has_value())
        {
            return Fail("shared recipe: a file was refused");
        }

        cc::Executor& executor = loop.GetExecutor();
        executor.SetTransientBudget(cc::k_DefaultTransientBudgetBytes);
        int32_t failures = 0;
        const uint64_t runsBefore = executor.RunsStarted();
        cc::Root firstRoot{ executor };

        {
            cc::Root secondRoot{ executor };
            firstRoot.Retarget(first->NodeRecipes[k_Final], cc::Transience::Transient);
            secondRoot.Retarget(second->NodeRecipes[k_Final], cc::Transience::Transient);

            if (!loop.TickUntilShown(firstRoot, first->NodeRecipes[k_Final]) ||
                !loop.TickUntilShown(secondRoot, second->NodeRecipes[k_Final]))
            {
                return Fail("shared recipe: the first step did not show");
            }

            failures += CheckRunCount("shared recipe", executor, runsBefore, 4);
            failures += CheckSamples("shared recipe (program 1)", loop.ReadShown(firstRoot),
                                     CpuReference(registry, TwoStepFile("field.", "9.0", "1.0"), k_Final), 9.5f);
            failures += CheckSamples("shared recipe (program 2)", loop.ReadShown(secondRoot),
                                     CpuReference(registry, TwoStepFile("field.", "9.0", "2.0"), k_Final), 19.0f);
        }

        // The first program reads raised, which the second one made. raised is freed while the GPU cannot run that read,
        // and every submit of the second program has finished.
        const std::string thirdFile = TwoStepFile("gpufield.", "9.0", "4.0");
        const std::optional<cc::IngestResult> third = BindFile(loop, batch, *firstProgram, thirdFile);
        QueueGate gate{ device };

        if (!third.has_value() || !gate.IsClosed())
        {
            return failures + Fail("shared recipe: the third file or the gate failed");
        }

        firstRoot.Retarget(third->NodeRecipes[k_Final], cc::Transience::Transient);
        executor.SetTransientBudget(0);

        for (int32_t tick = 0; tick < 10; ++tick)
        {
            loop.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds{ 5 });
        }

        if (!gate.Open() || !loop.TickUntilShown(firstRoot, third->NodeRecipes[k_Final]))
        {
            return failures + Fail("shared recipe: the third step did not show");
        }

        failures += CheckSamples("shared recipe (freed)", loop.ReadShown(firstRoot),
                                 CpuReference(registry, TwoStepFile("field.", "9.0", "4.0"), k_Final), 38.0f);

        return failures;
    }

    // Ticks until the worker has seen each destroy and has freed the images. False after a timeout.
    bool TickUntilFreed(ContentLoop& loop, const ResourceContext& resources)
    {
        const auto deadline = std::chrono::steady_clock::now() + k_FreeTimeout;

        for (int32_t tick = 0; tick < 10 || resources.Counters().RetirementsPending > 0; ++tick)
        {
            if (std::chrono::steady_clock::now() > deadline)
            {
                return false;
            }

            loop.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds{ 2 });
        }

        return true;
    }

    // Scenario 11: the context refuses an image that a recorded run needs.
    int32_t CheckRefusedImage(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry,
                              const ResourceContext& resources)
    {
        const std::string refusedFile = ReplaceAll(std::string{ k_RefusedImageFile }, "@W@", "0");
        const std::string goodFile = ReplaceAll(std::string{ k_RefusedImageFile }, "@W@", "4");
        const std::optional<cc::GpuProgramId> program = AddProgramOf(loop, batch, registry, refusedFile);
        const std::optional<cc::IngestResult> refused =
            program.has_value() ? BindFile(loop, batch, *program, refusedFile) : std::nullopt;

        if (!refused.has_value())
        {
            return Fail("refused image: the file was refused");
        }

        cc::Executor& executor = loop.GetExecutor();
        cc::Root root{ executor };
        const cc::RecipeId below = refused->NodeRecipes[1];
        root.Retarget(below, cc::Transience::Transient);

        if (loop.TickUntilShown(root, below))
        {
            return Fail("refused image: the run succeeded");
        }

        int32_t failures = 0;
        const cc::ContentError error = root.View().Error;

        if (error.Code != cc::ContentErrorCode::InputFailed || error.Origin != refused->NodeRecipes[0])
        {
            return Fail("refused image: the target does not say that its input failed");
        }

        const std::span<const cc::Diagnostic> diagnostics = executor.FailureDiagnostics(error.Failure);

        if (diagnostics.size() != 1 || diagnostics[0].Code != cc::DiagnosticCode::GpuPassFailed)
        {
            PrintDiagnostics("refused image", diagnostics);
            failures += Fail("refused image: the failure has no GpuPassFailed");
        }

        // the same two nodes, with an image that works
        const std::optional<cc::IngestResult> good = BindFile(loop, batch, *program, goodFile);

        if (!good.has_value())
        {
            return failures + Fail("refused image: the good file was refused");
        }

        if (!TickUntilFreed(loop, resources))
        {
            return failures + Fail("refused image: the image of the failed run was not freed");
        }

        // The first node alone. A trigger that the failed second node had left would run its pass now, and write to an
        // image that is destroyed.
        root.Retarget(good->NodeRecipes[0], cc::Transience::Transient);

        if (!loop.TickUntilShown(root, good->NodeRecipes[0]))
        {
            return failures + Fail("refused image: the first node did not work again");
        }

        root.Retarget(good->NodeRecipes[1], cc::Transience::Transient);

        if (!loop.TickUntilShown(root, good->NodeRecipes[1]))
        {
            return failures + Fail("refused image: the program did not work again");
        }

        const std::vector<float> samples = loop.ReadShown(root);
        const std::vector<float> expected(16, 6.0f);

        return failures + CheckSamples("refused image, then a good one", samples, expected, 6.0f);
    }

    // Scenario 11, second part: Loom's rows still hold the freed images of a run that worked. The reader of the refused
    // image must not run on them.
    int32_t CheckRefusedImageAfterGoodOne(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry,
                                          const ResourceContext& resources)
    {
        const std::string fiveRows = ReplaceAll(std::string{ k_RefusedImageFile }, "\"Height\": 4", "\"Height\": 5");
        const std::string goodFile = ReplaceAll(fiveRows, "@W@", "4");
        const std::string refusedFile = ReplaceAll(fiveRows, "@W@", "0");
        const std::optional<cc::GpuProgramId> program = AddProgramOf(loop, batch, registry, goodFile);
        const std::optional<cc::IngestResult> good =
            program.has_value() ? BindFile(loop, batch, *program, goodFile) : std::nullopt;
        const std::optional<cc::IngestResult> refused =
            program.has_value() ? BindFile(loop, batch, *program, refusedFile) : std::nullopt;

        if (!good.has_value() || !refused.has_value())
        {
            return Fail("refused image after a good one: a file was refused");
        }

        cc::Executor& executor = loop.GetExecutor();
        executor.SetTransientBudget(0);

        {
            cc::Root root{ executor };
            root.Retarget(good->NodeRecipes[1], cc::Transience::Transient);

            if (!loop.TickUntilShown(root, good->NodeRecipes[1]))
            {
                return Fail("refused image after a good one: the good run did not show");
            }
        }

        if (!TickUntilFreed(loop, resources))
        {
            return Fail("refused image after a good one: the good images were not freed");
        }

        cc::Root root{ executor };
        root.Retarget(refused->NodeRecipes[1], cc::Transience::Transient);

        if (loop.TickUntilShown(root, refused->NodeRecipes[1]))
        {
            return Fail("refused image after a good one: the run succeeded");
        }

        return 0;
    }

    // Scenario 12: the memory of a run belongs to it until the GPU has finished.
    int32_t CheckHeldMemory(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry,
                            const rhi::Device& device)
    {
        constexpr uint32_t k_Final = 2;
        constexpr uint64_t k_FieldBytes = 8 * 8 * sizeof(float);
        const std::string file = TwoStepFile("gpufield.", "12.0", "1.0");
        const std::optional<cc::GpuProgramId> program = AddProgramOf(loop, batch, registry, file);
        const std::optional<cc::IngestResult> ingest =
            program.has_value() ? BindFile(loop, batch, *program, file) : std::nullopt;
        QueueGate gate{ device };

        if (!ingest.has_value() || !gate.IsClosed() || batch.AvailableGpuBytes() == 0)
        {
            return Fail("held memory: the file, the gate or the budget of the driver failed");
        }

        cc::Executor& executor = loop.GetExecutor();
        // the other scenarios can cache ground
        executor.SetTransientBudget(0);
        cc::Root root{ executor };
        root.Retarget(ingest->NodeRecipes[k_Final], cc::Transience::Transient);

        if (!loop.TickUntilShown(root, ingest->NodeRecipes[k_Final]))
        {
            return Fail("held memory: the target did not show behind the gate");
        }

        int32_t failures = 0;
        loop.Tick();

        if (executor.GpuMemoryInUse() != 3 * k_FieldBytes)
        {
            failures += Fail(std::format("held memory: {} bytes held behind the gate, not {}", executor.GpuMemoryInUse(),
                                         3 * k_FieldBytes));
        }

        const bool opened = gate.Open();
        const auto deadline = std::chrono::steady_clock::now() + k_FreeTimeout;

        while (executor.GpuMemoryInUse() != 0 && std::chrono::steady_clock::now() < deadline)
        {
            loop.Tick();
            std::this_thread::yield();
        }

        if (!opened || executor.GpuMemoryInUse() != 0)
        {
            failures += Fail("held memory: the memory did not come back after the gate opened");
        }

        if (failures == 0)
        {
            std::cout << "held memory: three runs held their memory until the GPU had finished\n";
        }

        return failures;
    }

    // Scenario 13: a pass that Loom was asked to run can never run, because its shader was refused.
    int32_t CheckRefusedShader(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry,
                               const ResourceContext& resources, loom::CollectingSink& loom_sink)
    {
        if (loom_sink.ErrorCount() != 0)
        {
            return Fail("refused shader: Loom reported an error before this scenario");
        }

        const std::string failedFile = ChainFile("gpufield.", "20.0");
        const std::string goodFile = ChainFile("gpufield.", "21.0");
        cc::Executor& executor = loop.GetExecutor();
        executor.SetTransientBudget(cc::k_DefaultTransientBudgetBytes);
        std::optional<cc::GpuProgramId> badProgram;

        {
            const ShaderRefusal refusal;
            cc::Root root{ executor };
            badProgram = AddProgramOf(loop, batch, registry, failedFile);
            const std::optional<cc::IngestResult> failed =
                badProgram.has_value() ? BindFile(loop, batch, *badProgram, failedFile) : std::nullopt;

            if (!failed.has_value())
            {
                return Fail("refused shader: the file was refused");
            }

            root.Retarget(failed->NodeRecipes[k_Total], cc::Transience::Transient);

            if (loop.TickUntilShown(root, failed->NodeRecipes[k_Total]))
            {
                return Fail("refused shader: the run succeeded");
            }

            const cc::ContentError error = root.View().Error;

            if (error.Code != cc::ContentErrorCode::InputFailed || error.Origin != failed->NodeRecipes[k_Raised])
            {
                return Fail("refused shader: the target does not say that its input failed");
            }
        }

        int32_t failures = 0;
        const auto isRefusedShader = [](const loom::Diagnostic& diagnostic)
        {
            return diagnostic.Code == loom::DiagnosticCode::LM705;
        };

        if (loom_sink.ErrorCount() != k_ExpectedLoomErrors || std::ranges::none_of(loom_sink.Diagnostics(), isRefusedShader))
        {
            PrintLoomDiagnostics(loom_sink);
            failures += Fail("refused shader: Loom did not report one shader");
        }

        if (!TickUntilFreed(loop, resources))
        {
            return failures + Fail("refused shader: the images of the failed runs were not freed");
        }

        // a program with a good shader makes raised
        const std::optional<cc::GpuProgramId> goodProgram = AddProgramOf(loop, batch, registry, goodFile);
        const std::optional<cc::IngestResult> good =
            goodProgram.has_value() ? BindFile(loop, batch, *goodProgram, goodFile) : std::nullopt;

        if (!good.has_value())
        {
            return failures + Fail("refused shader: the good file was refused");
        }

        cc::Root raisedRoot{ executor };
        raisedRoot.Retarget(good->NodeRecipes[k_Raised], cc::Transience::Transient);

        if (!loop.TickUntilShown(raisedRoot, good->NodeRecipes[k_Raised]))
        {
            return failures + Fail("refused shader: the good program did not work");
        }

        // total runs in the program with the bad shader, and reads the good image. If Loom still had the trigger of the
        // failed pass, it would skip total forever.
        if (!BindFile(loop, batch, *badProgram, goodFile).has_value())
        {
            return failures + Fail("refused shader: the program refused the good file");
        }

        cc::Root totalRoot{ executor };
        totalRoot.Retarget(good->NodeRecipes[k_Total], cc::Transience::Transient);

        if (!loop.TickUntilShown(totalRoot, good->NodeRecipes[k_Total]))
        {
            return failures + Fail("refused shader: the reader of the good image did not run");
        }

        return failures + CheckSamples("refused shader, then a good image", loop.ReadShown(totalRoot),
                                       CpuReference(registry, ChainFile("field.", "21.0"), k_Total), 22.5f);
    }

    // Scenario 14: each step makes raised in one program, and reads it in the other one.
    int32_t CheckLongScrub(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry)
    {
        constexpr uint32_t k_RaisedStep = 1;
        constexpr uint32_t k_Final = 2;
        constexpr int32_t k_Steps = 200;
        constexpr int32_t k_StepsBetweenFrees = 10;
        // two steps of three recipes, and the images that the GPU still uses
        constexpr size_t k_MostSlots = 32;
        const std::optional<cc::GpuProgramId> maker = AddProgramOf(loop, batch, registry, TwoStepFile("gpufield.", "1.0", "1.0"));
        const std::optional<cc::GpuProgramId> reader = AddProgramOf(loop, batch, registry, TwoStepFile("gpufield.", "1.0", "1.0"));

        if (!maker.has_value() || !reader.has_value())
        {
            return Fail("long scrub: a program was refused");
        }

        cc::Executor& executor = loop.GetExecutor();
        executor.SetTransientBudget(0);
        cc::IngestResult open;

        for (int32_t step = 0; step < k_Steps; ++step)
        {
            // Every image of a step is freed at its end, so the next step uses the same slots, in another order.
            cc::Root raised{ executor };
            cc::Root root{ executor };
            const std::string file = TwoStepFile("gpufield.", std::format("{}.0", 100 + step), "1.0");
            std::optional<cc::IngestResult> edited = BindFile(loop, batch, *maker, file);

            if (!edited.has_value())
            {
                return Fail("long scrub: a step was refused");
            }

            open = std::move(*edited);
            raised.Retarget(open.NodeRecipes[k_RaisedStep], cc::Transience::Transient);

            if (!loop.TickUntilShown(raised, open.NodeRecipes[k_RaisedStep]) ||
                !BindFile(loop, batch, *reader, file).has_value())
            {
                return Fail("long scrub: raised did not show");
            }

            // A row of the reader then still has an old id, whose slot has the image of this step.
            const bool isRead = step % 5 < 2;

            if (!isRead)
            {
                continue;
            }

            root.Retarget(open.NodeRecipes[k_Final], cc::Transience::Transient);

            if (!loop.TickUntilShown(root, open.NodeRecipes[k_Final]))
            {
                return Fail("long scrub: final did not show");
            }

            const std::vector<float> samples = loop.ReadShown(root);
            const float expected = static_cast<float>(100 + step) + 0.5f;

            if (samples.empty() || std::ranges::count(samples, expected) != std::ssize(samples))
            {
                return Fail(std::format("long scrub: step {} does not show {}", step, expected));
            }

            if (step % k_StepsBetweenFrees == 0)
            {
                executor.FreeUnusedRecipes();
            }
        }

        open = cc::IngestResult{};
        executor.FreeUnusedRecipes();
        const cc::GpuBatchCounts counts = batch.Counts();

        if (counts.BoundRecipes > k_MostSlots || counts.ArtifactSlots > k_MostSlots)
        {
            return Fail(std::format("long scrub: the batch has {} recipes and {} image slots after {} steps",
                                    counts.BoundRecipes, counts.ArtifactSlots, k_Steps));
        }

        std::cout << std::format("long scrub: {} steps left {} recipes and {} image slots in the batch\n", k_Steps,
                                 counts.BoundRecipes, counts.ArtifactSlots);

        return 0;
    }

    // ground (1), then `length` nodes that each add `bias`. Each length is another graph shape.
    cc::AuthoredGraph LineGraph(uint32_t length, float bias)
    {
        cc::AuthoredGraph graph;
        graph.Nodes.push_back(cc::AuthoredNode
        {
            .KindName = "gpufield.Const",
            .Params = cc::ParamsBox::Make(cc::field::ConstParams{ .Width = 8, .Height = 8, .Value = 1.0f }),
        });

        for (uint32_t index = 0; index < length; ++index)
        {
            graph.Nodes.push_back(cc::AuthoredNode
            {
                .KindName = "gpufield.ScaleBias",
                .Params = cc::ParamsBox::Make(cc::field::ScaleBiasParams{ .Scale = 1.0f, .Bias = bias }),
            });
            graph.Edges.push_back(cc::AuthoredEdge{ index, "Field", index + 1, "Source" });
        }

        return graph;
    }

    // An open graph, as an editor has it.
    struct OpenLine
    {
        cc::IngestResult Recipes;
        cc::GpuProgramHold Program;
    };

    std::optional<OpenLine> OpenGraph(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry,
                                      const cc::AuthoredGraph& graph)
    {
        std::optional<cc::IngestResult> ingest = loop.Ingest(graph);

        if (!ingest.has_value())
        {
            return std::nullopt;
        }

        std::expected<cc::GpuProgramHold, std::vector<cc::Diagnostic>> program = batch.OpenGraph(graph, registry, *ingest);

        if (!program.has_value())
        {
            PrintDiagnostics("OpenGraph", program.error());

            return std::nullopt;
        }

        return OpenLine{ .Recipes = std::move(*ingest), .Program = std::move(*program) };
    }

    std::optional<OpenLine> OpenLineGraph(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry,
                                          uint32_t length, float bias)
    {
        return OpenGraph(loop, batch, registry, LineGraph(length, bias));
    }

    // Opens enough other graph shapes to remove every closed program that was there before.
    void PushOutPrograms(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry)
    {
        for (uint32_t length = 31; length <= 31 + cc::k_MaxClosedPrograms; ++length)
        {
            [[maybe_unused]] const std::optional<OpenLine> open = OpenLineGraph(loop, batch, registry, length, 0.25f);
        }

        loop.Tick();
    }

    // A pass that did not run leaves a wait in Loom, for the program that made its input. That program goes, and then the
    // pass runs.
    int32_t CheckWaitForRemovedProgram(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry)
    {
        const auto readerGraph = [](float bias)
        {
            cc::AuthoredGraph graph = LineGraph(1, bias);
            graph.Nodes[0].Params = cc::ParamsBox::Make(cc::field::ConstParams{ .Width = 8, .Height = 8, .Value = 77.0f });
            graph.Nodes[1].KindName = RefusableKind::Name;

            return graph;
        };
        cc::AuthoredGraph makerGraph = LineGraph(1, 1.0f);
        makerGraph.Nodes[0].Params = readerGraph(0.0f).Nodes[0].Params;
        cc::Root root{ loop.GetExecutor() };
        std::optional<OpenLine> maker = OpenGraph(loop, batch, registry, makerGraph);

        if (!maker.has_value())
        {
            return Fail("wire edits: the maker was refused");
        }

        root.Retarget(maker->Recipes.NodeRecipes[0], cc::Transience::Transient);

        if (!loop.TickUntilShown(root, maker->Recipes.NodeRecipes[0]))
        {
            return Fail("wire edits: the maker did not show");
        }

        const cc::GpuProgramId makerProgram = maker->Program.Id();
        std::optional<OpenLine> reader = OpenGraph(loop, batch, registry, readerGraph(-1.0f));

        // the same edges, but another kind
        if (!reader.has_value() || reader->Program.Id() == makerProgram)
        {
            return Fail("wire edits: a graph with another kind has the program of the first one");
        }

        cc::Root failed{ loop.GetExecutor() };
        failed.Retarget(reader->Recipes.NodeRecipes[1], cc::Transience::Transient);

        if (loop.TickUntilShown(failed, reader->Recipes.NodeRecipes[1]))
        {
            return Fail("wire edits: a refused image gave a result");
        }

        maker.reset();
        PushOutPrograms(loop, batch, registry);
        reader = OpenGraph(loop, batch, registry, readerGraph(2.0f));

        if (!reader.has_value())
        {
            return Fail("wire edits: the reader was refused");
        }

        root.Retarget(reader->Recipes.NodeRecipes[1], cc::Transience::Transient);

        if (!loop.TickUntilShown(root, reader->Recipes.NodeRecipes[1]))
        {
            return Fail("wire edits: the reader did not show");
        }

        const std::vector<float> samples = loop.ReadShown(root);

        if (samples.empty() || std::ranges::count(samples, 79.0f) != std::ssize(samples))
        {
            return Fail("wire edits: the reader does not show 79");
        }

        return 0;
    }

    // Shows the last node of the line, and compares every sample.
    int32_t ShowLine(ContentLoop& loop, cc::Root& root, const OpenLine& open, uint32_t length, float bias)
    {
        root.Retarget(open.Recipes.NodeRecipes[length], cc::Transience::Transient);

        if (!loop.TickUntilShown(root, open.Recipes.NodeRecipes[length]))
        {
            return Fail(std::format("wire edits: a line of {} did not show", length));
        }

        const std::vector<float> samples = loop.ReadShown(root);
        const float expected = 1.0f + bias * static_cast<float>(length);

        if (samples.empty() || std::ranges::count(samples, expected) != std::ssize(samples))
        {
            return Fail(std::format("wire edits: a line of {} does not show {}", length, expected));
        }

        return 0;
    }

    // Scenario 15
    int32_t CheckWireEdits(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry,
                           const rhi::Device& device)
    {
        constexpr uint32_t k_OtherLength = 50;
        constexpr uint32_t k_LastLength = 30;
        constexpr float k_Bias = 0.25f;
        const size_t before = batch.Counts().Programs;
        const size_t most = before + cc::k_MaxClosedPrograms + 2;
        cc::Executor& executor = loop.GetExecutor();
        executor.SetTransientBudget(cc::k_DefaultTransientBudgetBytes);
        std::optional<cc::Root> otherRoot{ std::in_place, executor };
        cc::Root root{ executor };
        std::optional<OpenLine> other = OpenLineGraph(loop, batch, registry, k_OtherLength, 1.0f);

        if (!other.has_value())
        {
            return Fail("wire edits: the other graph was refused");
        }

        int32_t failures = ShowLine(loop, *otherRoot, *other, k_OtherLength, 1.0f);
        std::optional<OpenLine> open;
        cc::GpuProgramId previousProgram;

        // Each step reads the cached image of the step before, whose program goes later.
        for (uint32_t length = 1; length <= k_LastLength; ++length)
        {
            std::optional<OpenLine> edited = OpenLineGraph(loop, batch, registry, length, k_Bias);

            if (!edited.has_value())
            {
                return failures + Fail("wire edits: a step was refused");
            }

            const uint64_t runsBefore = executor.RunsStarted();
            failures += ShowLine(loop, root, *edited, length, k_Bias);
            failures += CheckRunCount("wire edits", executor, runsBefore, 1);
            previousProgram = open.has_value() ? open->Program.Id() : cc::GpuProgramId{};
            open = std::move(edited);
        }

        loop.Tick();

        if (batch.Counts().Programs > most)
        {
            return failures + Fail(std::format("wire edits: {} programs are left", batch.Counts().Programs));
        }

        // the reverse of an edit finds the program
        const cc::GpuProgramId lastProgram = open->Program.Id();
        open = OpenLineGraph(loop, batch, registry, k_LastLength - 1, k_Bias);

        if (!open.has_value() || open->Program.Id() != previousProgram)
        {
            return failures + Fail("wire edits: an undo made a new program");
        }

        open = OpenLineGraph(loop, batch, registry, k_LastLength, k_Bias);

        if (!open.has_value() || open->Program.Id() != lastProgram)
        {
            return failures + Fail("wire edits: a redo made a new program");
        }

        // Adding pure-CPU nodes alongside the GPU subgraph must reuse the existing GPU program.
        {
            cc::AuthoredGraph withCpu = LineGraph(k_LastLength, k_Bias);
            const uint32_t cpuConstIndex = static_cast<uint32_t>(withCpu.Nodes.size());
            withCpu.Nodes.push_back(cc::AuthoredNode
            {
                .KindName = "field.Const",
                .Params = cc::ParamsBox::Make(cc::field::ConstParams{ .Width = 4, .Height = 4, .Value = 3.0f }),
            });
            withCpu.Nodes.push_back(cc::AuthoredNode
            {
                .KindName = "field.ScaleBias",
                .Params = cc::ParamsBox::Make(cc::field::ScaleBiasParams{ .Scale = 2.0f, .Bias = 1.0f }),
            });
            withCpu.Edges.push_back(cc::AuthoredEdge{ cpuConstIndex, "Field", cpuConstIndex + 1, "Source" });
            const std::optional<OpenLine> mixedOpen = OpenGraph(loop, batch, registry, withCpu);

            if (!mixedOpen.has_value() || mixedOpen->Program.Id() != lastProgram)
            {
                return failures + Fail("wire edits: adding pure-CPU nodes rebuilt the GPU program");
            }
        }

        // The first image is from a program that is gone, and a new shape reads it.
        failures += ShowLine(loop, root, *open, 1, k_Bias);

        // the graph that stayed open has its program, and new values run in it
        const cc::GpuProgramId otherProgram = other->Program.Id();
        other = OpenLineGraph(loop, batch, registry, k_OtherLength, 2.0f);

        if (!other.has_value() || other->Program.Id() != otherProgram)
        {
            return failures + Fail("wire edits: the open graph lost its program");
        }

        failures += ShowLine(loop, *otherRoot, *other, k_OtherLength, 2.0f);

        // A graph with the first nodes of the open one is opened, closed and pushed out. The open one can still run them.
        otherRoot = std::nullopt;
        open = OpenLineGraph(loop, batch, registry, 20, 2.0f);
        open.reset();
        PushOutPrograms(loop, batch, registry);
        executor.SetTransientBudget(0);
        loop.Tick();
        executor.SetTransientBudget(cc::k_DefaultTransientBudgetBytes);
        otherRoot.emplace(executor);
        const uint64_t runsBefore = executor.RunsStarted();
        failures += ShowLine(loop, *otherRoot, *other, k_OtherLength, 2.0f);
        failures += CheckRunCount("wire edits, shared nodes", executor, runsBefore, k_OtherLength + 1);

        failures += CheckWaitForRemovedProgram(loop, batch, registry);
        PushOutPrograms(loop, batch, registry);

        // While the GPU cannot finish, every program stays.
        QueueGate gate{ device };
        const size_t beforeGate = batch.Counts().Programs;

        for (uint32_t length = 60; length < 60 + 2 * cc::k_MaxClosedPrograms; ++length)
        {
            std::optional<OpenLine> edited = OpenLineGraph(loop, batch, registry, length, k_Bias);

            if (!edited.has_value())
            {
                return failures + Fail("wire edits: a step with a busy GPU was refused");
            }

            root.Retarget(edited->Recipes.NodeRecipes[length], cc::Transience::Transient);
            open = std::move(edited);

            for (int32_t tick = 0; tick < 4; ++tick)
            {
                loop.Tick();
                std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
            }
        }

        if (batch.Counts().Programs != beforeGate + 2 * cc::k_MaxClosedPrograms)
        {
            failures += Fail("wire edits: a program went while the GPU was busy");
        }

        const uint32_t lastLength = 60 + 2 * static_cast<uint32_t>(cc::k_MaxClosedPrograms) - 1;

        if (!gate.Open())
        {
            return failures + Fail("wire edits: the gate did not open");
        }

        failures += ShowLine(loop, root, *open, lastLength, k_Bias);
        open.reset();
        other.reset();
        const auto deadline = std::chrono::steady_clock::now() + k_FreeTimeout;

        while (batch.Counts().Programs > before + cc::k_MaxClosedPrograms && std::chrono::steady_clock::now() < deadline)
        {
            loop.Tick();
            std::this_thread::yield();
        }

        if (batch.Counts().Programs != before + cc::k_MaxClosedPrograms)
        {
            failures += Fail(std::format("wire edits: {} programs are left at the end", batch.Counts().Programs - before));
        }

        std::cout << std::format("wire edits: {} programs of closed graphs are left\n", batch.Counts().Programs - before);

        return failures;
    }

    struct DirectValue
    {
        bool IsComplete{ false };
        // A Const with no size fails in its run, and so does every reader.
        bool Fails{ false };
        float Value{ 0.0f };
    };

    // What each node must show, from the document alone. Every sample of a field has the same value.
    class DirectValues
    {
    public:
        explicit DirectValues(const graphdoc::GraphDocument& document) : document{ &document }
        {
        }

        DirectValue Of(graphdoc::NodeId node)
        {
            const auto known = values.find(node);

            if (known == values.end())
            {
                const DirectValue value = compute(*document->Find(node));

                return values.emplace(node, value).first->second;
            }

            return known->second;
        }

    private:
        DirectValue valueIn(graphdoc::NodeId node, std::string_view slot)
        {
            for (const graphdoc::Wire& wire : document->Wires())
            {
                if (wire.To == node && wire.Slot == slot)
                {
                    return Of(wire.From);
                }
            }

            return DirectValue{};
        }

        DirectValue compute(const graphdoc::DocumentNode& node)
        {
            if (const cc::field::ConstParams* const params = node.Params.As<cc::field::ConstParams>())
            {
                return DirectValue{ .IsComplete = true, .Fails = params->Width == 0, .Value = params->Value };
            }

            if (const cc::field::ScaleBiasParams* const params = node.Params.As<cc::field::ScaleBiasParams>())
            {
                DirectValue source = valueIn(node.Id, "Source");
                source.Value = source.Value * params->Scale + params->Bias;

                return source;
            }

            const DirectValue left = valueIn(node.Id, "Left");
            const DirectValue right = valueIn(node.Id, "Right");

            return DirectValue
            {
                .IsComplete = left.IsComplete && right.IsComplete,
                .Fails = left.Fails || right.Fails,
                .Value = left.Value + right.Value,
            };
        }

        const graphdoc::GraphDocument* document{ nullptr };
        std::map<graphdoc::NodeId, DirectValue> values;
    };

    // Scenario 16
    int32_t CheckRandomEdits(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry)
    {
        constexpr int32_t k_Edits = 600;
        constexpr int32_t k_EditsPerCheck = 15;
        constexpr int32_t k_MostNodes = 14;
        const size_t programsBefore = batch.Counts().Programs;
        cc::Executor& executor = loop.GetExecutor();
        executor.SetTransientBudget(cc::k_DefaultTransientBudgetBytes);
        graphdoc::GraphDocument document{ registry };
        graphdoc::GpuGraphBinder binder{ batch, registry };
        graphdoc::LiveGraph live{ executor, loop.Recipes(), &binder };
        std::mt19937 random{ 7 };
        const auto pick = [&random](int32_t count)
        {
            return std::uniform_int_distribution<int32_t>{ 0, count - 1 }(random);
        };
        const auto anyNode = [&document, &pick]() -> const graphdoc::DocumentNode&
        {
            const auto nodes = document.Nodes();

            return nodes[static_cast<size_t>(pick(static_cast<int32_t>(nodes.size())))];
        };
        int32_t compared = 0;
        int32_t whileBusy = 0;

        for (int32_t edit = 1; edit <= k_Edits; ++edit)
        {
            whileBusy += executor.Idle() ? 0 : 1;
            const int32_t choice = pick(100);
            const int32_t nodeCount = static_cast<int32_t>(document.Nodes().size());
            graphdoc::EditResult result = graphdoc::EditResult::Success;

            if (nodeCount < 4 || (choice < 18 && nodeCount < k_MostNodes))
            {
                constexpr std::string_view k_Kinds[]{ "gpufield.Const", "gpufield.ScaleBias", "gpufield.Add" };
                const int32_t kind = nodeCount == 0 ? 0 : pick(3);
                const std::expected<graphdoc::NodeId, graphdoc::EditResult> node = document.AddNode(k_Kinds[kind], {});

                if (kind == 0 && node.has_value())
                {
                    const cc::field::ConstParams params{ .Width = 8, .Height = 8, .Value = 1.0f };
                    result = document.SetParams(*node, cc::ParamsBox::Make(params));
                }
            }
            else if (choice < 23)
            {
                result = document.RemoveNode(anyNode().Id);
            }
            else if (choice < 60)
            {
                const graphdoc::DocumentNode& to = anyNode();
                const std::span<const cc::Slot> slots = registry.Ops(to.Kind).Slots;

                if (!slots.empty())
                {
                    const cc::Slot& slot = slots[static_cast<size_t>(pick(static_cast<int32_t>(slots.size())))];
                    const graphdoc::Wire wire{ anyNode().Id, "Field", to.Id, slot.Name };
                    const graphdoc::EditResult connected = document.Connect(wire);
                    result = connected == graphdoc::EditResult::WouldMakeCycle ? result : connected;
                }
            }
            else if (choice < 75)
            {
                document.Undo();
            }
            else if (choice < 82)
            {
                document.Redo();
            }
            else
            {
                const graphdoc::DocumentNode& node = anyNode();

                if (node.Params.As<cc::field::ConstParams>() != nullptr)
                {
                    const float value = static_cast<float>(pick(8));
                    const cc::field::ConstParams params{ .Width = 8, .Height = 8, .Value = value };
                    result = document.SetParams(node.Id, cc::ParamsBox::Make(params));
                }
                else if (node.Params.As<cc::field::ScaleBiasParams>() != nullptr)
                {
                    // small whole numbers, so that every result is exact
                    const float scale = static_cast<float>(pick(2));
                    const float bias = static_cast<float>(pick(8));
                    const cc::field::ScaleBiasParams params{ .Scale = scale, .Bias = bias };
                    result = document.SetParams(node.Id, cc::ParamsBox::Make(params));
                }
            }

            if (result != graphdoc::EditResult::Success)
            {
                return Fail(std::format("random edits: edit {} gave {}", edit, graphdoc::ToString(result)));
            }

            const std::vector<cc::Diagnostic> refused = live.Update(document, cc::Transience::Transient);

            if (!refused.empty())
            {
                PrintDiagnostics("LiveGraph", refused);

                return Fail("random edits: a graph was refused");
            }

            for (int32_t ticks = pick(2); ticks > 0; --ticks)
            {
                loop.Tick();
            }

            if (edit % k_EditsPerCheck != 0)
            {
                continue;
            }

            DirectValues direct{ document };

            for (const graphdoc::DocumentNode& node : document.Nodes())
            {
                const DirectValue expected = direct.Of(node.Id);
                const cc::Root* const root = live.RootOf(node.Id);

                if (expected.IsComplete != (root != nullptr))
                {
                    return Fail(std::format("random edits: edit {}, node {} is not in the right part", edit,
                                            node.Id.Value));
                }

                if (root == nullptr)
                {
                    continue;
                }

                if (loop.TickUntilShown(*root, root->View().Target) == expected.Fails)
                {
                    return Fail(std::format("random edits: edit {}, node {} {}", edit, node.Id.Value,
                                            expected.Fails ? "did not fail" : "did not show"));
                }

                if (expected.Fails)
                {
                    continue;
                }

                const std::vector<float> samples = loop.ReadShown(*root);

                if (samples.empty() || std::ranges::count(samples, expected.Value) != std::ssize(samples))
                {
                    return Fail(std::format("random edits: edit {}, node {} shows {} and not {}", edit, node.Id.Value,
                                            samples.empty() ? -1.0f : samples.front(), expected.Value));
                }

                ++compared;
            }

            if (batch.Counts().Programs > programsBefore + cc::k_MaxClosedPrograms + 1 + k_EditsPerCheck)
            {
                return Fail(std::format("random edits: {} programs", batch.Counts().Programs - programsBefore));
            }
        }

        std::cout << std::format("random edits: {} nodes compared after {} edits, {} of them during runs\n", compared,
                                 k_Edits, whileBusy);

        return compared > 100 && whileBusy > 50 ? 0 : Fail("random edits: too little was compared");
    }

    constexpr loom::ResourceKey<loom::Image> k_ReaderInput{ "ContentGpuTest.ReaderInput" };
    constexpr loom::PassKey k_ReaderPass{ "ContentGpuTest.Read" };

    // The barrier and the wait of the pass are what this scenario needs, so it records nothing.
    void RecordNothing(loom::RecordContext&)
    {
    }

    // A graph of an application, which reads an image of cc.
    std::unique_ptr<loom::Graph> MakeReader(ResourceContext& resources, const rhi::Device& device,
                                            const loom::CompileInputs& compile_inputs, loom::CollectingSink& sink)
    {
        loom::GraphBuilder builder{ "ContentGpuTest.Reader", "ContentGpuTest.ReaderShaders" };
        builder.Import(loom::ImportDeclaration
        {
            .Key = k_ReaderInput,
            .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::R32Float, 1),
        });
        const auto read = [](loom::RecordBuilder& pass)
        {
            pass.Uses(k_ReaderInput, loom::ResourceAccess::Read, loom::ImageUse::Storage);
            pass.Record(Delegate<void(loom::RecordContext&)>::Create<&RecordNothing>());
        };
        builder.AddRecord(k_ReaderPass, loom::RunPolicy::OnTrigger, loom::QueueAffinity::Graphics, read);
        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, compile_inputs, sink);

        if (!compiled.has_value())
        {
            return nullptr;
        }

        const loom::RealizeInputs inputs
        {
            .Resources = resources,
            .Device = device,
            .FrameSlots = 2,
            .Timestamps = loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::Off,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
        };
        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), inputs);

        return realized.has_value() ? std::move(*realized) : nullptr;
    }

    // Scenario 17: a graph of the application waits for the timeline of a program, and the batch removes that program.
    int32_t CheckReader(ContentLoop& loop, cc::GpuBatch& batch, const cc::KindRegistry& registry, const rhi::Device& device,
                        ResourceContext& resources, const loom::CompileInputs& compile_inputs, loom::CollectingSink& sink)
    {
        const std::unique_ptr<loom::Graph> reader = MakeReader(resources, device, compile_inputs, sink);

        if (!reader)
        {
            return Fail("reader: its graph was refused");
        }

        batch.AddReader(*reader);
        cc::Executor& executor = loop.GetExecutor();
        executor.SetTransientBudget(cc::k_DefaultTransientBudgetBytes);
        int32_t failures = 0;
        const auto supply = [&reader, &resources](const cc::GpuArtifactFacts& facts)
        {
            reader->Supply(k_ReaderInput, resources.ReferenceResource(facts.Image), ImageUsageBits::ComputeShaderUAV,
                           facts.Ready);
        };
        const auto submit = [&reader]
        {
            const auto deadline = std::chrono::steady_clock::now() + k_FreeTimeout;
            const uint64_t before = reader->LastSubmit().Value;
            reader->Trigger(k_ReaderPass);

            while (reader->LastSubmit().Value == before && std::chrono::steady_clock::now() < deadline)
            {
                [[maybe_unused]] const loom::TickResult result = reader->Tick(k_DeltaTime);
                std::this_thread::yield();
            }

            return reader->LastSubmit().Value > before;
        };

        // First the submit of the reader is on the GPU when the program goes, and then it is still to come.
        for (const bool isSubmitted : { true, false })
        {
            constexpr uint32_t k_Length = 3;
            const float bias = isSubmitted ? 5.0f : 6.0f;
            std::optional<OpenLine> open = OpenLineGraph(loop, batch, registry, k_Length, bias);
            cc::Root root{ executor };

            if (!open.has_value() || ShowLine(loop, root, *open, k_Length, bias) != 0)
            {
                return failures + Fail("reader: the line did not show");
            }

            const cc::GpuArtifactId artifact = executor.Artifacts().Get(root.View().Outputs.front()).Gpu;
            const cc::GpuArtifactFacts facts = batch.FactsOf(artifact);
            supply(facts);
            QueueGate gate{ device };

            if (!facts.Ready.Submitted || !gate.IsClosed() || (isSubmitted && !submit()))
            {
                return failures + Fail("reader: the wait, the gate or the submit failed");
            }

            open.reset();
            PushOutPrograms(loop, batch, registry);

            if (batch.FactsOf(artifact).Ready.Submitted)
            {
                failures += Fail("reader: the program that made the image was not removed");
            }

            // Only a submit that is not finished holds the timeline.
            if ((batch.Counts().RetiringPrograms > 0) != isSubmitted)
            {
                failures += Fail(std::format("reader: {} programs are retiring while the GPU is blocked",
                                             batch.Counts().RetiringPrograms));
            }

            if (!isSubmitted)
            {
                supply(batch.FactsOf(artifact));
            }

            if (!gate.Open() || (!isSubmitted && !submit()))
            {
                return failures + Fail("reader: the gate or the second submit failed");
            }

            const auto deadline = std::chrono::steady_clock::now() + k_FreeTimeout;

            while (batch.Counts().RetiringPrograms > 0 && std::chrono::steady_clock::now() < deadline)
            {
                loop.Tick();
                std::this_thread::yield();
            }

            if (batch.Counts().RetiringPrograms > 0)
            {
                failures += Fail("reader: a removed program stayed after the reader had finished");
            }

            // the gate goes at the end of this round, and submits wait for it
            device.WaitDeviceIdle();
        }

        batch.RemoveReader(*reader);

        if (failures == 0)
        {
            std::cout << "reader: a removed program kept its timeline until the reader had finished\n";
        }

        return failures;
    }

    int32_t RunTest(HeadlessBoot& boot)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        loom::CollectingSink loomSink;
        int32_t failures = 0;

        const loom::CompileInputs compileInputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
        };

        {
            cc::GpuBatch batch{ resources, device, compileInputs, loomSink };
            cc::KindRegistry registry;

            const std::vector<cc::Diagnostic> gpuKinds = cc::gpufield::RegisterGpuFieldKinds(batch, registry);
            const std::vector<cc::Diagnostic> cpuKinds = cc::field::RegisterFieldKinds(registry);

            if (!gpuKinds.empty() || !cpuKinds.empty())
            {
                return Fail("the field kinds did not register");
            }

            if (!cc::RegisterGpuKind<UncheckedKind>(batch, registry).has_value() ||
                !cc::RegisterGpuKind<FixedSizeKind>(batch, registry).has_value() ||
                !cc::RegisterGpuKind<RefusableKind>(batch, registry).has_value())
            {
                return Fail("a test kind did not register");
            }

            registry.Freeze();

            if (registry.Gpu().Card.empty() || registry.Gpu().Driver.empty())
            {
                return Fail("the registry does not know the card and the driver");
            }

            std::cout << std::format("card {}, driver {}\n", registry.Gpu().Card, registry.Gpu().Driver);

            {
                ContentLoop loop{ resources, batch, registry };
                failures += CheckChain(loop, batch, registry);
                failures += CheckStructure(loop, batch, registry);
                failures += CheckResupply(loop, batch, registry);
                failures += CheckFreedImages(loop, batch, registry);
                failures += CheckBusyGpu(loop, batch, registry, device, resources);
                failures += CheckEqualNodes(loop, batch, registry);
                failures += CheckSharedRecipe(loop, batch, registry, device);
                failures += CheckRefusedImage(loop, batch, registry, resources);
                failures += CheckRefusedImageAfterGoodOne(loop, batch, registry, resources);
                failures += CheckHeldMemory(loop, batch, registry, device);
                failures += CheckLongScrub(loop, batch, registry);
                failures += CheckWireEdits(loop, batch, registry, device);
                failures += CheckRandomEdits(loop, batch, registry);
                failures += CheckReader(loop, batch, registry, device, resources, compileInputs, loomSink);
                failures += CheckRefusedShader(loop, batch, registry, resources, loomSink);
            }

        }

        if (loomSink.ErrorCount() != k_ExpectedLoomErrors)
        {
            PrintLoomDiagnostics(loomSink);
            ++failures;
        }

        return failures;
    }
}

int main(int argc, char* argv[])
{
#if defined(_MSC_VER)
    // a Debug assert prints to stderr and aborts: a dialog would block an unattended run
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _set_error_mode(_OUT_TO_STDERR);
#endif

    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
        .ApplicationName = "ContentGpuTest",
    };

    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, bootstrap::ShaderObjectNeeds(),
                           config))
    {
        return 1;
    }

    const int32_t failures = RunTest(boot);

    if (failures != 0)
    {
        std::cerr << std::format("ContentGpuTest: {} failure(s)\n", failures);

        return 1;
    }

    std::cout << "ContentGpuTest: the GPU field kinds match the CPU field kinds\n";

    return 0;
}
