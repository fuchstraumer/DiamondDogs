#include "BitstreamSink.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceRequirements.hpp"
#include "DeviceStage.hpp"
#include "Encoder.hpp"
#include "EncoderConfig.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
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
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.host.hpp"
#include "SpineNeeds.hpp"
#include "VideoEncodeError.hpp"
#include "VideoEncodeLoom.hpp"
#include "VideoEncodeNeeds.hpp"
#include "process/ChildProcess.hpp"
#include "YCbCr.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// GPU video encode, headless, end to end. A Loom graph writes a synthetic RGB sequence (VideoEncodePatterns.slang)
// and converts it to NV12 with the module's pass (Nv12Conversion.slang); video::Encoder encodes HEVC on the video
// encode queue; the stream goes to an Annex-B file, ffmpeg muxes it with -c copy and decodes the MP4, and every decoded
// plane is compared with the CPU reference (color_math: BT.709 Y'CbCr, limited range, 2x2 box chroma). Each scenario
// passes at a PSNR floor per plane, with the stream tags that ffprobe reads, and with zero validation messages.
//
// ffmpeg and ffprobe run through foundation's ChildProcess, with no shell.
//
// Arguments: --scenario=<name> runs one scenario; --keep-files keeps the .h265, .mp4 and .yuv files; --no-encode boots
// without the video needs and expects Encoder::Create to fail with NoEncodeQueue (the fallback path).
// --quality-level=N, --qp=N and --queue=N override the config of every scenario that runs, for sweeps. --queue=N also
// puts every stream of a multi-stream scenario on queue N, the control that serializes them.

namespace
{
    namespace host = video_encode_test_shaders;
    using GenerateParams = host::VideoEncodePatterns::GeneratePatternCS::Params<host::CookProfile::Spirv>;
    using CookedConversionParams = host::Nv12Conversion::ConvertToNv12CS::Params<host::CookProfile::Spirv>;

    // the module's params struct is a GPU record: it must match what the cook reflected
    static_assert(sizeof(video::Nv12ConversionParams) == sizeof(CookedConversionParams));
    static_assert(alignof(video::Nv12ConversionParams) == alignof(CookedConversionParams));

    constexpr int32_t k_MaxRegions = 3;
    constexpr int32_t k_FrameSlots = 2;
    constexpr int32_t k_FramesInFlight = 3;
    constexpr int32_t k_FrameRate = 60;
    constexpr int32_t k_SquareSide = 192;
    constexpr uint64_t k_TimeoutNs = 10'000'000'000ull;
    constexpr double k_PeakCode = 255.0;

    constexpr int32_t k_MaxStreams = 2;
    constexpr int32_t k_MaxConversions = k_MaxStreams * k_MaxRegions;

    constexpr std::array<loom::ResourceKey<loom::Image>, k_MaxStreams> k_Nv12{ { { "VideoEncode.Nv12#0" }, { "VideoEncode.Nv12#1" } } };
    constexpr std::array<loom::ResourceKey<loom::Image>, k_MaxStreams> k_Luma{ { { "VideoEncode.Luma#0" }, { "VideoEncode.Luma#1" } } };
    constexpr std::array<loom::ResourceKey<loom::Image>, k_MaxStreams> k_Chroma{ { { "VideoEncode.Chroma#0" }, { "VideoEncode.Chroma#1" } } };

    constexpr std::array<loom::ResourceKey<loom::Image>, k_MaxRegions> k_Sources{ { { "VideoEncode.Source0" }, { "VideoEncode.Source1" }, { "VideoEncode.Source2" } } };
    constexpr std::array<loom::PassKey, k_MaxRegions> k_GeneratePasses{ { { "VideoEncode.Generate0" }, { "VideoEncode.Generate1" }, { "VideoEncode.Generate2" } } };
    constexpr std::array<loom::ParamsKey<GenerateParams>, k_MaxRegions> k_GenerateParams{ { { "VideoEncode.GenerateParams0" }, { "VideoEncode.GenerateParams1" }, { "VideoEncode.GenerateParams2" } } };
    // index: stream * k_MaxRegions + region
    constexpr std::array<loom::PassKey, k_MaxConversions> k_ConvertPasses
    {
        {
            { "VideoEncode.Convert0#0" }, { "VideoEncode.Convert1#0" }, { "VideoEncode.Convert2#0" },
            { "VideoEncode.Convert0#1" }, { "VideoEncode.Convert1#1" }, { "VideoEncode.Convert2#1" },
        }
    };
    constexpr std::array<loom::ParamsKey<video::Nv12ConversionParams>, k_MaxConversions> k_ConvertParams
    {
        {
            { "VideoEncode.ConvertParams0#0" }, { "VideoEncode.ConvertParams1#0" }, { "VideoEncode.ConvertParams2#0" },
            { "VideoEncode.ConvertParams0#1" }, { "VideoEncode.ConvertParams1#1" }, { "VideoEncode.ConvertParams2#1" },
        }
    };
    constexpr std::array<loom::AnchorKey, k_MaxConversions> k_Converted
    {
        {
            { "VideoEncode.Converted0#0" }, { "VideoEncode.Converted1#0" }, { "VideoEncode.Converted2#0" },
            { "VideoEncode.Converted0#1" }, { "VideoEncode.Converted1#1" }, { "VideoEncode.Converted2#1" },
        }
    };

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = VIDEO_ENCODE_TEST_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    /** One source image of a scenario, and where it goes in the coded picture. */
    struct SourceRegion
    {
        int32_t Width;
        int32_t Height;
        int32_t DestinationX;
        int32_t DestinationY;
        int32_t Pattern;
    };

    struct Scenario
    {
        std::string_view Name;
        int32_t Width;
        int32_t Height;
        int32_t Frames;
        video::GopStructure Gop;
        int32_t GopLength;
        video::RateControl Rate;
        int32_t ConstantQp;
        int32_t AverageBitrateKbps;
        int32_t MaximumBitrateKbps;
        std::span<const SourceRegion> Regions;
        // encoders that encode the same frames at once, one per encode queue
        int32_t Streams;
        double MinPsnr;
        // true: the encoder pipes the stream into ffmpeg (FfmpegMuxSink); false: an .h265 file, muxed after
        bool MuxWhileEncoding;
        // false: runs only when --scenario names it. vbr-1080p fails on the RTX 4080 (vkEndCommandBuffer returns
        // VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR at the first frame), and stays here as the repro
        bool InDefaultRun;
    };

    constexpr SourceRegion k_FullHd[]{ SourceRegion{ 1920, 1080, 0, 0, 0 } };
    // PlanetGen's stacked frame: the 4096 x 2048 map above the two 2048 x 2048 polar caps
    constexpr SourceRegion k_Stacked[]
    {
        SourceRegion{ 4096, 2048, 0, 0, 0 },
        SourceRegion{ 2048, 2048, 0, 2048, 1 },
        SourceRegion{ 2048, 2048, 2048, 2048, 2 },
    };

    constexpr Scenario k_Scenarios[]
    {
        Scenario{ "intra-1080p", 1920, 1080, 64, video::GopStructure::IntraOnly, 1, video::RateControl::ConstantQp, 20, 0, 0, k_FullHd, 1, 40.0, false, true },
        Scenario{ "stacked-4096", 4096, 4096, 8, video::GopStructure::IntraOnly, 1, video::RateControl::ConstantQp, 20, 0, 0, k_Stacked, 1, 40.0, false, true },
        // PlanetGen's three videos run on two encode queues: two streams of the stacked frame, one per queue
        Scenario{ "stacked-4096-two-queues", 4096, 4096, 16, video::GopStructure::IntraOnly, 1, video::RateControl::ConstantQp, 20, 0, 0, k_Stacked, 2, 40.0, false, true },
        Scenario{ "ip-1080p", 1920, 1080, 64, video::GopStructure::IntraPredicted, 30, video::RateControl::ConstantQp, 20, 0, 0, k_FullHd, 1, 40.0, true, true },
        Scenario{ "vbr-1080p", 1920, 1080, 120, video::GopStructure::IntraPredicted, 60, video::RateControl::VariableBitrate, 0, 4'000, 6'000, k_FullHd, 1, 34.0, false, false },
    };

    /** The decoded or reference planes of one frame, 4:2:0. */
    struct Planes
    {
        std::vector<uint8_t> Y;
        std::vector<uint8_t> U;
        std::vector<uint8_t> V;
    };

    struct PlaneErrors
    {
        double SquaredY{ 0.0 };
        double SquaredU{ 0.0 };
        double SquaredV{ 0.0 };
        int64_t SamplesY{ 0 };
        int64_t SamplesChroma{ 0 };
    };

    struct ScenarioReport
    {
        double PsnrY{ 0.0 };
        double PsnrU{ 0.0 };
        double PsnrV{ 0.0 };
        double BytesPerFrame{ 0.0 };
        double BitrateKbps{ 0.0 };
        double GpuEncodeMsPerFrame{ 0.0 };
        double WallMsPerFrame{ 0.0 };
        video::EncoderInfo Info{};
    };

    /** One encoder of a scenario and everything that it writes. The sink is declared before the encoder, so that
     *  the encoder, which writes to it, goes first. */
    struct StreamRun
    {
        int32_t Index{ 0 };
        std::filesystem::path StreamPath;
        std::filesystem::path MuxedPath;
        std::filesystem::path DecodedPath;
        video::EncoderConfig Config{};
        std::vector<video::ConversionRegion> Regions;
        // the keys have no default, so the declaration exists from OpenStream on
        std::optional<video::Nv12ConversionDeclaration> Conversion;
        std::unique_ptr<video::BitstreamSink> Sink;
        std::unique_ptr<video::Encoder> Encoder;
        video::EncoderInfo Info{};
        video::EncoderStatistics Statistics{};
    };

    struct Arguments
    {
        std::string_view Scenario;
        bool KeepFiles{ false };
        bool NoEncode{ false };
        // overrides of the scenario's config, for speed and quality sweeps
        std::optional<int32_t> QualityLevel;
        std::optional<int32_t> ConstantQp;
        std::optional<int32_t> QueueIndex;
    };

    [[nodiscard]] Arguments ParseArguments(std::span<char* const> arguments);
    [[nodiscard]] std::vector<bootstrap::Need> TestNeeds(bool with_video);
    [[nodiscard]] int32_t RunNoEncode(HeadlessBoot& boot);
    [[nodiscard]] int32_t RunScenario(HeadlessBoot& boot, const Scenario& scenario, const Arguments& arguments);
    [[nodiscard]] bool OpenStream(const Scenario& scenario, const Arguments& arguments, int32_t stream_index, StreamRun& stream);
    void PrintMuxErrors(const Scenario& scenario, std::span<const StreamRun> streams);
    [[nodiscard]] int32_t CheckStream(const Scenario& scenario, const Arguments& arguments, StreamRun& stream, double wall_seconds);
    [[nodiscard]] video::EncoderConfig ConfigOf(const Scenario& scenario, const Arguments& arguments, int32_t stream_index);
    [[nodiscard]] std::optional<int32_t> ParseInteger(std::string_view text);
    [[nodiscard]] std::vector<video::ConversionRegion> ConversionRegionsOf(const Scenario& scenario, int32_t stream_index);
    [[nodiscard]] std::unique_ptr<loom::Graph> BuildGraph(HeadlessBoot& boot, const Scenario& scenario, std::span<const StreamRun> streams,
                                                        loom::CollectingSink& sink);
    void PrintDiagnostics(const loom::CollectingSink& sink);
    [[nodiscard]] bool TickUntilAllRan(loom::Graph& graph, ResourceContext& resources, int32_t pass_count);
    [[nodiscard]] bool WaitUntilReady(loom::Graph& graph, const Scenario& scenario);
    [[nodiscard]] bool EncodeFrames(HeadlessBoot& boot, loom::Graph& graph, std::span<StreamRun> streams, const Scenario& scenario, double& wall_seconds);
    [[nodiscard]] std::optional<std::string> RunTool(std::string_view program_name, const std::vector<std::string>& arguments);
    [[nodiscard]] video::EncodeResult<std::unique_ptr<video::BitstreamSink>> OpenSink(const Scenario& scenario, const std::filesystem::path& stream_path,
                                                                                    const std::filesystem::path& muxed_path);
    [[nodiscard]] int32_t CheckStreamTags(const std::string& text, const Scenario& scenario);
    [[nodiscard]] int32_t CompareDecoded(const std::filesystem::path& yuv_path, const Scenario& scenario, ScenarioReport& report);
    [[nodiscard]] Planes ReferenceFrame(const Scenario& scenario, int32_t frame);
    [[nodiscard]] int32_t PatternByte(int32_t t) noexcept;
    [[nodiscard]] std::array<uint8_t, 3> PatternRgb(int32_t x, int32_t y, int32_t frame, int32_t pattern, int32_t width, int32_t height) noexcept;
    [[nodiscard]] uint8_t QuantizeCode(double code) noexcept;
    void Accumulate(const Planes& decoded, const Planes& reference, PlaneErrors& errors) noexcept;
    [[nodiscard]] double PsnrOf(double squared_error, int64_t samples) noexcept;
    void RemoveFiles(std::span<const std::filesystem::path> paths);
}

int main(int argc, char* argv[])
{
    const std::span<char* const> argumentSpan{ argv, static_cast<size_t>(argc) };
    const Arguments arguments = ParseArguments(argumentSpan);

    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
        .ApplicationName = "VideoEncodeTest",
    };

    const std::vector<bootstrap::Need> needs = TestNeeds(!arguments.NoEncode);
    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot, argumentSpan, k_Bundles, needs, config))
    {
        return 1;
    }

    if (arguments.NoEncode)
    {
        return RunNoEncode(boot);
    }

    int32_t failures = 0;
    int32_t ran = 0;

    for (const Scenario& scenario : k_Scenarios)
    {
        const bool chosen = arguments.Scenario.empty() ? scenario.InDefaultRun : arguments.Scenario == scenario.Name;

        if (!chosen)
        {
            continue;
        }

        failures += RunScenario(boot, scenario, arguments);
        ++ran;
    }

    if (ran == 0)
    {
        std::cerr << std::format("VideoEncodeTest: no scenario is named '{}'\n", arguments.Scenario);
        return 1;
    }

    if (failures != 0)
    {
        std::cerr << std::format("VideoEncodeTest: {} failure(s)\n", failures);
        return 1;
    }

    std::cout << std::format("VideoEncodeTest: {} scenario(s) encoded on the GPU, decoded by ffmpeg, and matched the CPU reference\n", ran);
    return 0;
}

namespace
{
    Arguments ParseArguments(std::span<char* const> arguments)
    {
        constexpr std::string_view k_ScenarioPrefix{ "--scenario=" };
        Arguments parsed{};

        for (const char* argument : arguments.subspan(1))
        {
            const std::string_view text{ argument };

            if (text.starts_with(k_ScenarioPrefix))
            {
                parsed.Scenario = text.substr(k_ScenarioPrefix.size());
            }
            else if (text == "--keep-files")
            {
                parsed.KeepFiles = true;
            }
            else if (text == "--no-encode")
            {
                parsed.NoEncode = true;
            }
            else if (text.starts_with("--quality-level="))
            {
                parsed.QualityLevel = ParseInteger(text.substr(text.find('=') + 1));
            }
            else if (text.starts_with("--qp="))
            {
                parsed.ConstantQp = ParseInteger(text.substr(text.find('=') + 1));
            }
            else if (text.starts_with("--queue="))
            {
                parsed.QueueIndex = ParseInteger(text.substr(text.find('=') + 1));
            }

        }

        return parsed;
    }

    std::vector<bootstrap::Need> TestNeeds(bool with_video)
    {
        std::vector<bootstrap::Need> needs;
        needs.append_range(bootstrap::ShaderObjectNeeds());

        if (with_video)
        {
            needs.append_range(video::VideoEncodeNeeds());
        }
        else
        {
            // the pattern pass writes rgba8 storage, which needs no extended format; the conversion is never built
            needs.push_back(bootstrap::Need{ .Name = "VkPhysicalDeviceFeatures.shaderStorageImageExtendedFormats", .Kind = bootstrap::NeedKind::DeviceFeature, .Level = bootstrap::NeedLevel::Wanted });
        }

        return needs;
    }

    int32_t RunNoEncode(HeadlessBoot& boot)
    {
        video::EncodeResult<std::unique_ptr<video::AnnexBFileSink>> sink = video::AnnexBFileSink::Open("VideoEncodeTest_no-encode.h265");

        if (!sink.has_value())
        {
            std::cerr << "no-encode: the sink did not open\n";
            return 1;
        }

        const Scenario& scenario = k_Scenarios[0];
        const video::EncodeResult<std::unique_ptr<video::Encoder>> encoder = video::Encoder::Create(boot.Device.Rhi(), boot.Gpu.Resources(), ConfigOf(scenario, Arguments{}, 0), **sink);
        sink->reset();
        std::filesystem::remove("VideoEncodeTest_no-encode.h265");

        if (encoder.has_value() || encoder.error() != video::EncodeError::NoEncodeQueue)
        {
            std::cerr << std::format("no-encode: Encoder::Create returned {}, expected NoEncodeQueue\n",
                                     encoder.has_value() ? "an encoder" : video::ToString(encoder.error()));
            return 1;
        }

        std::cout << "VideoEncodeTest: with the video needs declined, Encoder::Create fails with NoEncodeQueue\n";
        return 0;
    }

    int32_t RunScenario(HeadlessBoot& boot, const Scenario& scenario, const Arguments& arguments)
    {
        std::cout << std::format("{}: {} x {}, {} frames, {} region(s), {} stream(s), {}\n", scenario.Name, scenario.Width, scenario.Height, scenario.Frames,
                                 scenario.Regions.size(), scenario.Streams, scenario.MuxWhileEncoding ? "muxed by ffmpeg while encoding" : "an .h265 file, muxed after");

        std::vector<StreamRun> streams(static_cast<size_t>(scenario.Streams));
        double wallSeconds = 0.0;

        for (auto&& [index, stream] : std::views::enumerate(streams))
        {
            if (!OpenStream(scenario, arguments, static_cast<int32_t>(index), stream))
            {
                return 1;
            }

        }

        {
            ResourceContext& resources = boot.Gpu.Resources();

            for (StreamRun& stream : streams)
            {
                video::EncodeResult<std::unique_ptr<video::Encoder>> encoder = video::Encoder::Create(boot.Device.Rhi(), resources, stream.Config, *stream.Sink);

                if (!encoder.has_value())
                {
                    std::cerr << std::format("{}: Encoder::Create failed on queue {}: {}\n", scenario.Name, stream.Config.QueueIndex, video::ToString(encoder.error()));
                    return 1;
                }

                stream.Encoder = std::move(*encoder);
                stream.Info = stream.Encoder->Info();
            }

            loom::CollectingSink diagnostics;
            std::unique_ptr<loom::Graph> graph = BuildGraph(boot, scenario, streams, diagnostics);

            if (!graph)
            {
                return 1;
            }

            for (const StreamRun& stream : streams)
            {
                video::SetNv12ConversionParams(*graph, *stream.Conversion);
            }

            const bool encoded = EncodeFrames(boot, *graph, streams, scenario, wallSeconds);
            int32_t drainFailures = 0;

            // the encodes wait on the graph's timeline, so they end before the graph; the graph's views of the source
            // images go before the encoders destroy the images
            for (StreamRun& stream : streams)
            {
                stream.Statistics = stream.Encoder->Statistics();
                drainFailures += stream.Encoder->WaitForGpu(k_TimeoutNs) == video::EncodeError::Success ? 0 : 1;
            }

            graph.reset();

            if (drainFailures != 0)
            {
                std::cerr << std::format("{}: an encoder's GPU work did not end\n", scenario.Name);
                return 1;
            }

            if (diagnostics.ErrorCount() != 0)
            {
                PrintDiagnostics(diagnostics);
                return 1;
            }

            if (!encoded)
            {
                std::cerr << std::format("{}: encoding failed\n", scenario.Name);
                PrintMuxErrors(scenario, streams);
                return 1;
            }

            for (StreamRun& stream : streams)
            {
                stream.Encoder.reset();
            }

        }

        int32_t failures = 0;

        for (StreamRun& stream : streams)
        {
            failures += CheckStream(scenario, arguments, stream, wallSeconds);
        }

        // with more than one stream, the streams overlap when the wall time is near one stream's GPU time
        if (scenario.Streams > 1)
        {
            const auto gpuMs = [&scenario](const StreamRun& stream) { return static_cast<double>(stream.Statistics.EncodeGpuNanoseconds) / 1.0e6 / scenario.Frames; };
            const double longest = std::ranges::max(streams | std::views::transform(gpuMs));
            const double sum = std::ranges::fold_left(streams | std::views::transform(gpuMs), 0.0, std::plus<>{});
            std::cout << std::format("{}: {} streams, wall {:.3f} ms per frame; one stream's GPU time {:.3f} ms, all streams' sum {:.3f} ms\n", scenario.Name,
                                     scenario.Streams, wallSeconds * 1000.0 / scenario.Frames, longest, sum);
        }

        return failures;
    }

    bool OpenStream(const Scenario& scenario, const Arguments& arguments, int32_t stream_index, StreamRun& stream)
    {
        const std::string suffix = scenario.Streams > 1 ? std::format("_{}", stream_index) : std::string{};
        stream.Index = stream_index;
        stream.StreamPath = std::format("VideoEncodeTest_{}{}.h265", scenario.Name, suffix);
        stream.MuxedPath = std::format("VideoEncodeTest_{}{}.mp4", scenario.Name, suffix);
        stream.DecodedPath = std::format("VideoEncodeTest_{}{}.yuv", scenario.Name, suffix);
        stream.Config = ConfigOf(scenario, arguments, stream_index);
        stream.Regions = ConversionRegionsOf(scenario, stream_index);
        stream.Conversion = video::Nv12ConversionDeclaration
        {
            .Nv12 = k_Nv12[stream_index],
            .Luma = k_Luma[stream_index],
            .Chroma = k_Chroma[stream_index],
            .Policy = loom::RunPolicy::EveryFrame,
            .Regions = stream.Regions,
        };

        video::EncodeResult<std::unique_ptr<video::BitstreamSink>> sink = OpenSink(scenario, stream.StreamPath, stream.MuxedPath);

        if (!sink.has_value())
        {
            std::cerr << std::format("{}: the sink of stream {} did not open\n", scenario.Name, stream_index);
            return false;
        }

        stream.Sink = std::move(*sink);
        return true;
    }

    void PrintMuxErrors(const Scenario& scenario, std::span<const StreamRun> streams)
    {
        if (!scenario.MuxWhileEncoding)
        {
            return;
        }

        for (const StreamRun& stream : streams)
        {
            std::cerr << static_cast<const video::FfmpegMuxSink&>(*stream.Sink).FfmpegErrors();
        }

    }

    int32_t CheckStream(const Scenario& scenario, const Arguments& arguments, StreamRun& stream, double wall_seconds)
    {
        const std::string name = scenario.Streams > 1 ? std::format("{} stream {}", scenario.Name, stream.Index) : std::string{ scenario.Name };
        const std::array<std::filesystem::path, 3> paths{ stream.StreamPath, stream.MuxedPath, stream.DecodedPath };
        const video::EncoderStatistics& statistics = stream.Statistics;
        const video::EncoderInfo& info = stream.Info;

        // closing the sink finishes the file; a mux sink waits for ffmpeg
        stream.Sink.reset();

        if (statistics.FramesCollected != scenario.Frames)
        {
            std::cerr << std::format("{}: {} frames collected, expected {}\n", name, statistics.FramesCollected, scenario.Frames);
            return 1;
        }

        const std::string rate = std::format("{}", k_FrameRate);
        const std::vector<std::string> mux{ "-v", "error", "-y", "-framerate", rate, "-i", stream.StreamPath.string(), "-c", "copy", stream.MuxedPath.string() };
        const std::vector<std::string> probe
        {
            "-v", "error", "-select_streams", "v:0", "-count_frames", "-show_entries",
            "stream=width,height,color_primaries,color_transfer,color_space,color_range,nb_read_frames", "-of", "default=nw=1", stream.MuxedPath.string(),
        };
        const std::vector<std::string> decode{ "-v", "error", "-y", "-i", stream.MuxedPath.string(), "-f", "rawvideo", "-pix_fmt", "yuv420p", stream.DecodedPath.string() };

        if (!scenario.MuxWhileEncoding && !RunTool("ffmpeg", mux).has_value())
        {
            return 1;
        }

        const std::optional<std::string> probed = RunTool("ffprobe", probe);

        if (!probed.has_value() || !RunTool("ffmpeg", decode).has_value())
        {
            return 1;
        }

        ScenarioReport report{};
        int32_t failures = CheckStreamTags(*probed, scenario);
        failures += CompareDecoded(stream.DecodedPath, scenario, report);

        report.BytesPerFrame = static_cast<double>(statistics.BitstreamBytes) / scenario.Frames;
        report.BitrateKbps = report.BytesPerFrame * 8.0 * k_FrameRate / 1000.0;
        report.GpuEncodeMsPerFrame = static_cast<double>(statistics.EncodeGpuNanoseconds) / 1.0e6 / scenario.Frames;
        report.WallMsPerFrame = wall_seconds * 1000.0 / scenario.Frames;

        std::cout << std::format("{}: quality level {} of {}, QP {}, queue {}\n", name, stream.Config.QualityLevel, info.QualityLevelCount,
                                 stream.Config.ConstantQp, stream.Config.QueueIndex);
        std::cout << std::format("{}: coded {} x {}, CTB {}, level {}.{}, parameter sets overridden: {}, parameter set bytes {}\n", name,
                                 info.CodedWidth, info.CodedHeight, info.CtbSize, info.LevelTimesTen / 10, info.LevelTimesTen % 10,
                                 info.ParameterSetsOverridden, statistics.ParameterSetBytes);
        std::cout << std::format("{}: PSNR Y {:.2f} dB, Cb {:.2f} dB, Cr {:.2f} dB (floor {:.1f}); {:.0f} bytes per frame, {:.0f} kbit/s at {} fps\n",
                                 name, report.PsnrY, report.PsnrU, report.PsnrV, scenario.MinPsnr, report.BytesPerFrame, report.BitrateKbps, k_FrameRate);
        std::cout << std::format("{}: GPU encode {:.3f} ms per frame (timestamps: {}); wall {:.3f} ms per frame, graph and encode\n", name,
                                 report.GpuEncodeMsPerFrame, info.HasGpuTimes, report.WallMsPerFrame);

        const bool vbr = scenario.Rate == video::RateControl::VariableBitrate;

        if (vbr && report.BitrateKbps > scenario.MaximumBitrateKbps * 1.1)
        {
            std::cerr << std::format("{}: {:.0f} kbit/s is above the {} kbit/s maximum\n", name, report.BitrateKbps, scenario.MaximumBitrateKbps);
            ++failures;
        }

        if (!arguments.KeepFiles)
        {
            RemoveFiles(paths);
        }

        return failures;
    }

    // stream s runs on encode queue s, so that the streams can use both encode engines; --queue=N puts every stream on
    // queue N, which is the control that serializes them
    video::EncoderConfig ConfigOf(const Scenario& scenario, const Arguments& arguments, int32_t stream_index)
    {
        video::EncoderConfig config
        {
            .Codec = video::VideoCodec::Hevc,
            .Width = scenario.Width,
            .Height = scenario.Height,
            .FrameRateNumerator = k_FrameRate,
            .FrameRateDenominator = 1,
            .Gop = scenario.Gop,
            .GopLength = scenario.GopLength,
            .Rate = scenario.Rate,
            .ConstantQp = scenario.ConstantQp,
            .AverageBitrateKbps = scenario.AverageBitrateKbps,
            .MaximumBitrateKbps = scenario.MaximumBitrateKbps,
            .QualityLevel = 0,
            .Transfer = video::StreamTransfer::Srgb,
            .FramesInFlight = k_FramesInFlight,
            .QueueIndex = stream_index,
        };

        config.QualityLevel = arguments.QualityLevel.value_or(config.QualityLevel);
        config.ConstantQp = arguments.ConstantQp.value_or(config.ConstantQp);
        config.QueueIndex = arguments.QueueIndex.value_or(config.QueueIndex);
        return config;
    }

    std::optional<int32_t> ParseInteger(std::string_view text)
    {
        int32_t value = 0;
        const std::from_chars_result parsed = std::from_chars(text.data(), text.data() + text.size(), value);

        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
        {
            return std::nullopt;
        }

        return value;
    }

    std::vector<video::ConversionRegion> ConversionRegionsOf(const Scenario& scenario, int32_t stream_index)
    {
        std::vector<video::ConversionRegion> regions;

        for (auto&& [index, region] : std::views::enumerate(scenario.Regions))
        {
            const size_t key = static_cast<size_t>(stream_index * k_MaxRegions + index);
            regions.push_back(video::ConversionRegion
            {
                .Source = k_Sources[index],
                .Pass = k_ConvertPasses[key],
                .Params = k_ConvertParams[key],
                .Written = k_Converted[key],
                .SourceX = 0,
                .SourceY = 0,
                .DestinationX = region.DestinationX,
                .DestinationY = region.DestinationY,
                .Width = region.Width,
                .Height = region.Height,
                .Encoding = video::SourceEncoding::Encoded,
            });
        }

        return regions;
    }

    std::unique_ptr<loom::Graph> BuildGraph(HeadlessBoot& boot, const Scenario& scenario, std::span<const StreamRun> streams, loom::CollectingSink& sink)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        loom::GraphBuilder builder{ "VideoEncode.Graph", "VideoEncode.Shaders" };

        for (auto&& [index, region] : std::views::enumerate(scenario.Regions))
        {
            builder.Declare(loom::ImageDeclaration
            {
                .Key = k_Sources[index],
                .Lifetime = loom::ResourceLifetime::Persistent,
                .Format = lodestone::TextureFormat::RGBA8Unorm,
                .Extent = loom::ExtentSource::Fixed(region.Width, region.Height, 1),
                .Mips = loom::MipSource::One(),
                .Layers = loom::LayerSource::Fixed(1),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });

            const loom::ResourceKey<loom::Image> source = k_Sources[index];
            const loom::ParamsKey<GenerateParams> params = k_GenerateParams[index];
            const auto buildGenerate = [source, params](loom::DispatchBuilder& pass)
            {
                pass.Shader("VideoEncodePatterns", "GeneratePatternCS");
                pass.Bind("Pattern", source, loom::AccessModifier::WriteOnly);
                pass.Params(params);
                pass.DispatchThreadsOver(source);
            };

            builder.AddDispatch(k_GeneratePasses[index], loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildGenerate);
        }

        // every stream converts the same sources into its own NV12 import
        for (const StreamRun& stream : streams)
        {
            const video::EncodeError declared = video::DeclareNv12Conversion(builder, *stream.Conversion, stream.Info.CodedWidth, stream.Info.CodedHeight);

            if (declared != video::EncodeError::Success)
            {
                std::cerr << std::format("{}: DeclareNv12Conversion failed: {}\n", scenario.Name, video::ToString(declared));
                return nullptr;
            }

        }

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
            std::cerr << std::format("{}: Compile failed\n", scenario.Name);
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
            std::cerr << std::format("{}: Realize refused the graph: {}\n", scenario.Name, loom::ToString(realized.error()));
            return nullptr;
        }

        return std::move(*realized);
    }

    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("{} {}: {} (pass '{}', resource '{}')\n", loom::ToString(diagnostic.Code), loom::ToString(diagnostic.Severity),
                                     loom::SummaryOf(diagnostic.Code), diagnostic.Pass.Name, diagnostic.Resource.Name);
        }

    }

    // Ticks until a submitted frame ran every pass. A new supply makes the plane views again, and the passes skip until
    // the views exist, so a frame can take more than one Tick.
    bool TickUntilAllRan(loom::Graph& graph, ResourceContext& resources, int32_t pass_count)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (std::chrono::steady_clock::now() < deadline)
        {
            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });

            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / k_FrameRate });

            if (result.Status == loom::TickStatus::Submitted && result.Ran == pass_count)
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

    bool WaitUntilReady(loom::Graph& graph, const Scenario& scenario)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (!graph.Ready())
        {
            if (std::chrono::steady_clock::now() > deadline)
            {
                // a Tick reports a pipeline that failed to compile (LM705) to the sink
                [[maybe_unused]] const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / k_FrameRate });
                std::cerr << std::format("{}: the graph was not ready in time\n", scenario.Name) << graph.ExplainLastTick();
                return false;
            }

            std::this_thread::yield();
        }

        return true;
    }

    bool EncodeFrames(HeadlessBoot& boot, loom::Graph& graph, std::span<StreamRun> streams, const Scenario& scenario, double& wall_seconds)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        const int32_t regionCount = static_cast<int32_t>(scenario.Regions.size());
        const int32_t passCount = regionCount + regionCount * static_cast<int32_t>(streams.size());
        std::vector<video::SourceSlot> slots(streams.size());

        const auto start = std::chrono::steady_clock::now();

        for (int32_t frame = 0; frame < scenario.Frames; ++frame)
        {
            for (auto&& [stream, slot] : std::views::zip(streams, slots))
            {
                slot = video::SupplyNextSource(graph, resources, *stream.Encoder, stream.Conversion->Nv12);
            }

            for (auto&& [index, region] : std::views::enumerate(scenario.Regions))
            {
                graph.Set(k_GenerateParams[index], GenerateParams{ .frame = frame, .pattern = region.Pattern });
            }

            // Ready also waits for the imports, so the first frame's supply comes before it
            if (frame == 0 && !WaitUntilReady(graph, scenario))
            {
                return false;
            }

            if (!TickUntilAllRan(graph, resources, passCount))
            {
                return false;
            }

            // one graph submit wrote every stream's source; each encoder waits on it on its own queue
            for (auto&& [stream, slot] : std::views::zip(streams, slots))
            {
                const video::EncodeError submitted = stream.Encoder->Submit(slot, graph.LastSubmit());
                const video::EncodeError collected = submitted == video::EncodeError::Success ? stream.Encoder->Collect() : submitted;

                if (collected != video::EncodeError::Success)
                {
                    std::cerr << std::format("{}: frame {}, queue {}: {}\n", scenario.Name, frame, stream.Config.QueueIndex, video::ToString(collected));
                    return false;
                }

            }

        }

        // the time to the last encode's end: Finish waits for it, and then collects
        int32_t finishFailures = 0;

        for (StreamRun& stream : streams)
        {
            finishFailures += stream.Encoder->Finish(k_TimeoutNs) == video::EncodeError::Success ? 0 : 1;
        }

        wall_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        return finishFailures == 0;
    }

    // runs a tool from PATH, with no shell, and returns its stdout. Prints its stderr when it fails
    std::optional<std::string> RunTool(std::string_view program_name, const std::vector<std::string>& arguments)
    {
        const std::expected<std::filesystem::path, foundation::process::ProcessResult> program = foundation::process::FindOnPath(program_name);

        if (!program.has_value())
        {
            std::cerr << std::format("{} is not on PATH\n", program_name);
            return std::nullopt;
        }

        const foundation::process::ChildProcessDescription description
        {
            .Program = *program,
            .Arguments = arguments,
            .WorkingDirectory = {},
            .Stdin = foundation::process::StdinMode::Empty,
            .Stdout = foundation::process::OutputMode::Capture,
            .Stderr = foundation::process::OutputMode::Capture,
        };

        std::expected<foundation::process::ChildProcess, foundation::process::ProcessResult> started = foundation::process::ChildProcess::Start(description);

        if (!started.has_value())
        {
            std::cerr << std::format("{} did not start: {}\n", program_name, foundation::process::ToString(started.error()));
            return std::nullopt;
        }

        const std::expected<foundation::process::ChildExit, foundation::process::ProcessResult> exit = started->Wait();

        if (!exit.has_value() || exit->ExitCode != 0)
        {
            std::cerr << std::format("{} failed (exit {}): {}\n", program_name, exit.has_value() ? exit->ExitCode : -1,
                                     exit.has_value() ? exit->Stderr.Bytes : std::string{});
            return std::nullopt;
        }

        return exit->Stdout.Bytes;
    }

    video::EncodeResult<std::unique_ptr<video::BitstreamSink>> OpenSink(const Scenario& scenario, const std::filesystem::path& stream_path,
                                                                      const std::filesystem::path& muxed_path)
    {
        if (scenario.MuxWhileEncoding)
        {
            video::EncodeResult<std::unique_ptr<video::FfmpegMuxSink>> muxer = video::FfmpegMuxSink::Open(muxed_path, k_FrameRate, 1);

            if (!muxer.has_value())
            {
                return std::unexpected(muxer.error());
            }

            return std::unique_ptr<video::BitstreamSink>(std::move(*muxer));
        }

        video::EncodeResult<std::unique_ptr<video::AnnexBFileSink>> file = video::AnnexBFileSink::Open(stream_path);

        if (!file.has_value())
        {
            return std::unexpected(file.error());
        }

        return std::unique_ptr<video::BitstreamSink>(std::move(*file));
    }

    int32_t CheckStreamTags(const std::string& text, const Scenario& scenario)
    {
        const std::array<std::string, 7> expected
        {
            std::format("width={}", scenario.Width),
            std::format("height={}", scenario.Height),
            std::string{ "color_range=tv" },
            std::string{ "color_space=bt709" },
            std::string{ "color_transfer=iec61966-2-1" },
            std::string{ "color_primaries=bt709" },
            std::format("nb_read_frames={}", scenario.Frames),
        };

        int32_t failures = 0;

        for (const std::string& line : expected)
        {
            if (text.find(line) == std::string::npos)
            {
                std::cerr << std::format("{}: ffprobe did not report '{}'. It reported:\n{}\n", scenario.Name, line, text);
                ++failures;
            }

        }

        return failures;
    }

    int32_t CompareDecoded(const std::filesystem::path& yuv_path, const Scenario& scenario, ScenarioReport& report)
    {
        const size_t lumaBytes = static_cast<size_t>(scenario.Width) * static_cast<size_t>(scenario.Height);
        const size_t chromaBytes = lumaBytes / 4u;
        const size_t frameBytes = lumaBytes + 2u * chromaBytes;

        std::ifstream file(yuv_path, std::ios::binary);
        file.seekg(0, std::ios::end);
        const size_t fileBytes = static_cast<size_t>(file.tellg());
        file.seekg(0, std::ios::beg);

        if (fileBytes != frameBytes * static_cast<size_t>(scenario.Frames))
        {
            std::cerr << std::format("{}: the decoded file has {} bytes, expected {}\n", scenario.Name, fileBytes, frameBytes * scenario.Frames);
            return 1;
        }

        PlaneErrors errors{};
        Planes decoded{ std::vector<uint8_t>(lumaBytes), std::vector<uint8_t>(chromaBytes), std::vector<uint8_t>(chromaBytes) };

        for (int32_t frame = 0; frame < scenario.Frames; ++frame)
        {
            file.read(reinterpret_cast<char*>(decoded.Y.data()), static_cast<std::streamsize>(lumaBytes));
            file.read(reinterpret_cast<char*>(decoded.U.data()), static_cast<std::streamsize>(chromaBytes));
            file.read(reinterpret_cast<char*>(decoded.V.data()), static_cast<std::streamsize>(chromaBytes));
            Accumulate(decoded, ReferenceFrame(scenario, frame), errors);
        }

        report.PsnrY = PsnrOf(errors.SquaredY, errors.SamplesY);
        report.PsnrU = PsnrOf(errors.SquaredU, errors.SamplesChroma);
        report.PsnrV = PsnrOf(errors.SquaredV, errors.SamplesChroma);

        const bool passed = report.PsnrY >= scenario.MinPsnr && report.PsnrU >= scenario.MinPsnr && report.PsnrV >= scenario.MinPsnr;

        if (!passed)
        {
            std::cerr << std::format("{}: a plane is below the {:.1f} dB floor\n", scenario.Name, scenario.MinPsnr);
        }

        return passed ? 0 : 1;
    }

    // the CPU reference of the whole conversion, in double: R'G'B' bytes, BT.709 Y'CbCr, limited range codes, and the
    // 2x2 average of Cb and Cr for each chroma sample
    Planes ReferenceFrame(const Scenario& scenario, int32_t frame)
    {
        const int32_t width = scenario.Width;
        const int32_t height = scenario.Height;
        const int32_t chromaWidth = width / 2;
        Planes planes
        {
            std::vector<uint8_t>(static_cast<size_t>(width) * height),
            std::vector<uint8_t>(static_cast<size_t>(chromaWidth) * (height / 2)),
            std::vector<uint8_t>(static_cast<size_t>(chromaWidth) * (height / 2)),
        };

        for (const SourceRegion& region : scenario.Regions)
        {
            for (int32_t blockY = 0; blockY < region.Height / 2; ++blockY)
            {
                for (int32_t blockX = 0; blockX < region.Width / 2; ++blockX)
                {
                    color::Vec3d sum{};

                    for (int32_t offset = 0; offset < 4; ++offset)
                    {
                        const int32_t sourceX = blockX * 2 + (offset & 1);
                        const int32_t sourceY = blockY * 2 + (offset >> 1);
                        const std::array<uint8_t, 3> rgb = PatternRgb(sourceX, sourceY, frame, region.Pattern, region.Width, region.Height);
                        const color::Vec3d rgbPrime{ rgb[0] / k_PeakCode, rgb[1] / k_PeakCode, rgb[2] / k_PeakCode };
                        const color::Vec3d ycbcr = color::RgbToYCbCr(color::Bt709Weights, rgbPrime);
                        const size_t lumaIndex = static_cast<size_t>(region.DestinationY + sourceY) * width + (region.DestinationX + sourceX);
                        planes.Y[lumaIndex] = QuantizeCode(color::YCbCrToLimitedRange8(ycbcr).X);
                        sum = color::Vec3d{ sum.X + ycbcr.X, sum.Y + ycbcr.Y, sum.Z + ycbcr.Z };
                    }

                    const color::Vec3d codes = color::YCbCrToLimitedRange8(color::Vec3d{ sum.X / 4.0, sum.Y / 4.0, sum.Z / 4.0 });
                    const size_t chromaIndex = static_cast<size_t>(region.DestinationY / 2 + blockY) * chromaWidth + (region.DestinationX / 2 + blockX);
                    planes.U[chromaIndex] = QuantizeCode(codes.Y);
                    planes.V[chromaIndex] = QuantizeCode(codes.Z);
                }

            }

        }

        return planes;
    }

    int32_t PatternByte(int32_t t) noexcept
    {
        return std::min(std::abs((t & 511) - 256), 255);
    }

    std::array<uint8_t, 3> PatternRgb(int32_t x, int32_t y, int32_t frame, int32_t pattern, int32_t width, int32_t height) noexcept
    {
        const int32_t squareX = (frame * 8 + 300 * pattern) % (width - k_SquareSide);
        const int32_t squareY = (frame * 5 + 200 * pattern) % (height - k_SquareSide);
        const bool inSquare = x >= squareX && x < squareX + k_SquareSide && y >= squareY && y < squareY + k_SquareSide;

        if (inSquare)
        {
            return std::array<uint8_t, 3>{ 235u, 40u, 70u };
        }

        return std::array<uint8_t, 3>
        {
            static_cast<uint8_t>(PatternByte(x + 2 * frame + 97 * pattern)),
            static_cast<uint8_t>(PatternByte(y + 3 * frame + 41 * pattern)),
            static_cast<uint8_t>(PatternByte(((x + y) >> 1) + 5 * frame + 13 * pattern)),
        };
    }

    uint8_t QuantizeCode(double code) noexcept
    {
        return static_cast<uint8_t>(std::clamp(std::round(code), 0.0, k_PeakCode));
    }

    void Accumulate(const Planes& decoded, const Planes& reference, PlaneErrors& errors) noexcept
    {
        const auto squaredError = [](std::span<const uint8_t> left, std::span<const uint8_t> right)
        {
            double sum = 0.0;

            for (size_t index = 0; index < left.size(); ++index)
            {
                const double difference = static_cast<double>(left[index]) - static_cast<double>(right[index]);
                sum += difference * difference;
            }

            return sum;
        };

        errors.SquaredY += squaredError(decoded.Y, reference.Y);
        errors.SquaredU += squaredError(decoded.U, reference.U);
        errors.SquaredV += squaredError(decoded.V, reference.V);
        errors.SamplesY += std::ssize(decoded.Y);
        errors.SamplesChroma += std::ssize(decoded.U);
    }

    double PsnrOf(double squared_error, int64_t samples) noexcept
    {
        // a perfect match has no finite PSNR; report a large finite value instead
        const double meanSquared = std::max(squared_error / static_cast<double>(samples), 1.0e-10);
        return 10.0 * std::log10(k_PeakCode * k_PeakCode / meanSquared);
    }

    void RemoveFiles(std::span<const std::filesystem::path> paths)
    {
        for (const std::filesystem::path& path : paths)
        {
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
        }

    }
}
