#include "AliasLayout.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "DeviceCapability.hpp"
#include "DeviceConfig.hpp"
#include "DeviceRequirements.hpp"
#include "FramePlan.hpp"
#include "GpuTimers.hpp"
#include "DeviceStage.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "DestroyAndWait.hpp"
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
#include "ShaderBinaryCache.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.host.hpp"
#include "SpineNeeds.hpp"
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// Loom's first GPU proof (spec step 5). A two-pass graph, compiled from the device-free bundle, realized on a headless
// device, and ticked three times on two frame slots:
//  - HashFillCS writes Output, an imported buffer. The test creates it device-local, with a sentinel upload through the
//    transfer system, and supplies it: the first submit must wait for the upload (Completion(), CC-R2).
//  - HashAgainCS reads Output and writes Output2, a graph-declared buffer. That is a read after a write at the level
//    boundary. From the second frame on, HashFillCS's new write of Output must also wait for the last frame's read and
//    write: the frame-start batch.
// Both outputs are then copied out through ResourceContext, behind the graph's timeline, and every word is compared
// with the CPU, for both values of the HASH_TWICE axis. Synchronization validation is on (ValidationLayers::Full), so
// a missing barrier or wait prints a SYNC-HAZARD message, and the run counts as failed.

namespace
{
    // --sole-queue: every graph runs on the first compute queue (RealizeInputs::SoleQueue). Set once, in main.
    rhi::QueueHandle g_SoleQueue{};

    namespace host = loom_compute_test_shaders;
    using FillParams = host::LoomHashFill::HashFillCS::Params<host::CookProfile::Spirv>;
    using AgainParams = host::LoomHashFill::HashAgainCS::Params<host::CookProfile::Spirv>;

    // not a multiple of the workgroup size, so the bounds check in the shader is exercised too
    constexpr uint32_t k_ElementCount = 4099u;
    constexpr size_t k_Bytes = sizeof(uint32_t) * k_ElementCount;
    constexpr uint32_t k_Seed = 0x9E3779B9u;
    constexpr uint32_t k_Sentinel = 0xDEADBEEFu;
    constexpr int32_t k_FrameSlots = 2;
    constexpr int32_t k_Ticks = 3;
    constexpr uint64_t k_TimeoutNs = 5'000'000'000ull;

    constexpr loom::ResourceKey<loom::Buffer> k_Output{ "LoomCompute.Output" };
    constexpr loom::ResourceKey<loom::Buffer> k_Output2{ "LoomCompute.Output2" };
    constexpr loom::PassKey k_Fill{ "LoomCompute.Fill" };
    constexpr loom::PassKey k_Again{ "LoomCompute.Again" };
    constexpr loom::ParamsKey<FillParams> k_FillParams{ "LoomCompute.FillParams" };
    constexpr loom::ParamsKey<AgainParams> k_AgainParams{ "LoomCompute.AgainParams" };

    // the positions in k_Bundles
    constexpr size_t k_SpirvBundle = 0u;
    constexpr size_t k_AddressBundle = 1u;

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = LOOM_COMPUTE_TEST_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
        // RunAddresses only: the same cook, with each buffer behind a device address
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = LOOM_COMPUTE_TEST_MANIFEST,
            .Profile = "spirv-modern-mutable",
        },
    };

    // PCG hash, from Jarzynski and Olano, "Hash Functions for GPU Rendering" (JCGT, 2020)
    uint32_t PcgHash(uint32_t value) noexcept
    {
        const uint32_t state = value * 747796405u + 2891336453u;
        const uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
        return (word >> 22u) ^ word;
    }

    uint32_t ExpectedOutput(uint32_t index, bool hash_twice) noexcept
    {
        const uint32_t hashed = PcgHash(index ^ k_Seed);
        return hash_twice ? PcgHash(hashed) : hashed;
    }

    uint32_t ExpectedOutput2(uint32_t index, bool hash_twice) noexcept
    {
        return PcgHash(ExpectedOutput(index, hash_twice));
    }

    void BuildGraph(loom::GraphBuilder& graph, bool hash_twice)
    {
        graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(hash_twice));
        graph.Import(loom::BufferImportDeclaration{ .Key = k_Output, .ByteSize = static_cast<int64_t>(k_Bytes) });
        graph.Declare(loom::BufferDeclaration
        {
            .Key = k_Output2,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(static_cast<int64_t>(k_Bytes)),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        });

        const auto fill = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.Bind("Output", k_Output, loom::AccessModifier::WriteOnly);
            pass.Params(k_FillParams);
            pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
        };

        const auto again = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashAgainCS");
            pass.Bind("Hashed", k_Output);
            pass.Bind("Output2", k_Output2, loom::AccessModifier::WriteOnly);
            pass.Params(k_AgainParams);
            pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
        };

        graph.AddDispatch(k_Fill, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, fill);
        graph.AddDispatch(k_Again, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, again);
    }

    void PrintDiagnostics(const loom::CollectingSink& sink, std::string_view variant_name)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("[{}] {} {}: {} (pass '{}', resource '{}')\n", variant_name,
                                     loom::ToString(diagnostic.Code), loom::ToString(diagnostic.Severity),
                                     loom::SummaryOf(diagnostic.Code), diagnostic.Pass.Name, diagnostic.Resource.Name);
        }
    }

    // The imported Output: device-local, filled with the sentinel through the transfer system. The LM701 check asks
    // for fewer bytes than the import promises.
    rhi::ResourceFuture<GraphicsResource> CreateOutput(ResourceContext& resources, uint64_t byte_count)
    {
        const std::vector<uint32_t> sentinel(byte_count / sizeof(uint32_t), k_Sentinel);
        const RhiBufferResourceData initial{ std::as_bytes(std::span{ sentinel }), 0u };

        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
        info.Size = byte_count;
        info.Name = "LoomCompute.Output";
        return resources.CreateBuffer(info, std::span{ &initial, 1u });
    }

    // Ticks until k_Ticks frames are submitted. Tick never blocks, so the loop waits outside it: for a frame slot, or
    // for the resources to exist. Returns false on a failed Tick or a timeout, and, with `whole_frames`, on a
    // submitted Tick that skipped a pass.
    bool TickFrames(loom::Graph& graph, ResourceContext& resources, std::string_view variant_name, bool whole_frames)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);
        int32_t submitted = 0;

        // the shader objects are made on Loom's compile thread: no Tick until every pipeline and row exists
        while (!graph.Ready() && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
        }

        while (submitted < k_Ticks && std::chrono::steady_clock::now() < deadline)
        {
            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });

            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

            switch (result.Status)
            {
            case loom::TickStatus::Submitted:
                if (whole_frames && result.Skipped != 0)
                {
                    std::cerr << std::format("[{}] a submitted Tick skipped {} pass(es):\n{}", variant_name,
                                             result.Skipped, graph.ExplainLastTick());
                    return false;
                }

                ++submitted;
                break;
            case loom::TickStatus::NoFrameSlot:
                if (!graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
                {
                    std::cerr << std::format("[{}] the frame slot did not come free\n", variant_name);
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
                std::cerr << std::format("[{}] Tick failed\n", variant_name);
                return false;
            }
        }

        return submitted == k_Ticks;
    }

    // Copies `source` out behind the graph's last submit, and counts the words that differ from `expected`.
    int32_t CheckBuffer(ResourceContext& resources, const loom::Graph& graph, GraphicsResource source,
                        std::string_view name, std::string_view variant_name, uint32_t (*expected)(uint32_t, bool), bool hash_twice)
    {
        BufferCreateInfo readbackInfo{};
        readbackInfo.Domain = ResourceDomain::GPUToCPU;
        readbackInfo.Usage = BufferUsageBits::TransferDestination;
        readbackInfo.Size = k_Bytes;
        rhi::ResourceFuture<GraphicsResource> readbackReply = resources.CreateBuffer(readbackInfo, {});

        if (resources.Wait(readbackReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << std::format("[{}] the {} readback buffer was not created\n", variant_name, name);
            return 1;
        }

        const GraphicsResource readback = readbackReply.Get();
        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        rhi::OperationFuture copyReply = resources.CopyBufferContents(source, readback, std::span{ &afterGraph, 1u });
        rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(readback, k_Bytes, 0u);

        if (resources.Wait(copyReply, k_TimeoutNs) != rhi::FutureState::Complete ||
            resources.Wait(mapReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << std::format("[{}] the {} copy or map failed\n", variant_name, name);
            return 1;
        }

        const std::span<const uint32_t> words{ static_cast<const uint32_t*>(mapReply.Get()), k_ElementCount };
        int32_t mismatches = 0;

        for (uint32_t index = 0u; index < k_ElementCount; ++index)
        {
            const uint32_t want = expected(index, hash_twice);

            if (words[index] != want)
            {
                if (mismatches < 8)
                {
                    std::cerr << std::format("[{}] {} word {}: expected 0x{:08X}, got 0x{:08X}\n", variant_name, name,
                                             index, want, words[index]);
                }

                ++mismatches;
            }
        }

        rhi::OperationFuture unmapReply = resources.UnmapBuffer(readback, k_Bytes, 0u);
        [[maybe_unused]] const rhi::FutureState unmapped = resources.Wait(unmapReply, k_TimeoutNs);

        if (!DestroyAndWait(resources, readback, k_TimeoutNs))
        {
            return 1;
        }

        if (mismatches != 0)
        {
            std::cerr << std::format("[{}] {}: {} of {} words differ from the CPU\n", variant_name, name, mismatches, k_ElementCount);
            return 1;
        }

        std::cout << std::format("[{}] {}: {} words match the CPU\n", variant_name, name, k_ElementCount);
        return 0;
    }

    void PrintTimings(const loom::Graph& graph, std::string_view variant_name)
    {
        const std::optional<rhi::GpuTimingBlock> timings = graph.LatestTimings();

        if (!timings.has_value())
        {
            return;
        }

        for (const rhi::GpuTiming& timing : timings->Timings)
        {
            std::cout << std::format("[{}] pass time: {:.1f} us\n", variant_name, timing.Nanoseconds / 1000.0);
        }
    }

    // Compiles a graph against one bundle and realizes it. Returns null, and prints why, when either step fails.
    std::unique_ptr<loom::Graph> CompileWithBundle(HeadlessBoot& boot, const rhi::ShaderBundle& bundle,
                                                   loom::CollectingSink& sink,
                                                   const loom::GraphBuilder& builder, loom::MemoryAliasing aliasing,
                                                   const loom::LoomDebugModes& debug, rhi::ShaderBinaryCache* cache,
                                                   std::string_view variant_name)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();

        const loom::CompileInputs inputs
        {
            .Bundle = bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, inputs, sink);

        if (!compiled.has_value())
        {
            std::cerr << std::format("[{}] Compile failed\n", variant_name);
            PrintDiagnostics(sink, variant_name);
            return nullptr;
        }

        const loom::RealizeInputs realizeInputs
        {
            .Resources = resources,
            .Device = device,
            .FrameSlots = k_FrameSlots,
            .Timestamps = loom::PassTimestamps::On,
            .Aliasing = aliasing,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
            .Debug = debug,
            .SoleQueue = g_SoleQueue,
            .ShaderCache = cache,
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            std::cerr << std::format("[{}] Realize refused the graph: {}\n", variant_name, loom::ToString(realized.error()));
            return nullptr;
        }

        return std::move(*realized);
    }

    // CompileWithBundle on the spirv profile, which every scenario but RunAddresses uses
    std::unique_ptr<loom::Graph> CompileAndRealize(HeadlessBoot& boot, loom::CollectingSink& sink,
                                                   const loom::GraphBuilder& builder, loom::MemoryAliasing aliasing,
                                                   const loom::LoomDebugModes& debug, rhi::ShaderBinaryCache* cache,
                                                   std::string_view variant_name)
    {
        const rhi::ShaderBundle& bundle = boot.Content.Bundles()[k_SpirvBundle].Bundle;
        return CompileWithBundle(boot, bundle, sink, builder, aliasing, debug, cache, variant_name);
    }

    // The hash graph, with aliasing on: it has no alias candidate, so nothing is placed
    std::unique_ptr<loom::Graph> BuildAndRealize(HeadlessBoot& boot, loom::CollectingSink& sink, bool hash_twice,
                                                 rhi::ShaderBinaryCache* cache, std::string_view variant_name)
    {
        loom::GraphBuilder builder{ "LoomCompute.Graph", "LoomCompute.Shaders" };
        BuildGraph(builder, hash_twice);
        return CompileAndRealize(boot, sink, builder, loom::MemoryAliasing::On, loom::LoomDebugModes{}, cache, variant_name);
    }

    int32_t RunVariant(HeadlessBoot& boot, bool hash_twice, rhi::ShaderBinaryCache* cache, std::string_view prefix)
    {
        const std::string variantName = std::format("{}HASH_TWICE={}", prefix, hash_twice);
        ResourceContext& resources = boot.Gpu.Resources();
        loom::CollectingSink sink;
        std::unique_ptr<loom::Graph> graph = BuildAndRealize(boot, sink, hash_twice, cache, variantName);

        if (!graph)
        {
            return 1;
        }

        graph->Supply(k_Output, CreateOutput(resources, k_Bytes));
        graph->Set(k_FillParams, FillParams{ .seed = k_Seed, .count = k_ElementCount });
        graph->Set(k_AgainParams, AgainParams{ .count = k_ElementCount });

        int32_t failures = TickFrames(*graph, resources, variantName, false) ? 0 : 1;
        const GraphicsResource output = graph->BufferOf(k_Output);
        const GraphicsResource output2 = graph->BufferOf(k_Output2);

        if (failures == 0)
        {
            failures += CheckBuffer(resources, *graph, output, "Output", variantName, &ExpectedOutput, hash_twice);
            failures += CheckBuffer(resources, *graph, output2, "Output2", variantName, &ExpectedOutput2, hash_twice);
            PrintTimings(*graph, variantName);
        }

        // the graph waits for its own work, and frees Output2; the test owns Output, so it frees it after the graph
        graph.reset();

        if (output)
        {
            rhi::OperationFuture destroyReply = resources.DestroyResource(output);
            [[maybe_unused]] const rhi::FutureState destroyed = resources.Wait(destroyReply, k_TimeoutNs);
        }

        if (sink.ErrorCount() != 0)
        {
            PrintDiagnostics(sink, variantName);
            ++failures;
        }

        return failures;
    }

    // LM701: a supplied Output four bytes short of the import's promise. Tick must report LM701 once, with the
    // promised and the actual size, and never submit: Fill writes Output, and the pass after it reads Output.
    int32_t RunShortImport(HeadlessBoot& boot)
    {
        constexpr std::string_view k_Name = "SHORT_IMPORT";
        constexpr uint64_t k_ShortBytes = k_Bytes - sizeof(uint32_t);
        ResourceContext& resources = boot.Gpu.Resources();
        loom::CollectingSink sink;
        std::unique_ptr<loom::Graph> graph = BuildAndRealize(boot, sink, true, nullptr, k_Name);

        if (!graph)
        {
            return 1;
        }

        graph->Supply(k_Output, CreateOutput(resources, k_ShortBytes));
        graph->Set(k_FillParams, FillParams{ .seed = k_Seed, .count = k_ElementCount });
        graph->Set(k_AgainParams, AgainParams{ .count = k_ElementCount });

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);
        int32_t failures = 0;

        // Tick until the import is checked, then k_Ticks more, to prove the report comes once
        int32_t ticksAfterReport = 0;

        while (ticksAfterReport < k_Ticks && std::chrono::steady_clock::now() < deadline)
        {
            const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
            resources.Tick(std::span{ &pending, 1u });

            const loom::TickResult result = graph->Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

            if (result.Status == loom::TickStatus::Submitted)
            {
                std::cerr << std::format("[{}] a Tick submitted work against the short import\n", k_Name);
                ++failures;
                break;
            }

            if (sink.ErrorCount() != 0)
            {
                ++ticksAfterReport;
            }

            std::this_thread::yield();
        }

        const GraphicsResource output = graph->BufferOf(k_Output);
        graph.reset();

        if (output)
        {
            rhi::OperationFuture destroyReply = resources.DestroyResource(output);
            [[maybe_unused]] const rhi::FutureState destroyed = resources.Wait(destroyReply, k_TimeoutNs);
        }

        const auto& diagnostics = sink.Diagnostics();
        const bool one = diagnostics.size() == 1u && diagnostics.front().Code == loom::DiagnosticCode::LM701;

        if (!one)
        {
            std::cerr << std::format("[{}] expected exactly one LM701, got {} diagnostic(s)\n", k_Name, diagnostics.size());
            PrintDiagnostics(sink, k_Name);
            return failures + 1;
        }

        const loom::Diagnostic& lm701 = diagnostics.front();
        const bool sizes = lm701.Expected.Integer == static_cast<int64_t>(k_Bytes) &&
                           lm701.Actual.Integer == static_cast<int64_t>(k_ShortBytes);

        if (!sizes)
        {
            std::cerr << std::format("[{}] LM701 sizes: expected {} and {}, got {} and {}\n", k_Name, k_Bytes, k_ShortBytes,
                                     lm701.Expected.Integer, lm701.Actual.Integer);
            return failures + 1;
        }

        std::cout << std::format("[{}] LM701 reported once: promised {} bytes, supplied {}\n", k_Name, k_Bytes, k_ShortBytes);
        return failures;
    }

    // Aliasing on a real device. A sequence of four passes: FillA writes ScratchA, AgainA reads it into ResultA, FillB
    // writes ScratchB, AgainB reads it into ResultB. ScratchA lives in levels 0-1 and ScratchB in 2-3, so with aliasing
    // on they share one heap at offset 0, and FillB overwrites what AgainA read. Each result must still match the CPU
    // on every frame: the takeover barrier must order FillB after AgainA, and next frame FillA after AgainB.
    constexpr loom::ResourceKey<loom::Buffer> k_ScratchA{ "LoomAlias.ScratchA" };
    constexpr loom::ResourceKey<loom::Buffer> k_ScratchB{ "LoomAlias.ScratchB" };
    constexpr loom::ResourceKey<loom::Buffer> k_ResultA{ "LoomAlias.ResultA" };
    constexpr loom::ResourceKey<loom::Buffer> k_ResultB{ "LoomAlias.ResultB" };
    constexpr loom::SequenceKey k_AliasSteps{ "LoomAlias.Steps" };
    constexpr loom::PassKey k_FillA{ "LoomAlias.FillA" };
    constexpr loom::PassKey k_AgainA{ "LoomAlias.AgainA" };
    constexpr loom::PassKey k_FillB{ "LoomAlias.FillB" };
    constexpr loom::PassKey k_AgainB{ "LoomAlias.AgainB" };
    constexpr loom::ParamsKey<FillParams> k_FillAParams{ "LoomAlias.FillAParams" };
    constexpr loom::ParamsKey<FillParams> k_FillBParams{ "LoomAlias.FillBParams" };
    constexpr loom::ParamsKey<AgainParams> k_AgainAParams{ "LoomAlias.AgainAParams" };
    constexpr loom::ParamsKey<AgainParams> k_AgainBParams{ "LoomAlias.AgainBParams" };
    constexpr uint32_t k_SeedA = 0x12345678u;
    constexpr uint32_t k_SeedB = 0x0BADF00Du;

    // CheckBuffer's form: the flag picks the seed (false: A, true: B)
    uint32_t ExpectedResult(uint32_t index, bool second) noexcept
    {
        return PcgHash(PcgHash(index ^ (second ? k_SeedB : k_SeedA)));
    }

    // The poisoned run's FillB writes only the first half of ScratchB, so AgainB reads the poison in the second half
    constexpr uint32_t k_HalfCount = k_ElementCount / 2u;

    uint32_t ExpectedPoisonedB(uint32_t index, bool) noexcept
    {
        return index < k_HalfCount ? ExpectedResult(index, true) : PcgHash(loom::k_AliasPoisonWord);
    }

    loom::BufferDeclaration AliasBuffer(loom::ResourceKey<loom::Buffer> key, loom::CpuAccess cpu)
    {
        return loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(static_cast<int64_t>(k_Bytes)),
            .Cpu = cpu,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        };
    }

    void AddFill(loom::SequenceBuilder& sequence, loom::PassKey pass_key, loom::ResourceKey<loom::Buffer> scratch,
                 loom::ParamsKey<FillParams> params)
    {
        const auto fill = [scratch, params](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.Bind("Output", scratch, loom::AccessModifier::WriteOnly);
            pass.Params(params);
            pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
        };

        sequence.AddDispatch(pass_key, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, fill);
    }

    void AddAgain(loom::SequenceBuilder& sequence, loom::PassKey pass_key, loom::ResourceKey<loom::Buffer> scratch,
                  loom::ResourceKey<loom::Buffer> result, loom::ParamsKey<AgainParams> params)
    {
        const auto again = [scratch, result, params](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashAgainCS");
            pass.Bind("Hashed", scratch);
            pass.Bind("Output2", result, loom::AccessModifier::WriteOnly);
            pass.Params(params);
            pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
        };

        sequence.AddDispatch(pass_key, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, again);
    }

    void BuildAliasGraph(loom::GraphBuilder& graph)
    {
        graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
        graph.Declare(AliasBuffer(k_ScratchA, loom::CpuAccess::None));
        graph.Declare(AliasBuffer(k_ScratchB, loom::CpuAccess::None));
        graph.Declare(AliasBuffer(k_ResultA, loom::CpuAccess::Readback));
        graph.Declare(AliasBuffer(k_ResultB, loom::CpuAccess::Readback));

        const auto steps = [](loom::SequenceBuilder& sequence)
        {
            AddFill(sequence, k_FillA, k_ScratchA, k_FillAParams);
            AddAgain(sequence, k_AgainA, k_ScratchA, k_ResultA, k_AgainAParams);
            AddFill(sequence, k_FillB, k_ScratchB, k_FillBParams);
            AddAgain(sequence, k_AgainB, k_ScratchB, k_ResultB, k_AgainBParams);
        };

        graph.AddSequence(k_AliasSteps, steps);
    }

    // With aliasing on, the two scratch buffers must be in one heap at one offset; with it off, in none
    int32_t CheckPlacement(const loom::Graph& graph, bool aliased, std::string_view variant_name)
    {
        const loom::AliasLayout& layout = graph.Aliases();
        const int32_t scratchA = graph.Compiled().ResourceIndexOf(k_ScratchA.ToRef());
        const int32_t scratchB = graph.Compiled().ResourceIndexOf(k_ScratchB.ToRef());

        if (!aliased)
        {
            if (!layout.Heaps.empty())
            {
                std::cerr << std::format("[{}] aliasing is off, but the graph made {} heap(s)\n", variant_name, layout.Heaps.size());
                return 1;
            }

            return 0;
        }

        const bool shared = layout.Heaps.size() == 1u && layout.IsPlaced(scratchA) && layout.IsPlaced(scratchB) &&
                            layout.Placements[scratchA].Offset == layout.Placements[scratchB].Offset;

        if (!shared)
        {
            std::cerr << std::format("[{}] the scratch buffers do not share one heap offset:\n{}", variant_name,
                                     graph.ExplainAliasing());
            return 1;
        }

        std::cout << std::format("[{}] {}", variant_name, graph.ExplainAliasing());
        return 0;
    }

    // OnPoisoned: FillB writes half of ScratchB. The other half must hold the poison, not what FillA left there, on
    // every frame: that proves the fill runs at the takeover, after AgainA and before AgainB.
    int32_t RunAliasing(HeadlessBoot& boot, loom::MemoryAliasing aliasing)
    {
        const bool poisoned = aliasing == loom::MemoryAliasing::OnPoisoned;
        const bool aliased = aliasing == loom::MemoryAliasing::On || poisoned;
        const std::string variantName = poisoned ? "ALIASING=OnPoisoned" : (aliased ? "ALIASING=On" : "ALIASING=Off");
        ResourceContext& resources = boot.Gpu.Resources();
        loom::CollectingSink sink;

        loom::GraphBuilder builder{ "LoomAlias.Graph", "LoomCompute.Shaders" };
        BuildAliasGraph(builder);
        std::unique_ptr<loom::Graph> graph = CompileAndRealize(boot, sink, builder, aliasing, loom::LoomDebugModes{}, nullptr, variantName);

        if (!graph)
        {
            return 1;
        }

        graph->Set(k_FillAParams, FillParams{ .seed = k_SeedA, .count = k_ElementCount });
        graph->Set(k_FillBParams, FillParams{ .seed = k_SeedB, .count = poisoned ? k_HalfCount : k_ElementCount });
        graph->Set(k_AgainAParams, AgainParams{ .count = k_ElementCount });
        graph->Set(k_AgainBParams, AgainParams{ .count = k_ElementCount });

        int32_t failures = CheckPlacement(*graph, aliased, variantName);

        // the placed rows are made after their heaps: a Tick before then would skip the passes that use them
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (!graph->Ready() && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
        }

        if (!graph->Ready())
        {
            std::cerr << std::format("[{}] the resources did not come to exist\n", variantName);
            ++failures;
        }

        failures += TickFrames(*graph, resources, variantName, true) ? 0 : 1;

        if (failures == 0)
        {
            failures += CheckBuffer(resources, *graph, graph->BufferOf(k_ResultA), "ResultA", variantName, &ExpectedResult, false);
            failures += CheckBuffer(resources, *graph, graph->BufferOf(k_ResultB), "ResultB", variantName,
                                    poisoned ? &ExpectedPoisonedB : &ExpectedResult, true);
        }

        graph.reset();

        if (sink.ErrorCount() != 0)
        {
            PrintDiagnostics(sink, variantName);
            ++failures;
        }

        return failures;
    }

    // The debug poison word through HashAgainCS, for the half of ScratchB that FillB no longer writes
    uint32_t ExpectedDebugPoisonB(uint32_t index, bool) noexcept
    {
        return index < k_HalfCount ? ExpectedResult(index, true) : PcgHash(loom::k_DebugPoisonWord);
    }

    // LoomDebugModes on the alias graph, with aliasing off. Three frames with FillB over all of ScratchB, then three
    // with FillB over half. The other half must hold the poison again: ScratchB is a Frame buffer that nothing
    // persists, so the poison fill runs at the start of every frame, not only when the buffer is made. Full barriers
    // (on the middle two passes only) and the host fence must run with no validation message. A build without
    // LOOM_DEBUG_MODES_ENABLED must refuse the modes instead.
    int32_t RunDebugModes(HeadlessBoot& boot)
    {
        constexpr std::string_view k_Name = "DEBUG_MODES";
        ResourceContext& resources = boot.Gpu.Resources();
        loom::CollectingSink sink;

        loom::GraphBuilder builder{ "LoomAlias.Graph", "LoomCompute.Shaders" };
        BuildAliasGraph(builder);

        const loom::LoomDebugModes debug
        {
            .FullBarriers = true,
            .HostFence = true,
            .Poison = true,
            .PoisonImports = false,
            .PoisonWord = loom::k_DebugPoisonWord,
        };

        std::unique_ptr<loom::Graph> graph = CompileAndRealize(boot, sink, builder, loom::MemoryAliasing::Off, debug, nullptr, k_Name);

        if (LOOM_DEBUG_MODES_ENABLED == 0)
        {
            if (graph)
            {
                std::cerr << std::format("[{}] a build without debug modes realized a graph that asks for them\n", k_Name);
                return 1;
            }

            std::cout << std::format("[{}] this build has no debug modes, and Realize refused them\n", k_Name);
            return 0;
        }

        if (!graph)
        {
            return 1;
        }

        graph->SetDebugBarriers(1, 2);
        graph->Set(k_FillAParams, FillParams{ .seed = k_SeedA, .count = k_ElementCount });
        graph->Set(k_FillBParams, FillParams{ .seed = k_SeedB, .count = k_ElementCount });
        graph->Set(k_AgainAParams, AgainParams{ .count = k_ElementCount });
        graph->Set(k_AgainBParams, AgainParams{ .count = k_ElementCount });

        int32_t failures = TickFrames(*graph, resources, k_Name, true) ? 0 : 1;
        graph->Set(k_FillBParams, FillParams{ .seed = k_SeedB, .count = k_HalfCount });
        failures += TickFrames(*graph, resources, k_Name, true) ? 0 : 1;

        if (failures == 0)
        {
            failures += CheckBuffer(resources, *graph, graph->BufferOf(k_ResultA), "ResultA", k_Name, &ExpectedResult, false);
            failures += CheckBuffer(resources, *graph, graph->BufferOf(k_ResultB), "ResultB", k_Name, &ExpectedDebugPoisonB, true);
        }

        graph.reset();

        if (sink.ErrorCount() != 0)
        {
            PrintDiagnostics(sink, k_Name);
            ++failures;
        }

        return failures;
    }

    // RunIf on a real device. WriteGate hashes one word into Gate, so word 0 is non-zero, written by the GPU in the
    // frame. Taken runs when it is non-zero and writes TakenOutput; Skipped runs when it is zero and must leave
    // SkippedOutput as the sentinel upload left it. Synchronization validation checks the barrier between the write
    // of Gate and the conditional rendering read.
    constexpr loom::ResourceKey<loom::Buffer> k_Gate{ "LoomPredicate.Gate" };
    constexpr loom::ResourceKey<loom::Buffer> k_TakenOutput{ "LoomPredicate.TakenOutput" };
    constexpr loom::ResourceKey<loom::Buffer> k_SkippedOutput{ "LoomPredicate.SkippedOutput" };
    constexpr loom::PassKey k_WriteGate{ "LoomPredicate.WriteGate" };
    constexpr loom::PassKey k_Taken{ "LoomPredicate.Taken" };
    constexpr loom::PassKey k_Skipped{ "LoomPredicate.Skipped" };
    constexpr int64_t k_GateBytes = 64;

    uint32_t ExpectedSentinel(uint32_t, bool) noexcept
    {
        return k_Sentinel;
    }

    void AddPredicatedFill(loom::GraphBuilder& graph, loom::PassKey pass_key, loom::ResourceKey<loom::Buffer> output,
                           loom::PredicateSense sense)
    {
        const auto fill = [output, sense](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.Bind("Output", output, loom::AccessModifier::WriteOnly);
            pass.StaticParams(FillParams{ .seed = k_Seed, .count = k_ElementCount });
            pass.RunIf(k_Gate, 0, sense);
            pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
        };

        graph.AddDispatch(pass_key, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, fill);
    }

    void BuildPredicateGraph(loom::GraphBuilder& graph)
    {
        graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
        graph.Declare(loom::BufferDeclaration
        {
            .Key = k_Gate,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(k_GateBytes),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        });
        graph.Import(loom::BufferImportDeclaration{ .Key = k_TakenOutput, .ByteSize = static_cast<int64_t>(k_Bytes) });
        graph.Import(loom::BufferImportDeclaration{ .Key = k_SkippedOutput, .ByteSize = static_cast<int64_t>(k_Bytes) });

        const auto writeGate = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.Bind("Output", k_Gate, loom::AccessModifier::WriteOnly);
            pass.StaticParams(FillParams{ .seed = k_Seed, .count = 1u });
            pass.DispatchThreads(1, 1, 1);
        };

        graph.AddDispatch(k_WriteGate, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, writeGate);
        AddPredicatedFill(graph, k_Taken, k_TakenOutput, loom::PredicateSense::NonZero);
        AddPredicatedFill(graph, k_Skipped, k_SkippedOutput, loom::PredicateSense::Zero);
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

    int32_t RunPredicated(HeadlessBoot& boot)
    {
        constexpr std::string_view k_Name = "RUN_IF";
        ResourceContext& resources = boot.Gpu.Resources();
        loom::CollectingSink sink;

        loom::GraphBuilder builder{ "LoomPredicate.Graph", "LoomCompute.Shaders" };
        BuildPredicateGraph(builder);
        std::unique_ptr<loom::Graph> graph = CompileAndRealize(boot, sink, builder, loom::MemoryAliasing::On,
                                                               loom::LoomDebugModes{}, nullptr, k_Name);

        if (!graph)
        {
            return 1;
        }

        graph->Supply(k_TakenOutput, CreateOutput(resources, k_Bytes));
        graph->Supply(k_SkippedOutput, CreateOutput(resources, k_Bytes));

        int32_t failures = TickFrames(*graph, resources, k_Name, true) ? 0 : 1;
        const GraphicsResource taken = graph->BufferOf(k_TakenOutput);
        const GraphicsResource skipped = graph->BufferOf(k_SkippedOutput);

        if (failures == 0)
        {
            failures += CheckBuffer(resources, *graph, taken, "TakenOutput", k_Name, &ExpectedOutput, false);
            failures += CheckBuffer(resources, *graph, skipped, "SkippedOutput", k_Name, &ExpectedSentinel, false);
            PrintTimings(*graph, k_Name);
        }

        graph.reset();
        DestroyImport(resources, taken);
        DestroyImport(resources, skipped);

        if (sink.ErrorCount() != 0)
        {
            PrintDiagnostics(sink, k_Name);
            ++failures;
        }

        return failures;
    }

    // ParameterBlock: BlockHashCS reads its seed, count, source and result from one block. A sequence prefix and
    // BindByName bind all three slots: "gHash" (the block's ordinary data), "gHash.Source" (SameAs:Output) and "gHash.Result"
    // (Access:WriteOnly), so names and tags must reach the fields nested in the block
    using BlockData = host::LoomBlock::BlockHashCS::gHashType<host::CookProfile::Spirv>;
    constexpr uint32_t k_BlockSeed = 0x2545F491u;
    constexpr loom::SequenceKey k_BlockSteps{ "LoomBlock.Steps" };
    constexpr loom::ResourceKey<loom::Buffer> k_BlockOutput{ "LoomBlock.Output" };
    constexpr loom::ResourceKey<loom::Buffer> k_BlockResult{ "LoomBlock.gHash.Result" };
    constexpr loom::ResourceKey<loom::Buffer> k_BlockData{ "LoomBlock.gHash" };
    constexpr loom::PassKey k_BlockFill{ "LoomBlock.Fill" };
    constexpr loom::PassKey k_BlockHash{ "LoomBlock.Hash" };

    uint32_t ExpectedBlockResult(uint32_t index, bool) noexcept
    {
        return PcgHash(ExpectedOutput(index, false) ^ k_BlockSeed);
    }

    rhi::ResourceFuture<GraphicsResource> CreateBlockData(ResourceContext& resources)
    {
        const BlockData data{ .Seed = k_BlockSeed, .Count = k_ElementCount };
        const RhiBufferResourceData initial{ std::as_bytes(std::span{ &data, 1u }), 0u };

        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = BufferUsageBits::ComputeShaderUBO;
        info.Size = sizeof(BlockData);
        info.Name = "LoomBlock.gHash";
        return resources.CreateBuffer(info, std::span{ &initial, 1u });
    }

    void BuildBlockGraph(loom::GraphBuilder& graph)
    {
        graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
        graph.Declare(AliasBuffer(k_BlockOutput, loom::CpuAccess::None));
        graph.Declare(AliasBuffer(k_BlockResult, loom::CpuAccess::Readback));
        graph.Import(loom::BufferImportDeclaration{ .Key = k_BlockData, .ByteSize = static_cast<int64_t>(sizeof(BlockData)) });

        const auto fill = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.Bind("Output", k_BlockOutput, loom::AccessModifier::WriteOnly);
            pass.StaticParams(FillParams{ .seed = k_Seed, .count = k_ElementCount });
            pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
        };

        const auto hash = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomBlock", "BlockHashCS");
            pass.BindByName(host::LoomBlock::BlockHashCS::Bindings);
            pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
        };

        const auto steps = [&fill, &hash](loom::SequenceBuilder& sequence)
        {
            sequence.SetBindPrefix("LoomBlock.");
            sequence.AddDispatch(k_BlockFill, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, fill);
            sequence.AddDispatch(k_BlockHash, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, hash);
        };

        graph.AddSequence(k_BlockSteps, steps);
    }

    int32_t RunParameterBlock(HeadlessBoot& boot)
    {
        constexpr std::string_view k_Name = "PARAMETER_BLOCK";
        ResourceContext& resources = boot.Gpu.Resources();
        loom::CollectingSink sink;

        loom::GraphBuilder builder{ "LoomBlock.Graph", "LoomCompute.Shaders" };
        BuildBlockGraph(builder);
        std::unique_ptr<loom::Graph> graph = CompileAndRealize(boot, sink, builder, loom::MemoryAliasing::On,
                                                               loom::LoomDebugModes{}, nullptr, k_Name);

        if (!graph)
        {
            return 1;
        }

        graph->Supply(k_BlockData, CreateBlockData(resources));

        int32_t failures = TickFrames(*graph, resources, k_Name, true) ? 0 : 1;
        const GraphicsResource data = graph->BufferOf(k_BlockData);

        if (failures == 0)
        {
            failures += CheckBuffer(resources, *graph, graph->BufferOf(k_BlockResult), "Result", k_Name,
                                    &ExpectedBlockResult, false);
        }

        graph.reset();
        DestroyImport(resources, data);

        if (sink.ErrorCount() != 0)
        {
            PrintDiagnostics(sink, k_Name);
            ++failures;
        }

        return failures;
    }

    // The shader binary cache: the HASH_TWICE graph realized twice on one folder, each time with a new cache object, as
    // two runs of a program would. The first run misses and writes every program; the second makes every program from
    // the cache. Both runs must match the CPU
    int32_t RunShaderCache(HeadlessBoot& boot)
    {
        constexpr std::string_view k_Name = "SHADER_CACHE";
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        std::random_device seed;
        const std::filesystem::path folder = std::filesystem::temp_directory_path() /
                                             std::format("dd_loom_shader_cache_{:08x}{:08x}", seed(), seed());
        int32_t failures = 0;
        rhi::ShaderBinaryCacheCounts first{};
        rhi::ShaderBinaryCacheCounts second{};

        // RunVariant destroys its graph before it returns, so each cache has no user when it is read
        {
            rhi::ShaderBinaryCache cache(device, folder);
            failures += RunVariant(boot, true, &cache, "SHADER_CACHE cold ");
            first = cache.Counts();
        }

        {
            rhi::ShaderBinaryCache cache(device, folder);
            failures += RunVariant(boot, true, &cache, "SHADER_CACHE warm ");
            second = cache.Counts();
        }

        std::error_code ignored;
        std::filesystem::remove_all(folder, ignored);

        const bool coldMissed = first.Hits == 0u && first.Misses > 0u && first.Writes == first.Misses;
        const bool warmHit = second.Hits == first.Misses && second.Misses == 0u && second.Rejected == 0u;

        if (!coldMissed || !warmHit)
        {
            std::cerr << std::format("[{}] cold run: {} hits, {} misses, {} writes; warm run: {} hits, {} misses, {} rejected\n",
                                     k_Name, first.Hits, first.Misses, first.Writes, second.Hits, second.Misses,
                                     second.Rejected);
            ++failures;
        }

        std::cout << std::format("[{}] {} programs written, then {} made from the cache\n", k_Name, first.Writes, second.Hits);
        return failures;
    }

    // Host-written rows: Again hashes a CpuAccess::Upload buffer that Graph::Write fills. HostMirror is what the CPU
    // expects in it.
    constexpr loom::ResourceKey<loom::Buffer> k_Upload{ "LoomCompute.Upload" };

    std::vector<uint32_t>& HostMirror()
    {
        static std::vector<uint32_t> mirror(k_ElementCount, 0u);
        return mirror;
    }

    uint32_t ExpectedFromMirror(uint32_t index, bool) noexcept
    {
        return PcgHash(HostMirror()[index]);
    }

    // One step of the scenario: how many leading words the app writes before the Tick, or -1 for no Write
    struct HostWriteStep
    {
        int32_t Words;
        uint32_t Seed;
    };

    void BuildUploadGraph(loom::GraphBuilder& graph)
    {
        graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));

        loom::BufferDeclaration upload
        {
            .Key = k_Upload,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(static_cast<int64_t>(k_Bytes)),
            .Cpu = loom::CpuAccess::Upload,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        };
        graph.Declare(upload);

        upload.Key = k_Output2;
        upload.Cpu = loom::CpuAccess::Readback;
        graph.Declare(upload);

        const auto again = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashAgainCS");
            pass.Bind("Hashed", k_Upload);
            pass.Bind("Output2", k_Output2, loom::AccessModifier::WriteOnly);
            pass.Params(k_AgainParams);
            pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
        };

        graph.AddDispatch(k_Again, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, again);
    }

    // Ticks until one frame is submitted
    bool SubmitOneFrame(loom::Graph& graph, ResourceContext& resources)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (std::chrono::steady_clock::now() < deadline)
        {
            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });
            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

            if (result.Status == loom::TickStatus::Submitted)
            {
                return true;
            }

            if (result.Status == loom::TickStatus::Failed)
            {
                return false;
            }

            std::this_thread::yield();
        }

        return false;
    }

    // With two frame slots: a frame with no Write must read the last contents from the other slot's object, a short
    // Write must keep the rest, and both must hold when two frames pass between writes.
    int32_t RunHostWrites(HeadlessBoot& boot, const loom::LoomDebugModes& debug, std::string_view variant_name)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        loom::CollectingSink sink;
        loom::GraphBuilder builder{ "LoomCompute.UploadGraph", "LoomCompute.Shaders" };
        BuildUploadGraph(builder);
        std::unique_ptr<loom::Graph> graph = CompileAndRealize(boot, sink, builder, loom::MemoryAliasing::On, debug, nullptr,
                                                               variant_name);

        if (!graph)
        {
            return 1;
        }

        graph->Set(k_AgainParams, AgainParams{ .count = k_ElementCount });
        HostMirror().assign(k_ElementCount, 0u);

        constexpr int32_t k_All = static_cast<int32_t>(k_ElementCount);
        constexpr std::array<HostWriteStep, 8> k_Steps
        {
            HostWriteStep{ k_All, 1u }, HostWriteStep{ -1, 0u }, HostWriteStep{ -1, 0u }, HostWriteStep{ 100, 2u },
            HostWriteStep{ -1, 0u }, HostWriteStep{ k_All, 3u }, HostWriteStep{ 7, 4u }, HostWriteStep{ -1, 0u }
        };
        int32_t failures = 0;

        // no Write yet: the reader must skip
        const loom::TickResult early = graph->Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

        if (early.Status != loom::TickStatus::NothingToRun)
        {
            std::cerr << std::format("[{}] a Tick before the first Write did not skip the reader\n", variant_name);
            ++failures;
        }

        for (size_t step = 0u; step < k_Steps.size() && failures == 0; ++step)
        {
            const HostWriteStep& write = k_Steps[step];

            for (int32_t word = 0; word < write.Words; ++word)
            {
                HostMirror()[word] = static_cast<uint32_t>(word) ^ (write.Seed * 0x9E3779B9u);
            }

            if (write.Words >= 0)
            {
                const std::span<const uint32_t> words{ HostMirror().data(), static_cast<size_t>(write.Words) };
                graph->Write(k_Upload, std::as_bytes(words));
            }

            if (!SubmitOneFrame(*graph, resources))
            {
                std::cerr << std::format("[{}] step {} was not submitted\n{}", variant_name, step, graph->ExplainLastTick());
                ++failures;
                break;
            }

            const std::string name = std::format("Output2 after step {}", step);
            failures += CheckBuffer(resources, *graph, graph->BufferOf(k_Output2), name, variant_name, &ExpectedFromMirror, false);
        }

        graph.reset();

        if (sink.ErrorCount() != 0)
        {
            PrintDiagnostics(sink, variant_name);
            ++failures;
        }

        return failures;
    }

    // Device addresses: one graph on spirv (bound buffers) and on spirv-modern-mutable (each buffer is an address in a
    // block that Loom fills). A host-written row, two scratch buffers that share memory, a buffer that is written, read
    // and written again, and a history ring of three copies on two frame slots, so that the set instances (six) and the
    // copies do not step together.
    namespace first = host::LoomAddresses::FirstCS;
    namespace hash = host::LoomAddresses::HashCS;
    namespace total = host::LoomAddresses::TotalCS;
    using AddressParams = first::Params<host::CookProfile::Spirv>;
    using AddressHashParams = hash::Params<host::CookProfile::Spirv>;
    using AddressTotalParams = total::Params<host::CookProfile::Spirv>;
    constexpr loom::ResourceKey<loom::Buffer> k_AddressUpload{ "LoomAddress.Upload" };
    constexpr loom::ResourceKey<loom::Buffer> k_AddressScratchA{ "LoomAddress.ScratchA" };
    constexpr loom::ResourceKey<loom::Buffer> k_AddressScratchB{ "LoomAddress.ScratchB" };
    constexpr loom::ResourceKey<loom::Buffer> k_AddressResultA{ "LoomAddress.ResultA" };
    constexpr loom::ResourceKey<loom::Buffer> k_AddressResultB{ "LoomAddress.ResultB" };
    constexpr loom::ResourceKey<loom::Buffer> k_AddressTotal{ "LoomAddress.Total" };
    constexpr loom::ResourceKey<loom::Buffer> k_AddressImport{ "LoomAddress.Import" };
    constexpr loom::SequenceKey k_AddressSteps{ "LoomAddress.Steps" };
    constexpr loom::PassKey k_AddressFirstA{ "LoomAddress.FirstA" };
    constexpr loom::PassKey k_AddressHashA{ "LoomAddress.HashA" };
    constexpr loom::PassKey k_AddressFirstB{ "LoomAddress.FirstB" };
    constexpr loom::PassKey k_AddressHashB{ "LoomAddress.HashB" };
    constexpr loom::PassKey k_AddressSum{ "LoomAddress.Sum" };
    constexpr loom::PassKey k_AddressOverwrite{ "LoomAddress.Overwrite" };
    // each of the six set instances twice, so that the second use reads addresses that an earlier frame wrote
    constexpr uint32_t k_AddressFrames = 13u;

    std::vector<uint32_t>& TotalMirror()
    {
        static std::vector<uint32_t> mirror(k_ElementCount, 0u);
        return mirror;
    }

    uint32_t ExpectedAddressChain(uint32_t index, uint32_t first_seed, uint32_t hash_seed) noexcept
    {
        return PcgHash(PcgHash(HostMirror()[index] ^ first_seed) ^ hash_seed);
    }

    uint32_t ExpectedAddressResultA(uint32_t index, bool) noexcept
    {
        return PcgHash(HostMirror()[index] ^ 5u);
    }

    uint32_t ExpectedAddressResultB(uint32_t index, bool) noexcept
    {
        return ExpectedAddressChain(index, 3u, 4u);
    }

    uint32_t ExpectedAddressTotal(uint32_t index, bool) noexcept
    {
        return TotalMirror()[index];
    }

    loom::BufferDeclaration AddressBuffer(loom::ResourceKey<loom::Buffer> key, loom::ResourceLifetime lifetime,
                                          loom::CpuAccess cpu)
    {
        return loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = lifetime,
            .Size = loom::SizeSource::Bytes(static_cast<int64_t>(k_Bytes)),
            .Cpu = cpu,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        };
    }

    void BuildAddressFirst(loom::DispatchBuilder& pass, loom::ResourceKey<loom::Buffer> target, uint32_t seed)
    {
        pass.Shader("LoomAddresses", "FirstCS");
        pass.Bind(first::Uploaded, k_AddressUpload);
        pass.Bind(first::hash_Target, target, loom::AccessModifier::WriteOnly);
        pass.StaticParams(AddressParams{ .seed = seed, .count = k_ElementCount });
        pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
    }

    void BuildAddressHash(loom::DispatchBuilder& pass, loom::ResourceKey<loom::Buffer> source,
                          loom::ResourceKey<loom::Buffer> target, uint32_t seed)
    {
        pass.Shader("LoomAddresses", "HashCS");
        pass.Bind(hash::hash_Source, source);
        pass.Bind(hash::hash_Target, target, loom::AccessModifier::WriteOnly);
        pass.StaticParams(AddressHashParams{ .seed = seed, .count = k_ElementCount });
        pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
    }

    void BuildAddressGraph(loom::GraphBuilder& graph)
    {
        graph.Declare(AddressBuffer(k_AddressUpload, loom::ResourceLifetime::Persistent, loom::CpuAccess::Upload));
        graph.Declare(AddressBuffer(k_AddressScratchA, loom::ResourceLifetime::Frame, loom::CpuAccess::None));
        graph.Declare(AddressBuffer(k_AddressScratchB, loom::ResourceLifetime::Frame, loom::CpuAccess::None));
        graph.Declare(AddressBuffer(k_AddressResultA, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));
        graph.Declare(AddressBuffer(k_AddressResultB, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));

        loom::BufferDeclaration ring = AddressBuffer(k_AddressTotal, loom::ResourceLifetime::Persistent, loom::CpuAccess::Readback);
        ring.HistoryDepth = 2;
        ring.NoHistoryAction = loom::OnNoHistory::Clear;
        graph.Declare(ring);

        const auto firstA = [](loom::DispatchBuilder& pass)
        {
            BuildAddressFirst(pass, k_AddressScratchA, 1u);
        };

        const auto hashA = [](loom::DispatchBuilder& pass)
        {
            BuildAddressHash(pass, k_AddressScratchA, k_AddressResultA, 2u);
        };

        const auto firstB = [](loom::DispatchBuilder& pass)
        {
            BuildAddressFirst(pass, k_AddressScratchB, 3u);
        };

        const auto hashB = [](loom::DispatchBuilder& pass)
        {
            BuildAddressHash(pass, k_AddressScratchB, k_AddressResultB, 4u);
        };

        const auto sum = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomAddresses", "TotalCS");
            pass.BindPrevious(total::total_Previous, k_AddressTotal);
            pass.Bind(total::total_Current, k_AddressResultA);
            pass.Bind(total::total_Next, k_AddressTotal, loom::AccessModifier::WriteOnly);
            pass.StaticParams(AddressTotalParams{ .count = k_ElementCount });
            pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
        };

        const auto overwrite = [](loom::DispatchBuilder& pass)
        {
            BuildAddressFirst(pass, k_AddressResultA, 5u);
        };

        const auto steps = [&](loom::SequenceBuilder& sequence)
        {
            sequence.AddDispatch(k_AddressFirstA, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, firstA);
            sequence.AddDispatch(k_AddressHashA, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, hashA);
            sequence.AddDispatch(k_AddressFirstB, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, firstB);
            sequence.AddDispatch(k_AddressHashB, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, hashB);
            sequence.AddDispatch(k_AddressSum, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, sum);
            sequence.AddDispatch(k_AddressOverwrite, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, overwrite);
        };

        graph.AddSequence(k_AddressSteps, steps);
    }

    int32_t RunAddresses(HeadlessBoot& boot, size_t bundle_index, loom::MemoryAliasing aliasing, std::string_view variant_name)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::ShaderBundle& bundle = boot.Content.Bundles()[bundle_index].Bundle;
        loom::CollectingSink sink;
        loom::GraphBuilder builder{ "LoomAddress.Graph", "LoomCompute.Shaders" };
        BuildAddressGraph(builder);
        std::unique_ptr<loom::Graph> graph = CompileWithBundle(boot, bundle, sink, builder, aliasing, loom::LoomDebugModes{},
                                                               nullptr, variant_name);

        if (!graph)
        {
            return 1;
        }

        HostMirror().assign(k_ElementCount, 0u);
        TotalMirror().assign(k_ElementCount, 0u);
        graph->Write(k_AddressUpload, std::as_bytes(std::span{ HostMirror() }));

        // every frame must run every pass, or the total is short
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (!graph->Ready() && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
        }

        int32_t failures = 0;

        for (uint32_t frame = 0u; frame < k_AddressFrames && failures == 0; ++frame)
        {
            // new contents on every frame but each third one, which reads the other slot's older object
            if (frame % 3u != 2u)
            {
                for (uint32_t word = 0u; word < k_ElementCount; ++word)
                {
                    HostMirror()[word] = word ^ ((frame + 1u) * 0x9E3779B9u);
                }

                graph->Write(k_AddressUpload, std::as_bytes(std::span{ HostMirror() }));
            }

            if (!SubmitOneFrame(*graph, resources))
            {
                std::cerr << std::format("[{}] frame {} was not submitted\n{}", variant_name, frame, graph->ExplainLastTick());
                ++failures;
                break;
            }

            for (uint32_t word = 0u; word < k_ElementCount; ++word)
            {
                TotalMirror()[word] += ExpectedAddressChain(word, 1u, 2u);
            }

            const std::string suffix = std::format("after frame {}", frame);
            failures += CheckBuffer(resources, *graph, graph->BufferOf(k_AddressResultA), "ResultA " + suffix, variant_name, &ExpectedAddressResultA, false);
            failures += CheckBuffer(resources, *graph, graph->BufferOf(k_AddressResultB), "ResultB " + suffix, variant_name, &ExpectedAddressResultB, false);
            failures += CheckBuffer(resources, *graph, graph->BufferOf(k_AddressTotal), "Total " + suffix, variant_name, &ExpectedAddressTotal, false);
        }

        graph.reset();

        if (sink.ErrorCount() != 0)
        {
            PrintDiagnostics(sink, variant_name);
            ++failures;
        }

        return failures;
    }

    // An import behind an address, replaced while older frames can still run: each Tick after Supply must read the new
    // object, in each frame slot, although the passes share address slices.
    int32_t RunAddressSupply(HeadlessBoot& boot, size_t bundle_index)
    {
        constexpr std::string_view k_Name = "ADDRESS_SUPPLY";
        constexpr uint32_t k_Frames = 8u;
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::ShaderBundle& bundle = boot.Content.Bundles()[bundle_index].Bundle;
        loom::CollectingSink sink;

        const auto toA = [](loom::DispatchBuilder& pass)
        {
            BuildAddressHash(pass, k_AddressImport, k_AddressResultA, 5u);
        };

        const auto toB = [](loom::DispatchBuilder& pass)
        {
            BuildAddressHash(pass, k_AddressImport, k_AddressResultB, 5u);
        };

        loom::GraphBuilder builder{ "LoomAddress.Graph", "LoomCompute.Shaders" };
        builder.Import(loom::BufferImportDeclaration{ .Key = k_AddressImport, .ByteSize = static_cast<int64_t>(k_Bytes) });
        builder.Declare(AddressBuffer(k_AddressResultA, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));
        builder.Declare(AddressBuffer(k_AddressResultB, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));
        builder.AddDispatch(k_AddressHashA, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, toA);
        builder.AddDispatch(k_AddressHashB, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, toB);
        std::unique_ptr<loom::Graph> graph = CompileWithBundle(boot, bundle, sink, builder, loom::MemoryAliasing::On,
                                                               loom::LoomDebugModes{}, nullptr, k_Name);

        if (!graph)
        {
            return 1;
        }

        int32_t failures = 0;
        std::vector<GraphicsResource> supplied;

        for (uint32_t frame = 0u; frame < k_Frames && failures == 0; ++frame)
        {
            // a new object on every third frame, so that both frame slots reuse an address and then change it
            if (frame % 3u == 0u)
            {
                for (uint32_t word = 0u; word < k_ElementCount; ++word)
                {
                    HostMirror()[word] = word ^ ((frame + 7u) * 0x9E3779B9u);
                }

                const RhiBufferResourceData initial{ std::as_bytes(std::span{ HostMirror() }), 0u };
                BufferCreateInfo info{};
                info.Domain = ResourceDomain::GPUOnly;
                info.Usage = BufferUsageBits::ComputeShaderSRV;
                info.Size = k_Bytes;
                info.Name = "LoomAddress.Import";
                graph->Supply(k_AddressImport, resources.CreateBuffer(info, std::span{ &initial, 1u }));
            }

            if (!SubmitOneFrame(*graph, resources))
            {
                std::cerr << std::format("[{}] frame {} was not submitted\n{}", k_Name, frame, graph->ExplainLastTick());
                ++failures;
                break;
            }

            if (frame % 3u == 0u)
            {
                supplied.push_back(graph->BufferOf(k_AddressImport));
            }

            const std::string suffix = std::format("after frame {}", frame);
            failures += CheckBuffer(resources, *graph, graph->BufferOf(k_AddressResultA), "ResultA " + suffix, k_Name, &ExpectedAddressResultA, false);
            failures += CheckBuffer(resources, *graph, graph->BufferOf(k_AddressResultB), "ResultB " + suffix, k_Name, &ExpectedAddressResultA, false);
        }

        graph.reset();

        for (const GraphicsResource buffer : supplied)
        {
            DestroyImport(resources, buffer);
        }

        if (sink.ErrorCount() != 0)
        {
            PrintDiagnostics(sink, k_Name);
            ++failures;
        }

        return failures;
    }

    // LM701 for an import that has no device address, because it has no storage usage. The test never calls Tick, only
    // Ready, which polls and records nothing: a broken check must not send a dispatch to address 0.
    int32_t RunAddresslessImport(HeadlessBoot& boot, size_t bundle_index)
    {
        constexpr std::string_view k_Name = "ADDRESSLESS_IMPORT";
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::ShaderBundle& bundle = boot.Content.Bundles()[bundle_index].Bundle;
        loom::CollectingSink sink;

        const auto hashImport = [](loom::DispatchBuilder& pass)
        {
            BuildAddressHash(pass, k_AddressImport, k_AddressResultA, 2u);
        };

        loom::GraphBuilder builder{ "LoomAddress.Graph", "LoomCompute.Shaders" };
        builder.Import(loom::BufferImportDeclaration{ .Key = k_AddressImport, .ByteSize = static_cast<int64_t>(k_Bytes) });
        builder.Declare(AddressBuffer(k_AddressResultA, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));
        builder.AddDispatch(k_AddressHashA, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, hashImport);
        std::unique_ptr<loom::Graph> graph = CompileWithBundle(boot, bundle, sink, builder, loom::MemoryAliasing::On,
                                                               loom::LoomDebugModes{}, nullptr, k_Name);

        if (!graph)
        {
            return 1;
        }

        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = BufferUsageBits::TransferSource | BufferUsageBits::TransferDestination;
        info.Size = k_Bytes;
        info.Name = "LoomAddress.Import";
        graph->Supply(k_AddressImport, resources.CreateBuffer(info, {}));

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);
        bool ready = false;

        while (sink.ErrorCount() == 0 && !ready && std::chrono::steady_clock::now() < deadline)
        {
            ready = graph->Ready();
            std::this_thread::yield();
        }

        const GraphicsResource import = graph->BufferOf(k_AddressImport);
        graph.reset();
        DestroyImport(resources, import);

        const auto& diagnostics = sink.Diagnostics();
        const bool one = !ready && diagnostics.size() == 1u && diagnostics.front().Code == loom::DiagnosticCode::LM701 &&
                         diagnostics.front().Actual.FieldName == "DeviceAddress";

        if (!one)
        {
            std::cerr << std::format("[{}] expected one LM701 for DeviceAddress, got {} diagnostic(s), ready {}\n", k_Name,
                                     diagnostics.size(), ready);
            PrintDiagnostics(sink, k_Name);
            return 1;
        }

        std::cout << std::format("[{}] LM701 reported: the import has no device address\n", k_Name);
        return 0;
    }

    // Realize refuses an address graph on a ResourceContext that has no device addresses, on a device that has the
    // feature. The test never calls Tick: a graph that Realize wrongly accepts would dispatch to address 0.
    int32_t RunAddresslessContext(HeadlessBoot& boot, size_t bundle_index)
    {
        constexpr std::string_view k_Name = "ADDRESSLESS_CONTEXT";
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        loom::CollectingSink sink;
        ResourceContext resources;

        const ResourceContextCreateInfo contextInfo
        {
            .Context = &boot.Device.Context(),
            .DeviceAddressesEnabled = false,
        };

        if (resources.Initialize(contextInfo) != ResourceContextError::Success)
        {
            std::cerr << std::format("[{}] the second ResourceContext was not created\n", k_Name);
            return 1;
        }

        loom::GraphBuilder builder{ "LoomAddress.Graph", "LoomCompute.Shaders" };
        BuildAddressGraph(builder);

        const loom::CompileInputs inputs
        {
            .Bundle = boot.Content.Bundles()[bundle_index].Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, inputs, sink);

        if (!compiled.has_value())
        {
            PrintDiagnostics(sink, k_Name);
            return 1;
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

        const loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (realized.has_value() || realized.error() != loom::RealizeError::DeviceAddressesUnavailable)
        {
            std::cerr << std::format("[{}] expected DeviceAddressesUnavailable, got {}\n", k_Name,
                                     realized.has_value() ? "a graph" : loom::ToString(realized.error()));
            return 1;
        }

        std::cout << std::format("[{}] Realize refused the graph: {}\n", k_Name, loom::ToString(realized.error()));
        return 0;
    }

    // Shader objects, and conditional rendering for RunIf: what loom::GatherDeviceNeeds returns for the RunIf graph
    std::vector<bootstrap::Need> TestNeeds()
    {
        std::vector<bootstrap::Need> needs;
        needs.append_range(bootstrap::ShaderObjectNeeds());
        needs.push_back(bootstrap::NeutralNeed(bootstrap::DeviceCapability::ConditionalRendering, bootstrap::NeedLevel::Required));
        return needs;
    }

}

int main(int argc, char* argv[])
{
    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
        .ApplicationName = "LoomComputeTest",
    };

    HeadlessBoot boot;
    const std::vector<bootstrap::Need> needs = TestNeeds();

    if (!StartHeadlessBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, needs, config))
    {
        return 1;
    }

    const rhi::Device& device = *boot.Device.Rhi().GetDevice();
    const std::span<char* const> arguments{ argv, static_cast<size_t>(argc) };
    const bool soleQueue = std::ranges::find(arguments, std::string_view{ "--sole-queue" }) != arguments.end();

    if (soleQueue && device.GetComputeQueueCount() == 0u)
    {
        std::cerr << "LoomComputeTest: --sole-queue needs a compute queue\n";
        return 1;
    }

    if (soleQueue)
    {
        g_SoleQueue = device.GetComputeQueue(0u);
    }

    int32_t failures = 0;

    for (const bool hashTwice : { false, true })
    {
        failures += RunVariant(boot, hashTwice, nullptr, "");
    }

    failures += RunShaderCache(boot);

    failures += RunShortImport(boot);
    failures += RunAliasing(boot, loom::MemoryAliasing::Off);
    failures += RunAliasing(boot, loom::MemoryAliasing::On);
    failures += RunAliasing(boot, loom::MemoryAliasing::OnPoisoned);
    failures += RunDebugModes(boot);
    failures += RunPredicated(boot);
    failures += RunParameterBlock(boot);
    failures += RunHostWrites(boot, loom::LoomDebugModes{}, "HOST_WRITES");

    for (const loom::MemoryAliasing aliasing : { loom::MemoryAliasing::On, loom::MemoryAliasing::OnPoisoned })
    {
        const std::string_view suffix = aliasing == loom::MemoryAliasing::On ? "" : " poisoned";
        failures += RunAddresses(boot, k_SpirvBundle, aliasing, std::format("ADDRESSES bound{}", suffix));
        failures += RunAddresses(boot, k_AddressBundle, aliasing, std::format("ADDRESSES{}", suffix));
    }

    failures += RunAddressSupply(boot, k_AddressBundle);
    failures += RunAddresslessImport(boot, k_AddressBundle);
    failures += RunAddresslessContext(boot, k_AddressBundle);

    if (LOOM_DEBUG_MODES_ENABLED != 0)
    {
        failures += RunHostWrites(boot, loom::LoomDebugModes{ .Poison = true }, "HOST_WRITES poison");
    }

    if (failures != 0)
    {
        std::cerr << std::format("LoomComputeTest: {} failure(s)\n", failures);
        return 1;
    }

    std::cout << "LoomComputeTest: both variants match the CPU reference, LM701 caught the short import, and the aliased "
                 "scratch buffers match the CPU with aliasing on and off, and the debug modes poison a Frame buffer each frame, "
                 "and RunIf ran the taken pass and skipped the other, and BindByName bound a ParameterBlock's fields, "
                 "and Graph::Write reached every frame slot, "
                 "and a graph gives the same words with bound buffers and with device addresses, "
                 "and the second realize made every program from the shader binary cache\n";
    return 0;
}
