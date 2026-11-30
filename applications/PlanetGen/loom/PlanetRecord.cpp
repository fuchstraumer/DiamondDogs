#include "PlanetRecord.hpp"
#include "BitstreamSink.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceFilter.hpp"
#include "DeviceRequirements.hpp"
#include "Encoder.hpp"
#include "EncoderConfig.hpp"
#include "FramePlan.hpp"
#include "GpuTimers.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "MantlePlumes.hpp"
#include "PlanetGraph.hpp"
#include "PlanetLoomTools.hpp"
#include "PlanetPresets.hpp"
#include "PlanetProjections.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "RhiFlags.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.host.hpp"
#include "SpineNeeds.hpp"
#include "StepState.hpp"
#include "VideoEncodeError.hpp"
#include "VideoEncodeLoom.hpp"
#include "VideoEncodeNeeds.hpp"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace planet_loom
{
    namespace
    {
        using CookedConversionParams =
            planet_gen_shaders::Nv12Conversion::ConvertToNv12CS::Params<planet_gen_shaders::CookProfile::Spirv>;

        static_assert(sizeof(video::Nv12ConversionParams) == sizeof(CookedConversionParams));
        static_assert(alignof(video::Nv12ConversionParams) == alignof(CookedConversionParams));

        constexpr uint64_t k_TimeoutNs = 30'000'000'000ull;
        constexpr int32_t k_FramesInFlight = 4;

        constexpr bootstrap::BundleRequest k_Bundles[]
        {
            bootstrap::BundleRequest
            {
                .FileName = "ShaderLibrary.ldmanifest",
                .BuildTreePath = PLANET_GEN_MANIFEST,
                .Profile = rhi::k_SpirvProfileName,
            },
        };

        struct RecordStream
        {
            int32_t Index{ 0 };
            uint32_t Mode{ 0u };
            std::string LayerName;
            std::filesystem::path OutputPath;
            video::EncoderConfig Config{};
            std::vector<video::ConversionRegion> Regions;
            std::optional<video::Nv12ConversionDeclaration> Conversion;
            // Sink is declared before Encoder so Encoder destroys first on unwind.
            std::unique_ptr<video::BitstreamSink> Sink;
            std::unique_ptr<video::Encoder> Encoder;
            video::EncoderInfo Info{};
            video::EncoderStatistics Statistics{};
        };

        [[nodiscard]] std::string FormatDiagnosticValue(const loom::DiagnosticValue& value);
        void PrintRecordDiagnostics(const loom::CollectingSink& sink);
        [[nodiscard]] bool WaitUntilGraphReady(loom::Graph& graph, ResourceContext& resources);
        [[nodiscard]] bool TickUntilPassCount(loom::Graph& graph,
                                              ResourceContext& resources,
                                              int32_t expected_passes,
                                              int32_t frame_rate);
        [[nodiscard]] video::EncodeResult<std::unique_ptr<video::BitstreamSink>> OpenRecordSink(
            const std::filesystem::path& path,
            bool raw_annex_b,
            int32_t frame_rate);
        void PrintMuxErrors(std::span<const RecordStream> streams, bool raw_annex_b);
    }

    bool RunRecordSimulation(std::span<char* const> arguments,
                             const PlanetRecordOptions& options,
                             const planet::HealpixInitialState& initial)
    {
        if (options.OutputDir.empty())
        {
            std::println(stderr, "PlanetGenLoom: --record-dir must not be empty");
            return false;
        }

        if (options.Layers.empty() || std::ssize(options.Layers) > k_MaxRecordStreams)
        {
            std::println(stderr, "PlanetGenLoom: --record-layers must contain 1..{} layers (got {})",
                         k_MaxRecordStreams, options.Layers.size());
            return false;
        }

        const bool stacked = options.Layout == RecordLayout::Stacked;
        int32_t mainWidth = static_cast<int32_t>(options.Width);
        int32_t mainHeight = static_cast<int32_t>(options.Height);
        int32_t polarSize = 0;
        int32_t frameWidth = mainWidth;
        int32_t frameHeight = mainHeight;

        if (stacked)
        {
            if (options.Width < 64u || (options.Width % 4u) != 0u)
            {
                std::println(stderr, "PlanetGenLoom: stacked recording requires --width >= 64 and divisible by 4 (got {})",
                             options.Width);
                return false;
            }

            mainWidth = static_cast<int32_t>(options.Width);
            mainHeight = mainWidth / 2;
            polarSize = mainWidth / 2;
            frameWidth = mainWidth;
            frameHeight = mainWidth;
        }
        else if (options.Width < 16u || options.Height < 16u ||
                 (options.Width % 2u) != 0u || (options.Height % 2u) != 0u)
        {
            std::println(stderr, "PlanetGenLoom: single-view recording requires even --width and --height >= 16 (got {}x{})",
                         options.Width, options.Height);
            return false;
        }

        std::error_code dirError;
        std::filesystem::create_directories(options.OutputDir, dirError);

        if (dirError)
        {
            std::println(stderr, "PlanetGenLoom: failed to create record directory '{}': {}",
                         options.OutputDir.string(), dirError.message());
            return false;
        }

        std::vector<bootstrap::Need> appNeeds;
        appNeeds.append_range(bootstrap::ShaderObjectNeeds());
        appNeeds.append_range(video::VideoEncodeNeeds());

        if (options.Timestamps)
        {
            appNeeds.append_range(bootstrap::QueryPoolNeeds());
        }

        const bootstrap::DeviceConfig deviceConfig
        {
            .ApiVersion = rhi::ApiVersion::Latest,
            .Validation = options.ValidationFull ? rhi::ValidationLayers::Full : rhi::ValidationLayers::None,
            .ApplicationName = "PlanetGenLoom.Record",
        };

        HeadlessBoot boot;

        if (!StartHeadlessBoot(boot, arguments, k_Bundles, appNeeds, deviceConfig))
        {
            return false;
        }

        rhi::RhiSystem& rhiSystem = boot.Device.Rhi();
        const rhi::Device& device = *rhiSystem.GetDevice();
        ResourceContext& resources = boot.Gpu.Resources();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        const int32_t encodeQueueCount = static_cast<int32_t>(device.GetVideoEncodeQueueCount());

        if (encodeQueueCount <= 0)
        {
            std::println(stderr, "PlanetGenLoom: no Vulkan HEVC video encode queue is available on this device");
            return false;
        }

        if (options.QueueOverride.has_value() &&
            (*options.QueueOverride < 0 || *options.QueueOverride >= encodeQueueCount))
        {
            std::println(stderr, "PlanetGenLoom: --record-queue={} is out of range (device has {} encode queue(s))",
                         *options.QueueOverride, encodeQueueCount);
            return false;
        }

        const std::string prefix = options.Prefix.empty()
            ? std::format("{}_order{}_seed{}", PlanetPresetName(options.Preset), options.Order, options.Seed)
            : options.Prefix;
        const int32_t streamCount = static_cast<int32_t>(options.Layers.size());
        std::vector<RecordStream> streams(static_cast<size_t>(streamCount));

        const PlanetRecordGraphConfig baseRecordConfig
        {
            .Enabled = true,
            .Stacked = stacked,
            .StreamCount = streamCount,
            .CodedWidth = 0,
            .CodedHeight = 0,
            .MainWidth = mainWidth,
            .MainHeight = mainHeight,
            .PolarSize = polarSize,
        };

        for (int32_t streamIndex = 0; streamIndex < streamCount; ++streamIndex)
        {
            RecordStream& stream = streams[static_cast<size_t>(streamIndex)];
            stream.Index = streamIndex;
            stream.Mode = options.Layers[static_cast<size_t>(streamIndex)];
            stream.LayerName = std::string{ RenderModeName(static_cast<int32_t>(stream.Mode)) };
            stream.OutputPath = options.OutputDir / std::format("{}_{}.{}",
                                                                prefix,
                                                                stream.LayerName,
                                                                options.RawAnnexB ? "h265" : "mp4");

            const int32_t gopLength = std::max(options.GopLength, 1);
            const int32_t queueIndex = options.QueueOverride.value_or(streamIndex % encodeQueueCount);

            stream.Config = video::EncoderConfig
            {
                .Codec = video::VideoCodec::Hevc,
                .Width = frameWidth,
                .Height = frameHeight,
                .FrameRateNumerator = options.FrameRate,
                .FrameRateDenominator = 1,
                .Gop = gopLength <= 1 ? video::GopStructure::IntraOnly : video::GopStructure::IntraPredicted,
                .GopLength = gopLength,
                .Rate = video::RateControl::ConstantQp,
                .ConstantQp = options.ConstantQp,
                .AverageBitrateKbps = 0,
                .MaximumBitrateKbps = 0,
                .QualityLevel = options.QualityLevel,
                .Transfer = video::StreamTransfer::Srgb,
                .FramesInFlight = k_FramesInFlight,
                .QueueIndex = queueIndex,
            };

            video::EncodeResult<std::unique_ptr<video::BitstreamSink>> sink = OpenRecordSink(
                stream.OutputPath, options.RawAnnexB, options.FrameRate);

            if (!sink.has_value())
            {
                std::println(stderr, "PlanetGenLoom: failed to open video sink '{}': {}",
                             stream.OutputPath.string(), video::ToString(sink.error()));
                return false;
            }

            stream.Sink = std::move(*sink);

            video::EncodeResult<std::unique_ptr<video::Encoder>> encoder = video::Encoder::Create(
                rhiSystem, resources, stream.Config, *stream.Sink);

            if (!encoder.has_value())
            {
                std::println(stderr, "PlanetGenLoom: Encoder::Create failed for '{}' on queue {}: {}",
                             stream.LayerName, queueIndex, video::ToString(encoder.error()));
                return false;
            }

            stream.Encoder = std::move(*encoder);
            stream.Info = stream.Encoder->Info();
            stream.Regions = MakeRecordConversionRegions(baseRecordConfig, streamIndex);
            stream.Conversion = video::Nv12ConversionDeclaration
            {
                .Nv12 = RecordNv12[static_cast<size_t>(streamIndex)],
                .Luma = RecordLuma[static_cast<size_t>(streamIndex)],
                .Chroma = RecordChroma[static_cast<size_t>(streamIndex)],
                .Policy = loom::RunPolicy::OnTrigger,
                .Regions = stream.Regions,
            };
        }

        const int32_t codedWidth = streams[0].Info.CodedWidth;
        const int32_t codedHeight = streams[0].Info.CodedHeight;

        for (const RecordStream& stream : streams)
        {
            if (stream.Info.CodedWidth != codedWidth || stream.Info.CodedHeight != codedHeight)
            {
                std::println(stderr, "PlanetGenLoom: encoder coded extent mismatch across streams");
                return false;
            }
        }

        PlanetRecordGraphConfig recordConfig = baseRecordConfig;
        recordConfig.CodedWidth = codedWidth;
        recordConfig.CodedHeight = codedHeight;

        const bool useBytes = !options.Words;
        const PlanetGraphConfig graphConfig
        {
            .HealpixOrder = options.Order,
            .PlateCount = initial.PlateCount,
            .MapWidth = 16u,
            .MapHeight = 16u,
            .UseByteCrustFlags = useBytes,
            .RenderOnTrigger = true,
            .InteractiveControl = true,
            .LiveMode = false,
            .EnableCapturePass = false,
            .EnableTelemetry = false,
            .EnableStateDump = false,
            .FrozenReferenceCrust = false,
            .Record = recordConfig,
        };

        loom::GraphBuilder builder{ "PlanetGen.RecordGraph", "PlanetLab" };
        ZeroCountersRecorder zeroRecorder;
        const PlanetGraphCallbacks graphCallbacks
        {
            .ZeroCounters = &zeroRecorder,
            .CaptureCallback = {},
            .UiCallback = {},
        };
        RegisterPlanetGraph(builder, graphConfig, graphCallbacks);

        loom::CollectingSink diagnostics;
        const loom::CompileInputs compileInputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
            .Capabilities = filter.Capabilities,
            .ForcedPaths = {},
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, compileInputs, diagnostics);

        if (!compiled.has_value())
        {
            std::println(stderr, "PlanetGenLoom: Compile failed for record graph");
            PrintRecordDiagnostics(diagnostics);
            return false;
        }

        const loom::RealizeInputs realizeInputs
        {
            .Resources = resources,
            .Device = device,
            .FrameSlots = 1,
            .Timestamps = options.Timestamps ? loom::PassTimestamps::On : loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::Off,
            .Sink = diagnostics,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            std::println(stderr, "PlanetGenLoom: Realize failed for record graph: {}", loom::ToString(realized.error()));
            PrintRecordDiagnostics(diagnostics);
            return false;
        }

        std::unique_ptr<loom::Graph> graph = std::move(*realized);

        for (const RecordStream& stream : streams)
        {
            video::SetNv12ConversionParams(*graph, *stream.Conversion);
        }

        PlanetGraphImports imports;
        const PlumeSystemState plumeState = options.PlumesEnabled
            ? PresetPlumes(options.Preset, initial.InitialTime, options.Seed)
            : EmptyPlumeSystem();
        ShapingState shapingState = ShapingStateForPreset(options.Shaping, static_cast<uint32_t>(options.Seed));
        shapingState.ErosionEnabled = options.ErosionEnabled;
        imports.RiftEnabled = options.RiftEnabled;

        const RenderMapView dummyMapView
        {
            .Mode = streams[0].Mode,
            .Projection = ShaderIndexToProjection(static_cast<int32_t>(options.Projection)),
        };

        bool ok = imports.SupplyAll(*graph, resources, initial, options.Dt, options.Order,
                                    graphConfig.MapWidth, graphConfig.MapHeight, dummyMapView,
                                    useBytes, plumeState, shapingState);

        std::vector<video::SourceSlot> slots(static_cast<size_t>(streamCount));

        // Graph::Ready() waits for every import (including the NV12 images), so supply the first frame's slots first.
        if (ok)
        {
            for (int32_t streamIndex = 0; streamIndex < streamCount; ++streamIndex)
            {
                const RecordStream& stream = streams[static_cast<size_t>(streamIndex)];
                slots[static_cast<size_t>(streamIndex)] = video::SupplyNextSource(
                    *graph, resources, *stream.Encoder, stream.Conversion->Nv12);
            }

            ok = WaitUntilGraphReady(*graph, resources);
        }

        const int32_t simPassCount = ExpectedSimulationPassCount(graphConfig);
        const int32_t panelCount = stacked ? 3 : 1;
        const int32_t recordPassCount = streamCount * panelCount * 2;
        const uint32_t recordEvery = std::max(options.RecordEvery, 1u);

        std::println("PlanetGenLoom Record: {} points (order {}), {} plates, {} steps (dt={} My), {}x{} ({}, {} stream(s) on {} NVENC queue(s)), every {} step(s), {} fps, QP={}, GOP={}",
                     initial.PointCount, options.Order, initial.PlateCount, options.Steps, options.Dt,
                     frameWidth, frameHeight, stacked ? "stacked" : "single", streamCount, encodeQueueCount,
                     recordEvery, options.FrameRate, options.ConstantQp, std::max(options.GopLength, 1));

        const auto recordCurrentFrame = [&](float time_my, bool supply_new_slots) -> bool
        {
            if (!graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
            {
                std::println(stderr, "PlanetGenLoom: timed out waiting for graphics frame slot before record");
                return false;
            }

            if (supply_new_slots)
            {
                for (int32_t streamIndex = 0; streamIndex < streamCount; ++streamIndex)
                {
                    const RecordStream& stream = streams[static_cast<size_t>(streamIndex)];
                    slots[static_cast<size_t>(streamIndex)] = video::SupplyNextSource(
                        *graph, resources, *stream.Encoder, stream.Conversion->Nv12);
                }

                if (!WaitUntilGraphReady(*graph, resources))
                {
                    return false;
                }
            }

            for (int32_t streamIndex = 0; streamIndex < streamCount; ++streamIndex)
            {
                const RecordStream& stream = streams[static_cast<size_t>(streamIndex)];
                SetRecordPanelParams(*graph, recordConfig, streamIndex, time_my, stream.Mode, options.Projection);
            }

            const int32_t triggered = TriggerRecordPasses(*graph, recordConfig);

            if (triggered != recordPassCount ||
                !TickUntilPassCount(*graph, resources, recordPassCount, options.FrameRate))
            {
                std::println(stderr, "PlanetGenLoom: record passes did not complete");
                return false;
            }

            const rhi::GpuWait graphDone = graph->LastSubmit();

            for (int32_t streamIndex = 0; streamIndex < streamCount; ++streamIndex)
            {
                RecordStream& stream = streams[static_cast<size_t>(streamIndex)];
                const video::EncodeError submitted = stream.Encoder->Submit(
                    slots[static_cast<size_t>(streamIndex)], graphDone);
                const video::EncodeError collected = submitted == video::EncodeError::Success
                    ? stream.Encoder->Collect()
                    : submitted;

                if (collected != video::EncodeError::Success)
                {
                    std::println(stderr, "PlanetGenLoom: encode failed on '{}' (queue {}): {}",
                                 stream.LayerName, stream.Config.QueueIndex, video::ToString(collected));
                    return false;
                }
            }

            return true;
        };

        const auto wallStart = std::chrono::steady_clock::now();
        int32_t framesRecorded = 0;

        if (ok)
        {
            TriggerInitialLiveView(*graph);
            // TriggerInitialLiveView: InitZeroCounters, InitTilePageTable, Owners
            ok = TickUntilPassCount(*graph, resources, 3, options.FrameRate);
        }

        if (ok)
        {
            ok = recordCurrentFrame(initial.InitialTime, false);

            if (ok)
            {
                ++framesRecorded;
            }
        }

        for (uint32_t step = 0u; ok && step < options.Steps; ++step)
        {
            if (!graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
            {
                std::println(stderr, "PlanetGenLoom: timed out waiting for graphics frame slot before step {}", step);
                ok = false;
                break;
            }

            const float stepTime = initial.InitialTime + static_cast<float>(step + 1u) * options.Dt;

            if (!imports.UpdateUniforms(resources, stepTime, graphConfig.MapWidth, graphConfig.MapHeight,
                                        dummyMapView, plumeState, shapingState))
            {
                ok = false;
                break;
            }

            TriggerSimulationStep(*graph);

            if (!TickUntilPassCount(*graph, resources, simPassCount, options.FrameRate))
            {
                std::println(stderr, "PlanetGenLoom: simulation step {} failed", step);
                ok = false;
                break;
            }

            const bool shouldRecord = ((step + 1u) % recordEvery == 0u) || (step + 1u == options.Steps);

            if (shouldRecord)
            {
                if (!recordCurrentFrame(stepTime, true))
                {
                    ok = false;
                    break;
                }

                ++framesRecorded;
            }
        }

        if (ok)
        {
            for (RecordStream& stream : streams)
            {
                const video::EncodeError finished = stream.Encoder->Finish(k_TimeoutNs);

                if (finished != video::EncodeError::Success)
                {
                    std::println(stderr, "PlanetGenLoom: Finish failed for '{}': {}",
                                 stream.LayerName, video::ToString(finished));
                    ok = false;
                }
            }
        }

        const double wallSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - wallStart).count();

        if (options.Explain && graph != nullptr)
        {
            std::println("=== ExplainLastTick ===\n{}", graph->ExplainLastTick());
        }

        // Shutdown order (required by Vulkan Video timeline waits):
        // 1. WaitForGpu on every encoder so every encode that waits on graph->Timeline() finishes.
        // 2. Destroy the graph so its plane views of the NV12 source images go first.
        // 3. Destroy imports, then encoders (which destroy the NV12 source images), then sinks.
        for (RecordStream& stream : streams)
        {
            if (stream.Encoder != nullptr)
            {
                stream.Statistics = stream.Encoder->Statistics();
                const video::EncodeError drained = stream.Encoder->WaitForGpu(k_TimeoutNs);

                if (drained != video::EncodeError::Success)
                {
                    std::println(stderr, "PlanetGenLoom: WaitForGpu failed for '{}': {}",
                                 stream.LayerName, video::ToString(drained));
                    ok = false;
                }
            }
        }

        if (graph != nullptr)
        {
            static_cast<void>(graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)));
            graph.reset();
        }

        imports.Destroy(resources);

        for (RecordStream& stream : streams)
        {
            stream.Encoder.reset();
        }

        if (!ok)
        {
            PrintMuxErrors(streams, options.RawAnnexB);
        }

        for (RecordStream& stream : streams)
        {
            stream.Sink.reset();
        }

        if (diagnostics.ErrorCount() != 0)
        {
            PrintRecordDiagnostics(diagnostics);
            ok = false;
        }

        if (ok && framesRecorded > 0)
        {
            double longestGpuMs = 0.0;
            double sumGpuMs = 0.0;

            for (const RecordStream& stream : streams)
            {
                const double bytesPerFrame = static_cast<double>(stream.Statistics.BitstreamBytes) / framesRecorded;
                const double bitrateKbps = bytesPerFrame * 8.0 * options.FrameRate / 1000.0;
                const double gpuMs = static_cast<double>(stream.Statistics.EncodeGpuNanoseconds) / 1.0e6 / framesRecorded;
                longestGpuMs = std::max(longestGpuMs, gpuMs);
                sumGpuMs += gpuMs;

                std::println("  [{:<9}] queue={} | coded {}x{} L{}.{} | {} frames | {:.1f} KB/f ({:.0f} kbit/s) | GPU {:.2f} ms/f -> {}",
                             stream.LayerName,
                             stream.Config.QueueIndex,
                             stream.Info.CodedWidth,
                             stream.Info.CodedHeight,
                             stream.Info.LevelTimesTen / 10,
                             stream.Info.LevelTimesTen % 10,
                             stream.Statistics.FramesCollected,
                             bytesPerFrame / 1024.0,
                             bitrateKbps,
                             gpuMs,
                             stream.OutputPath.string());
            }

            std::println("PlanetGenLoom Record: {} frame(s), {} stream(s) in {:.2f} s ({:.2f} ms/frame wall; max stream GPU {:.2f} ms/f, sum GPU {:.2f} ms/f)",
                         framesRecorded, streamCount, wallSeconds,
                         wallSeconds * 1000.0 / framesRecorded, longestGpuMs, sumGpuMs);
        }

        return ok;
    }

    namespace
    {
        std::string FormatDiagnosticValue(const loom::DiagnosticValue& value)
        {
            switch (value.Kind)
            {
            case loom::DiagnosticValueKind::None:
                return "-";
            case loom::DiagnosticValueKind::Text:
                return std::format("{}:{}", value.FieldName, value.Text);
            case loom::DiagnosticValueKind::Integer:
                return std::format("{}:{}", value.FieldName, value.Integer);
            case loom::DiagnosticValueKind::Real:
                return std::format("{}:{}", value.FieldName, value.Real);
            }

            return "-";
        }

        void PrintRecordDiagnostics(const loom::CollectingSink& sink)
        {
            for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
            {
                std::println(stderr,
                             "{}({}): {} {}: {} [pass='{}', resource='{}', binding='{}', expected={}, actual={}]",
                             diagnostic.Where.file_name(),
                             diagnostic.Where.line(),
                             loom::ToString(diagnostic.Code),
                             loom::ToString(diagnostic.Severity),
                             loom::SummaryOf(diagnostic.Code),
                             diagnostic.Pass.Name,
                             diagnostic.Resource.Name,
                             diagnostic.Binding,
                             FormatDiagnosticValue(diagnostic.Expected),
                             FormatDiagnosticValue(diagnostic.Actual));
            }
        }

        bool WaitUntilGraphReady(loom::Graph& graph, ResourceContext& resources)
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

            while (!graph.Ready())
            {
                if (std::chrono::steady_clock::now() > deadline)
                {
                    [[maybe_unused]] const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });
                    std::println(stderr, "PlanetGenLoom: record graph did not become ready in time\n{}",
                                 graph.ExplainLastTick());
                    return false;
                }

                const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
                resources.Tick(std::span{ &pending, 1u });
                std::this_thread::yield();
            }

            return true;
        }

        bool TickUntilPassCount(loom::Graph& graph,
                                ResourceContext& resources,
                                int32_t expected_passes,
                                int32_t frame_rate)
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);
            const double deltaSeconds = 1.0 / static_cast<double>(std::max(frame_rate, 1));

            while (std::chrono::steady_clock::now() < deadline)
            {
                const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
                resources.Tick(std::span{ &pending, 1u });

                const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ deltaSeconds });

                if (result.Status == loom::TickStatus::Submitted && result.Ran == expected_passes)
                {
                    return true;
                }

                if (result.Status == loom::TickStatus::Submitted && result.Ran != expected_passes)
                {
                    std::println(stderr, "PlanetGenLoom: record Tick ran {} passes, expected {}\n{}",
                                 result.Ran, expected_passes, graph.ExplainLastTick());
                    return false;
                }

                if (result.Status == loom::TickStatus::Failed ||
                    result.Status == loom::TickStatus::TargetNotReady ||
                    result.Status == loom::TickStatus::Invalid)
                {
                    std::println(stderr, "PlanetGenLoom: record Tick failed\n{}", graph.ExplainLastTick());
                    return false;
                }

                if (result.Status == loom::TickStatus::NoFrameSlot &&
                    !graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
                {
                    std::println(stderr, "PlanetGenLoom: timed out waiting for graphics frame slot");
                    return false;
                }

                std::this_thread::yield();
            }

            std::println(stderr, "PlanetGenLoom: timed out before Tick ran {} passes\n{}",
                         expected_passes, graph.ExplainLastTick());
            return false;
        }

        video::EncodeResult<std::unique_ptr<video::BitstreamSink>> OpenRecordSink(
            const std::filesystem::path& path,
            bool raw_annex_b,
            int32_t frame_rate)
        {
            if (raw_annex_b)
            {
                video::EncodeResult<std::unique_ptr<video::AnnexBFileSink>> file = video::AnnexBFileSink::Open(path);

                if (!file.has_value())
                {
                    return std::unexpected(file.error());
                }

                return std::unique_ptr<video::BitstreamSink>(std::move(*file));
            }

            video::EncodeResult<std::unique_ptr<video::FfmpegMuxSink>> muxer = video::FfmpegMuxSink::Open(
                path, frame_rate, 1);

            if (!muxer.has_value())
            {
                return std::unexpected(muxer.error());
            }

            return std::unique_ptr<video::BitstreamSink>(std::move(*muxer));
        }

        void PrintMuxErrors(std::span<const RecordStream> streams, bool raw_annex_b)
        {
            if (raw_annex_b)
            {
                return;
            }

            for (const RecordStream& stream : streams)
            {
                if (stream.Sink != nullptr)
                {
                    const std::string& errors = static_cast<const video::FfmpegMuxSink&>(*stream.Sink).FfmpegErrors();

                    if (!errors.empty())
                    {
                        std::println(stderr, "ffmpeg ({}): {}", stream.LayerName, errors);
                    }
                }
            }
        }
    }
}
