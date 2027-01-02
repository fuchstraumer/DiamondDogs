#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceStage.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "OceanSettings.hpp"
#include "PassBuilders.hpp"
#include "ResourceContext.hpp"
#include "ResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiSystem.hpp"
#include "SeaStateMaskLoom.hpp"
#include "ShaderBundle.hpp"
#include "SpineNeeds.hpp"
#include "cli/CommandLine.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace
{
    namespace host = ocean_shaders::SeaStateMask;

    constexpr loom::ResourceKey<loom::Image> k_MaskImage{ "MaskDump.SeaStateMask" };
    constexpr loom::PassKey k_MaskPass{ "MaskDump.Generate" };
    constexpr loom::ParamsKey<ocean::HostSeaStateMaskParams> k_MaskParams{ "MaskDump.Params" };
    constexpr uint64_t k_TimeoutNs = 5'000'000'000ull;

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "Ocean.ldmanifest",
            .BuildTreePath = SEA_STATE_MASK_DUMP_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    struct DumpOptions
    {
        int32_t Resolution{ 256 };
        ocean::SeaStateMaskSettings Mask{};
        float WindDirectionRadians{ 0.0f };
        std::string OutputPath{ "sea_state_mask.rg16f" };
    };

    bool ParseOptions(std::span<char* const> args, DumpOptions& out_options)
    {
        using foundation::cli::CliCode;
        using foundation::cli::CliResult;
        using foundation::cli::CommandLine;
        using foundation::cli::FlagSet;
        using foundation::cli::NamedValue;

        constexpr std::array<NamedValue<bool>, 2> k_BillowChoices
        {
            NamedValue<bool>{ "0", false },
            NamedValue<bool>{ "1", true },
        };

        CommandLine cmd(args);
        FlagSet flags("SeaStateMaskDump");
        flags
            .Value("out", out_options.OutputPath, "path", "Output path for RG16F mask dump.")
            .Value("res", out_options.Resolution, "N", "Mask resolution (rounded to 256, 512, or 1024).")
            .Value("world-size", out_options.Mask.WorldSize, "meters", "World size in meters.")
            .Value("feature-size", out_options.Mask.FeatureSize, "meters", "Feature size in meters.")
            .Value("anisotropy", out_options.Mask.Anisotropy, "value", "Mask anisotropy.")
            .Value("gain", out_options.Mask.Gain, "value", "Fractal gain.")
            .Value("lacunarity", out_options.Mask.Lacunarity, "value", "Fractal lacunarity.")
            .Value("octaves", out_options.Mask.OctaveCount, "N", "Number of octaves.")
            .Value("seed", out_options.Mask.Seed, "seed", "Noise seed.")
            .Value("wind-dir", out_options.WindDirectionRadians, "radians", "Wind direction in radians.")
            .Choice("billow",
                    out_options.Mask.UseBillow,
                    std::span<const NamedValue<bool>>{ k_BillowChoices },
                    "Use billow noise (0 or 1).");

        const CliResult claimRes = cmd.Claim(flags);

        if (!claimRes.Succeeded())
        {
            std::cerr << foundation::cli::FormatError("SeaStateMaskDump", claimRes) << '\n';
            return false;
        }

        const CliResult finishRes = cmd.Finish();

        if (finishRes.Code == CliCode::HelpRequested)
        {
            std::cout << cmd.Usage();
            return false;
        }

        if (!finishRes.Succeeded())
        {
            std::cerr << foundation::cli::FormatError("SeaStateMaskDump", finishRes) << '\n';
            return false;
        }

        // the SEA_STATE_MASK_SIZE axis values
        out_options.Resolution =
            (out_options.Resolution >= 1024) ? 1024 : ((out_options.Resolution >= 512) ? 512 : 256);
        return true;
    }

    int32_t RunDump(HeadlessBoot& boot, const DumpOptions& options)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        loom::CollectingSink sink;

        loom::GraphBuilder builder{ "SeaStateMaskDump.Graph", "SeaStateMaskDump.Shaders" };
        builder.Declare(loom::ImageDeclaration
        {
            .Key = k_MaskImage,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::RG16Float,
            .Extent = loom::ExtentSource::Fixed(options.Resolution, options.Resolution, 1),
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        const int32_t resolution = options.Resolution;
        const auto generate = [resolution](loom::DispatchBuilder& pass)
        {
            namespace ep = host::SeaStateMaskCS;
            pass.Shader("SeaStateMask", "SeaStateMaskCS");
            pass.Pin("SEA_STATE_MASK_SIZE", loom::AxisValue::Unsigned(static_cast<uint32_t>(resolution)));
            pass.Bind(ep::SeaStateMaskOut, k_MaskImage, loom::AccessModifier::WriteOnly);
            pass.Params(k_MaskParams);
            pass.DispatchThreads(resolution, resolution, 1);
        };

        builder.AddDispatch(k_MaskPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, generate);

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
            std::cerr << "SeaStateMaskDump: compile failed\n";
            std::cerr << loom::FormatText(sink.Diagnostics());
            return 1;
        }

        const loom::RealizeInputs realizeInputs
        {
            .Resources = resources,
            .Device = device,
            .FrameSlots = 1,
            .Timestamps = loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            std::cerr << std::format("SeaStateMaskDump: realize failed ({})\n", loom::ToString(realized.error()));
            std::cerr << loom::FormatText(sink.Diagnostics());
            return 1;
        }

        std::unique_ptr<loom::Graph> graph = std::move(*realized);

        ocean::HostSeaStateMaskParams params{};
        params.Push.WorldSizeMeters = options.Mask.WorldSize;
        params.Push.Frequency = 1.0f / std::max(options.Mask.FeatureSize, 1.0f);
        params.Push.Lacunarity = options.Mask.Lacunarity;
        params.Push.Gain = options.Mask.Gain;
        params.Push.OctaveCount = options.Mask.OctaveCount;
        params.Push.Seed = options.Mask.Seed;
        params.Push.UseBillow = options.Mask.UseBillow ? 1 : 0;
        params.Push.WindDirectionRadians = options.WindDirectionRadians;
        params.Push.Anisotropy = ocean::OceanSeaStateMaskGraph::EffectiveAnisotropy(options.Mask);
        params.Push.WarpScale = ocean::OceanSeaStateMaskGraph::WarpScale(options.Mask);
        graph->Set(k_MaskParams, params);

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (!graph->Ready() && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
        }

        const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
        resources.Tick(std::span{ &pending, 1u });

        const loom::TickResult tick = graph->Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

        if (tick.Status != loom::TickStatus::Submitted)
        {
            std::cerr << "SeaStateMaskDump: tick failed\n" << graph->ExplainLastTick();
            return 1;
        }

        const size_t bytes = static_cast<size_t>(options.Resolution) * static_cast<size_t>(options.Resolution) * 4u;
        BufferCreateInfo readbackInfo{};
        readbackInfo.Domain = ResourceDomain::GPUToCPU;
        readbackInfo.Usage = BufferUsageBits::TransferDestination;
        readbackInfo.Size = bytes;
        readbackInfo.Name = "MaskDump.Readback";

        rhi::ResourceFuture<GraphicsResource> readbackReply = resources.CreateBuffer(readbackInfo, {});

        if (resources.Wait(readbackReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << "SeaStateMaskDump: failed to allocate readback buffer\n";
            return 1;
        }

        const GraphicsResource readback = readbackReply.Get();
        const rhi::GpuWait last = graph->LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        const rhi::ImageUsageTransition maskUsage{ ImageUsageBits::ComputeShaderUAV, ImageUsageBits::ComputeShaderUAV };

        rhi::OperationFuture copyReply =
            resources.CopyImageToBuffer(graph->ImageOf(k_MaskImage), maskUsage, readback, std::span{ &afterGraph, 1u });
        rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(readback, bytes, 0u);

        const bool copied = resources.Wait(copyReply, k_TimeoutNs) == rhi::FutureState::Complete &&
                            resources.Wait(mapReply, k_TimeoutNs) == rhi::FutureState::Complete;

        int32_t exitCode = 0;

        if (copied)
        {
            std::ofstream file{ options.OutputPath, std::ios::binary | std::ios::trunc };

            if (!file)
            {
                std::cerr << std::format("SeaStateMaskDump: could not open '{}' for writing\n", options.OutputPath);
                exitCode = 1;
            }
            else
            {
                file.write(static_cast<const char*>(mapReply.Get()), static_cast<std::streamsize>(bytes));
                std::cout << std::format("SeaStateMaskDump: wrote {}x{} RG16F ({} bytes) to {}\n", options.Resolution,
                                         options.Resolution, bytes, options.OutputPath);
            }
        }
        else
        {
            std::cerr << "SeaStateMaskDump: GPU readback failed\n";
            exitCode = 1;
        }

        // no wait: the destroy completes at the next Tick, which would come from this thread
        (void)resources.UnmapBuffer(readback, bytes, 0u);
        (void)resources.DestroyResource(readback);
        graph.reset();

        if (sink.ErrorCount() != 0)
        {
            std::cerr << loom::FormatText(sink.Diagnostics());
            return 1;
        }

        return exitCode;
    }
}

int main(int argc, char* argv[])
{
    const std::span<char*> args{ argv, static_cast<size_t>(argc) };
    DumpOptions options{};

    if (!ParseOptions(args, options))
    {
        return 1;
    }

    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::None,
        .ApplicationName = "SeaStateMaskDump",
    };

    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot, args, k_Bundles, bootstrap::ShaderObjectNeeds(), config))
    {
        return 1;
    }

    return RunDump(boot, options);
}
