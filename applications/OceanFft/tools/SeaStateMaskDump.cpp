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
#include "LoomError.hpp"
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
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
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
        std::string OutputPath{ "sea_state_mask.r16f" };
    };

    bool ParseFloat(std::string_view text, float& out)
    {
        std::string copy{ text };
        char* end = nullptr;
        const float value = std::strtof(copy.c_str(), &end);

        if (end == copy.c_str() || *end != '\0')
        {
            return false;
        }

        out = value;
        return true;
    }

    bool ParseInt(std::string_view text, int32_t& out)
    {
        std::string copy{ text };
        char* end = nullptr;
        const long value = std::strtol(copy.c_str(), &end, 10);

        if (end == copy.c_str() || *end != '\0')
        {
            return false;
        }

        out = static_cast<int32_t>(value);
        return true;
    }

    bool ParseUint(std::string_view text, uint32_t& out)
    {
        std::string copy{ text };
        char* end = nullptr;
        const unsigned long value = std::strtoul(copy.c_str(), &end, 10);

        if (end == copy.c_str() || *end != '\0')
        {
            return false;
        }

        out = static_cast<uint32_t>(value);
        return true;
    }

    DumpOptions ParseOptions(std::span<char*> args)
    {
        DumpOptions options{};

        for (size_t index = 1u; index < args.size(); ++index)
        {
            const std::string_view arg{ args[index] };

            auto takeValue = [&](std::string_view prefix, std::string_view& value) -> bool
            {
                if (!arg.starts_with(prefix))
                {
                    return false;
                }

                value = arg.substr(prefix.size());
                return true;
            };

            std::string_view value{};

            if (takeValue("--out=", value))
            {
                options.OutputPath = std::string{ value };
            }
            else if (takeValue("--res=", value))
            {
                (void)ParseInt(value, options.Resolution);
            }
            else if (takeValue("--world-size=", value))
            {
                (void)ParseFloat(value, options.Mask.WorldSize);
            }
            else if (takeValue("--feature-size=", value))
            {
                (void)ParseFloat(value, options.Mask.FeatureSize);
            }
            else if (takeValue("--anisotropy=", value))
            {
                (void)ParseFloat(value, options.Mask.Anisotropy);
            }
            else if (takeValue("--gain=", value))
            {
                (void)ParseFloat(value, options.Mask.Gain);
            }
            else if (takeValue("--lacunarity=", value))
            {
                (void)ParseFloat(value, options.Mask.Lacunarity);
            }
            else if (takeValue("--octaves=", value))
            {
                (void)ParseInt(value, options.Mask.OctaveCount);
            }
            else if (takeValue("--seed=", value))
            {
                (void)ParseUint(value, options.Mask.Seed);
            }
            else if (takeValue("--min-energy=", value))
            {
                (void)ParseFloat(value, options.Mask.MinEnergy);
            }
            else if (takeValue("--max-energy=", value))
            {
                (void)ParseFloat(value, options.Mask.MaxEnergy);
            }
            else if (takeValue("--wind-dir=", value))
            {
                (void)ParseFloat(value, options.WindDirectionRadians);
            }
            else if (takeValue("--billow=", value))
            {
                int32_t flag = 1;
                if (ParseInt(value, flag))
                {
                    options.Mask.UseBillow = flag != 0;
                }
            }
        }

        options.Resolution = std::max(options.Resolution, 1);
        return options;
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
            .Format = lodestone::TextureFormat::R16Float,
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
            PrintDiagnostics(sink);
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
            PrintDiagnostics(sink);
            return 1;
        }

        std::unique_ptr<loom::Graph> graph = std::move(*realized);

        ocean::HostSeaStateMaskParams params{};
        params.Push.WorldSizeMeters = options.Mask.WorldSize;
        params.Push.Resolution = static_cast<uint32_t>(options.Resolution);
        params.Push.Frequency = 1.0f / std::max(options.Mask.FeatureSize, 1.0f);
        params.Push.Lacunarity = options.Mask.Lacunarity;
        params.Push.Gain = options.Mask.Gain;
        params.Push.OctaveCount = options.Mask.OctaveCount;
        params.Push.Seed = options.Mask.Seed;
        params.Push.UseBillow = options.Mask.UseBillow ? 1 : 0;
        params.Push.MinEnergy = options.Mask.MinEnergy;
        params.Push.MaxEnergy = options.Mask.MaxEnergy;
        params.Push.WindDirectionRadians = options.WindDirectionRadians;
        params.Push.Anisotropy = std::max(options.Mask.Anisotropy, 1.0f);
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

        const size_t bytes = static_cast<size_t>(options.Resolution) * static_cast<size_t>(options.Resolution) * 2u;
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
                std::cout << std::format("SeaStateMaskDump: wrote {}x{} R16F ({} bytes) to {}\n", options.Resolution,
                                         options.Resolution, bytes, options.OutputPath);
            }
        }
        else
        {
            std::cerr << "SeaStateMaskDump: GPU readback failed\n";
            exitCode = 1;
        }

        rhi::OperationFuture unmapReply = resources.UnmapBuffer(readback, bytes, 0u);
        rhi::OperationFuture destroyReply = resources.DestroyResource(readback);
        [[maybe_unused]] const rhi::FutureState unmapped = resources.Wait(unmapReply, k_TimeoutNs);
        [[maybe_unused]] const rhi::FutureState destroyed = resources.Wait(destroyReply, k_TimeoutNs);
        graph.reset();

        if (sink.ErrorCount() != 0)
        {
            PrintDiagnostics(sink);
            return 1;
        }

        return exitCode;
    }
}

int main(int argc, char* argv[])
{
    const std::span<char*> args{ argv, static_cast<size_t>(argc) };
    const DumpOptions options = ParseOptions(args);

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
