#include "CommandBuffer.hpp"
#include "CommandPool.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceRequirements.hpp"
#include "DeviceStage.hpp"
#include "Fence.hpp"
#include "FrameCapture.hpp"
#include "FrameLimit.hpp"
#include "FramePlan.hpp"
#include "GpuBuffers.hpp"
#include "GpuTimers.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "Healpix.hpp"
#include "ImageDataFormats.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "MantlePlumes.hpp"
#include "OwnersPacking.hpp"
#include "TilePacking.hpp"
#include "PlanetGpuErrors.hpp"
#include "Queue.hpp"
#include "RhiResult.hpp"
#include "PlanetGraph.hpp"
#include "PlanetLiveApp.hpp"
#include "PlanetPresets.hpp"
#include "PlanetRecord.hpp"
#include "PlanetSession.hpp"
#include "PlanetBufferSizes.hpp"
#include "PlanetShaders.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "SpineNeeds.hpp"
#include "StepState.hpp"
#include "math/MathStorage.hpp"
#include <algorithm>
#include <bit>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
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

namespace
{
    constexpr uint64_t k_TimeoutNs = 10'000'000'000ull;

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = PLANET_GEN_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    struct LoomOptions
    {
        std::filesystem::path CaptureDir;
        planet_loom::PlanetPreset Preset{ planet_loom::PlanetPreset::Earth };
        std::optional<planet_loom::ShapingPreset> Shaping;
        uint64_t Seed{ 42ull };
        uint32_t PlateCount{ 0u };
        uint32_t Order{ 7u };
        uint32_t Steps{ 10u };
        float Dt{ 0.5f };
        uint32_t Width{ 1024u };
        uint32_t Height{ 512u };
        uint32_t Mode{ 0u };
        uint32_t Projection{ 0u };
        bool Words{ false };
        uint32_t SubgroupCap{ 1u };
        bool SelfVerify{ false };
        bool Timestamps{ false };
        std::optional<bool> Telemetry;
        bool Explain{ false };
        std::filesystem::path ExplainOrderPath;
        std::filesystem::path FrontSnapshotDir;
        // Debug: per-plate speed and size every PlateLogEvery steps (CSV), and two T11 preset overrides for A/B runs.
        std::filesystem::path PlateLogPath;
        uint32_t PlateLogEvery{ 10u };
        // Diagnostics (the old-ocean study): per-plate force terms and trench kills by age every step, and a .pghp
        // state dump every DiagDumpEvery steps (0: no dumps), all in DiagDir.
        std::filesystem::path DiagDir;
        uint32_t DiagDumpEvery{ 0u };
        std::optional<float> CollisionBrakingOverride;
        std::optional<float> MinPlateSpeedOverride;
        std::optional<float> DragAreaExponentOverride;
        std::optional<float> BorderPullOverride;
        std::optional<float> RidgePushOverride;
        std::optional<float> SlabSinkTimeOverride;
        std::optional<float> TrenchAnchorOverride;
        std::optional<float> SubductionGuardOverride;
        bool PlumesEnabled{ false };
        bool PlumesExplicit{ false };
        bool Rift{ true };
        bool Erosion{ true };
        bool Live{ false };
        bool Paused{ false };
        int32_t ToolPort{ -1 };
        int32_t FrameLimit{ -1 };
        std::optional<bool> ValidationFull;
        std::filesystem::path RecordDir;
        std::string RecordPrefix;
        std::vector<uint32_t> RecordLayers;
        planet_loom::RecordLayout RecordLayout{ planet_loom::RecordLayout::Stacked };
        uint32_t RecordEvery{ 1u };
        int32_t RecordFps{ 15 };
        int32_t RecordQp{ 26 };
        int32_t RecordGop{ 30 };
        int32_t RecordQuality{ 0 };
        std::optional<int32_t> RecordQueue;
        bool RecordRaw{ false };
    };

    struct VerifySnapshot
    {
        std::vector<std::byte> Owners;
        std::vector<std::byte> CrustFlags;
        std::vector<std::byte> CrustState;
        std::vector<std::byte> Rotations;
        std::vector<std::byte> PoleRates;
    };

    [[nodiscard]] bool ParseUint(std::string_view text, uint32_t& value)
    {
        const std::from_chars_result parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
    }

    [[nodiscard]] bool ParseUint64(std::string_view text, uint64_t& value)
    {
        const std::from_chars_result parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
    }

    [[nodiscard]] bool ParseInt(std::string_view text, int32_t& value)
    {
        const std::from_chars_result parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
    }

    [[nodiscard]] bool ParseFloat(std::string_view text, float& value)
    {
        const std::from_chars_result parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && std::isfinite(value);
    }

    [[nodiscard]] bool ParseMode(std::string_view text, uint32_t& mode)
    {
        if (ParseUint(text, mode) && mode <= 12u)
        {
            return true;
        }
        if (text == "elevation")  { mode = 0u; return true; }
        if (text == "plates")     { mode = 1u; return true; }
        if (text == "age")        { mode = 2u; return true; }
        if (text == "relief")     { mode = 3u; return true; }
        if (text == "fronts")     { mode = 4u; return true; }
        if (text == "voronoi")    { mode = 5u; return true; }
        if (text == "plumes")     { mode = 6u; return true; }
        if (text == "atlas")      { mode = 7u; return true; }
        if (text == "raw")        { mode = 8u; return true; }
        if (text == "boundaries") { mode = 9u; return true; }
        if (text == "tiles")      { mode = 10u; return true; }
        if (text == "thickness")  { mode = 11u; return true; }
        if (text == "boundary_cells") { mode = 12u; return true; }
        return false;
    }

    [[nodiscard]] bool ParseProjection(std::string_view text, uint32_t& projection)
    {
        if (ParseUint(text, projection))
        {
            return planet_loom::ShaderIndexToProjection(static_cast<int32_t>(projection)) != planet_loom::RenderProjection::Invalid;
        }

        const planet_loom::RenderProjection named = planet_loom::ProjectionFromName(text);

        if (named == planet_loom::RenderProjection::Invalid)
        {
            return false;
        }

        projection = planet_loom::ProjectionToShaderIndex(named);
        return true;
    }

    [[nodiscard]] bool ParseLayerList(std::string_view text, std::vector<uint32_t>& out_layers)
    {
        out_layers.clear();
        size_t start = 0u;

        while (start <= text.size())
        {
            const size_t comma = text.find(',', start);
            const std::string_view token = comma == std::string_view::npos
                ? text.substr(start)
                : text.substr(start, comma - start);

            uint32_t mode = 0u;

            if (token.empty() || !ParseMode(token, mode) || mode == 8u)
            {
                return false;
            }

            out_layers.push_back(mode);

            if (comma == std::string_view::npos)
            {
                break;
            }

            start = comma + 1u;
        }

        return !out_layers.empty() && std::ssize(out_layers) <= planet_loom::k_MaxRecordStreams;
    }

    [[nodiscard]] std::optional<LoomOptions> ParseOptions(std::span<char* const> arguments)
    {
        LoomOptions options;

        for (const char* argument : arguments.subspan(1))
        {
            const std::string_view text{ argument };
            bool valid = true;

            if (text.starts_with("--preset="))
            {
                const std::optional<planet_loom::PlanetPreset> parsed =
                    planet_loom::ParsePlanetPreset(text.substr(9u));
                if (parsed.has_value())
                {
                    options.Preset = *parsed;
                }
                else
                {
                    valid = false;
                }
            }
            else if (text.starts_with("--shaping="))
            {
                const std::optional<planet_loom::ShapingPreset> parsed =
                    planet_loom::ParseShapingPreset(text.substr(10u));
                if (parsed.has_value())
                {
                    options.Shaping = *parsed;
                }
                else
                {
                    valid = false;
                }
            }
            else if (text.starts_with("--seed="))
            {
                valid = ParseUint64(text.substr(7u), options.Seed);
            }
            else if (text.starts_with("--plates="))
            {
                valid = ParseUint(text.substr(9u), options.PlateCount) &&
                        options.PlateCount >= 4u &&
                        options.PlateCount <= 32u;
            }
            else if (text.starts_with("--order="))
            {
                valid = ParseUint(text.substr(8u), options.Order) &&
                        options.Order >= 4u &&
                        options.Order <= 9u;
            }
            else if (text.starts_with("--subgroup-cap="))
            {
                valid = ParseUint(text.substr(15u), options.SubgroupCap) &&
                        options.SubgroupCap <= 1u;
            }
            else if (text.starts_with("--steps="))
            {
                valid = ParseUint(text.substr(8u), options.Steps) && options.Steps > 0u;
            }
            else if (text.starts_with("--dt="))
            {
                valid = ParseFloat(text.substr(5u), options.Dt) && options.Dt > 0.0f;
            }
            else if (text.starts_with("--width="))
            {
                valid = ParseUint(text.substr(8u), options.Width) && options.Width > 0u;
            }
            else if (text.starts_with("--height="))
            {
                valid = ParseUint(text.substr(9u), options.Height) && options.Height > 0u;
            }
            else if (text.starts_with("--mode="))
            {
                valid = ParseMode(text.substr(7u), options.Mode);
            }
            else if (text.starts_with("--projection="))
            {
                valid = ParseProjection(text.substr(13u), options.Projection);
            }
            else if (text == "--telemetry")
            {
                options.Telemetry = true;
            }
            else if (text == "--no-telemetry")
            {
                options.Telemetry = false;
            }
            else if (text == "--words")
            {
                options.Words = true;
            }
            else if (text == "--self-verify")
            {
                options.SelfVerify = true;
            }
            else if (text == "--timestamps")
            {
                options.Timestamps = true;
            }
            else if (text == "--explain")
            {
                options.Explain = true;
            }
            else if (text.starts_with("--explain-order="))
            {
                options.ExplainOrderPath = text.substr(16u);
            }
            else if (text.starts_with("--capture-dir="))
            {
                options.CaptureDir = text.substr(14u);
            }
            else if (text.starts_with("--dump-front-snapshot="))
            {
                options.FrontSnapshotDir = text.substr(22u);
            }
            else if (text.starts_with("--plate-log="))
            {
                options.PlateLogPath = text.substr(12u);
            }
            else if (text.starts_with("--plate-log-every="))
            {
                valid = ParseUint(text.substr(18u), options.PlateLogEvery) && options.PlateLogEvery > 0u;
            }
            else if (text.starts_with("--diag-dir="))
            {
                options.DiagDir = text.substr(11u);
            }
            else if (text.starts_with("--diag-dump-every="))
            {
                valid = ParseUint(text.substr(18u), options.DiagDumpEvery);
            }
            else if (text.starts_with("--collision-braking="))
            {
                float value = 0.0f;
                valid = ParseFloat(text.substr(20u), value) && value >= 0.0f;
                options.CollisionBrakingOverride = value;
            }
            else if (text.starts_with("--min-plate-speed="))
            {
                float value = 0.0f;
                valid = ParseFloat(text.substr(18u), value) && value >= 0.0f;
                options.MinPlateSpeedOverride = value;
            }
            else if (text.starts_with("--drag-area-exponent="))
            {
                float value = 0.0f;
                valid = ParseFloat(text.substr(21u), value) && value >= 0.0f;
                options.DragAreaExponentOverride = value;
            }
            else if (text.starts_with("--slab-sink-time="))
            {
                float value = 0.0f;
                valid = ParseFloat(text.substr(17u), value) && value >= 0.0f;
                options.SlabSinkTimeOverride = value;
            }
            else if (text.starts_with("--trench-anchor="))
            {
                float value = 0.0f;
                valid = ParseFloat(text.substr(16u), value) && value >= 0.0f;
                options.TrenchAnchorOverride = value;
            }
            else if (text.starts_with("--subduction-guard="))
            {
                float value = 0.0f;
                valid = ParseFloat(text.substr(19u), value) && value >= 0.0f;
                options.SubductionGuardOverride = value;
            }
            else if (text.starts_with("--ridge-push="))
            {
                float value = 0.0f;
                valid = ParseFloat(text.substr(13u), value) && value >= 0.0f;
                options.RidgePushOverride = value;
            }
            else if (text.starts_with("--border-pull="))
            {
                float value = 0.0f;
                valid = ParseFloat(text.substr(14u), value) && value >= 0.0f;
                options.BorderPullOverride = value;
            }
            else if (text == "--plumes=default")
            {
                options.PlumesEnabled = true;
                options.PlumesExplicit = true;
            }
            else if (text == "--plumes=none")
            {
                options.PlumesEnabled = false;
                options.PlumesExplicit = true;
            }
            else if (text == "--rift=on")
            {
                options.Rift = true;
            }
            else if (text == "--rift=off")
            {
                options.Rift = false;
            }
            else if (text == "--erosion=on")
            {
                options.Erosion = true;
            }
            else if (text == "--erosion=off")
            {
                options.Erosion = false;
            }
            else if (text == "--live")
            {
                options.Live = true;
            }
            else if (text == "--paused")
            {
                options.Paused = true;
            }
            else if (text.starts_with("--tool-port="))
            {
                valid = ParseInt(text.substr(12u), options.ToolPort) &&
                        options.ToolPort >= 0 &&
                        options.ToolPort <= 65535;
            }
            else if (text.starts_with("--frames="))
            {
                valid = ParseInt(text.substr(9u), options.FrameLimit) && options.FrameLimit > 0;
            }
            else if (text == "--validation=full")
            {
                options.ValidationFull = true;
            }
            else if (text == "--validation=none")
            {
                options.ValidationFull = false;
            }
            else if (text.starts_with("--record-dir="))
            {
                options.RecordDir = text.substr(13u);
                valid = !options.RecordDir.empty();
            }
            else if (text.starts_with("--record-prefix="))
            {
                options.RecordPrefix = std::string{ text.substr(16u) };
                valid = !options.RecordPrefix.empty();
            }
            else if (text.starts_with("--record-layers="))
            {
                valid = ParseLayerList(text.substr(16u), options.RecordLayers);
            }
            else if (text == "--record-layout=stacked")
            {
                options.RecordLayout = planet_loom::RecordLayout::Stacked;
            }
            else if (text == "--record-layout=single")
            {
                options.RecordLayout = planet_loom::RecordLayout::Single;
            }
            else if (text.starts_with("--record-every="))
            {
                valid = ParseUint(text.substr(15u), options.RecordEvery) && options.RecordEvery > 0u;
            }
            else if (text.starts_with("--record-fps="))
            {
                valid = ParseInt(text.substr(13u), options.RecordFps) && options.RecordFps > 0 && options.RecordFps <= 240;
            }
            else if (text.starts_with("--record-qp="))
            {
                valid = ParseInt(text.substr(12u), options.RecordQp) && options.RecordQp >= 0 && options.RecordQp <= 51;
            }
            else if (text.starts_with("--record-gop="))
            {
                valid = ParseInt(text.substr(13u), options.RecordGop) && options.RecordGop >= 1;
            }
            else if (text.starts_with("--record-quality="))
            {
                valid = ParseInt(text.substr(17u), options.RecordQuality) && options.RecordQuality >= 0;
            }
            else if (text.starts_with("--record-queue="))
            {
                int32_t queueIndex = -1;
                valid = ParseInt(text.substr(15u), queueIndex) && queueIndex >= 0;

                if (valid)
                {
                    options.RecordQueue = queueIndex;
                }
            }
            else if (text == "--record-raw")
            {
                options.RecordRaw = true;
            }
            else
            {
                valid = false;
            }

            if (!valid)
            {
                std::println(stderr, "PlanetGenLoom: '{}' is not an option, or its value is invalid", text);
                return std::nullopt;
            }
        }

        if ((options.Live || options.Preset == planet_loom::PlanetPreset::Atoll) &&
            !options.PlumesExplicit)
        {
            options.PlumesEnabled = true;
        }

        if (!options.Shaping.has_value())
        {
            if (options.Preset == planet_loom::PlanetPreset::Atoll)
            {
                options.Shaping = planet_loom::ShapingPreset::Atoll;
            }
            else
            {
                options.Shaping = planet_loom::ShapingPreset::Earth;
            }
        }

        if (!options.RecordDir.empty() && options.RecordLayers.empty())
        {
            options.RecordLayers = { 7u, 1u, 2u };
        }

        return options;
    }

    [[nodiscard]] bool RiftWanted(const LoomOptions& options) noexcept
    {
        return options.Rift;
    }

    [[nodiscard]] bool ErosionWanted(const LoomOptions& options) noexcept
    {
        return options.Erosion;
    }

    [[nodiscard]] planet_loom::PlanetLiveOptions ToLiveOptions(const LoomOptions& options)
    {
        bool validation = true;
#ifdef NDEBUG
        validation = false;
#endif
        if (options.ValidationFull.has_value())
        {
            validation = *options.ValidationFull;
        }

        bool telemetry = options.ToolPort >= 0;
        if (options.Telemetry.has_value())
        {
            telemetry = *options.Telemetry;
        }

        return planet_loom::PlanetLiveOptions
        {
            .CaptureDir = options.CaptureDir,
            .Preset = options.Preset,
            .Shaping = options.Shaping.value_or(planet_loom::ShapingPreset::Legacy),
            .Seed = options.Seed,
            .Order = options.Order,
            .Dt = options.Dt,
            .Width = options.Width,
            .Height = options.Height,
            .Mode = options.Mode,
            .Projection = options.Projection,
            .Words = options.Words,
            .ValidationFull = validation,
            .Timestamps = options.Timestamps || options.Live,
            .Telemetry = telemetry,
            .PlumesEnabled = options.PlumesEnabled,
            .StartPaused = options.Paused,
            .ToolPort = options.ToolPort,
            .FrameLimit = options.FrameLimit,
            .Explain = options.Explain,
            .RiftEnabled = RiftWanted(options),
            .ErosionEnabled = ErosionWanted(options),
        };
    }

    [[nodiscard]] std::string FormatDiagnosticValue(const loom::DiagnosticValue& value)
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

    void PrintDiagnostics(const loom::CollectingSink& sink)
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

    [[nodiscard]] std::vector<std::byte> ReadBack(ResourceContext& resources,
                                                  const loom::Graph& graph,
                                                  GraphicsResource source,
                                                  size_t bytes)
    {
        if (!source || bytes == 0u)
        {
            return {};
        }

        BufferCreateInfo readbackInfo{};
        readbackInfo.Domain = ResourceDomain::GPUToCPU;
        readbackInfo.Usage = BufferUsageBits::TransferDestination;
        readbackInfo.Size = bytes;
        readbackInfo.Name = "PlanetGenLoom.Readback";
        rhi::ResourceFuture<GraphicsResource> readbackReply = resources.CreateBuffer(readbackInfo, {});

        if (resources.Wait(readbackReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return {};
        }

        const GraphicsResource readback = readbackReply.Get();
        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        rhi::OperationFuture copyReply = last.Submitted
            ? resources.CopyBufferContents(source, readback, std::span{ &afterGraph, 1u })
            : resources.CopyBufferContents(source, readback, {});
        rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(readback, bytes, 0u);
        std::vector<std::byte> result;

        if (resources.Wait(copyReply, k_TimeoutNs) == rhi::FutureState::Complete &&
            resources.Wait(mapReply, k_TimeoutNs) == rhi::FutureState::Complete)
        {
            const auto* mapped = static_cast<const std::byte*>(mapReply.Get());
            result.assign(mapped, mapped + bytes);
        }

        rhi::OperationFuture unmapReply = resources.UnmapBuffer(readback, bytes, 0u);
        [[maybe_unused]] const rhi::FutureState unmapped = resources.Wait(unmapReply, k_TimeoutNs);

        // The destroy frees on a later Tick, after the consumer timeline passes; waiting here would block
        // until the timeout, because no Tick runs during this call. Dropping the future is safe.
        [[maybe_unused]] const rhi::OperationFuture destroyReply = resources.DestroyResource(readback);
        return result;
    }

    [[nodiscard]] bool WriteBinaryFile(const std::filesystem::path& path, std::span<const std::byte> data)
    {
        std::ofstream file{ path, std::ios::binary | std::ios::trunc };
        if (!file)
        {
            return false;
        }

        if (!data.empty())
        {
            file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        }

        return static_cast<bool>(file);
    }

    // The old-ocean diagnostics (--diag-dir). The two CSV files get one block of rows per step.
    struct DiagLog
    {
        std::ofstream Plates;
        std::ofstream Kills;
        // one line per QP contact row per step: the key fields, the impulse, its bound, the row length and cells
        std::ofstream QpRows;
        // the cumulative DiagCellLoss counts of the step before, so that kills.csv holds the losses of each step
        std::vector<uint32_t> PreviousKills;
    };

    [[nodiscard]] bool OpenDiagLog(const std::filesystem::path& dir, uint32_t plateCount, DiagLog& log)
    {
        std::error_code error;
        std::filesystem::create_directories(dir, error);

        if (error)
        {
            std::println(stderr, "PlanetGenLoom: cannot create the diagnostics folder '{}'", dir.string());
            return false;
        }

        log.Plates.open(dir / "plates.csv", std::ios::trunc);
        log.Kills.open(dir / "kills.csv", std::ios::trunc);
        log.QpRows.open(dir / "qprows.csv", std::ios::trunc);

        if (!log.Plates || !log.Kills || !log.QpRows)
        {
            std::println(stderr, "PlanetGenLoom: cannot open the diagnostics files in '{}'", dir.string());
            return false;
        }

        log.Plates << "step,time_my,plate,cells,speed_km_my,pole_x,pole_y,pole_z,"
                      "slab_x,slab_y,slab_z,basal_drag,rift_x,rift_y,rift_z,brake_weight,"
                      "target_x,target_y,target_z,cont_share,rift_age_my,area_scale\n";
        log.QpRows << "step,kind,plate_a,plate_b,cell,lambda,lambda_max,length_km,cells\n";
        log.Kills << "step,time_my,plate";

        for (uint32_t bin = 0u; bin < planet_loom::k_DiagKillAgeBins; ++bin)
        {
            log.Kills << std::format(",age{}", static_cast<uint32_t>(static_cast<float>(bin) * planet_loom::k_DiagKillAgeBinMy));
        }

        for (const std::string_view cause : planet_loom::k_DiagLossCauses)
        {
            log.Kills << "," << cause;
        }

        for (const std::string_view split : planet_loom::k_DiagKillSplits)
        {
            for (uint32_t bin = 0u; bin < planet_loom::k_DiagKillAgeBins; ++bin)
            {
                log.Kills << std::format(",{}_age{}", split, static_cast<uint32_t>(static_cast<float>(bin) * planet_loom::k_DiagKillAgeBinMy));
            }
        }

        for (const std::string_view boundaryClass : planet_loom::k_DiagKillClasses)
        {
            log.Kills << ",class_" << boundaryClass;
        }

        for (const std::string_view split : planet_loom::k_DiagClosingSplits)
        {
            for (uint32_t bin = 0u; bin < planet_loom::k_DiagClosingBins; ++bin)
            {
                log.Kills << std::format(",{}_{}", split, static_cast<uint32_t>(static_cast<float>(bin) * planet_loom::k_DiagClosingBinKmMy));
            }
        }

        log.Kills << "\n";
        log.PreviousKills.assign(static_cast<size_t>(plateCount) * planet_loom::k_DiagCellLossWords, 0u);
        return true;
    }

    // Reads the diagnostics of the step that was just submitted. The pole rates are the ones that step wrote.
    [[nodiscard]] bool WriteDiagStep(ResourceContext& resources,
                                     loom::Graph& graph,
                                     GraphicsResource plateMotion,
                                     uint32_t pointCount,
                                     uint32_t plateCount,
                                     uint32_t step,
                                     float timeMy,
                                     DiagLog& log)
    {
        // the radius the shaders use (PlanetRadiusKm)
        constexpr float k_RadiusKm = 6370.0f;
        const size_t forceCount = static_cast<size_t>(plateCount) * planet_loom::k_DiagPlateForceRows;
        const size_t killCount = static_cast<size_t>(plateCount) * planet_loom::k_DiagCellLossWords;
        const size_t killStatsBytes = (killCount + static_cast<size_t>(pointCount)) * sizeof(uint32_t);
        const size_t motionBytes = static_cast<size_t>(plateCount) * 5u * sizeof(math::Float4);
        const std::vector<std::byte> forceBytes = ReadBack(resources, graph, graph.BufferOf(planet_loom::DiagPlateForces),
                                                           forceCount * sizeof(math::Float4));
        const std::vector<std::byte> killBytes = ReadBack(resources, graph, graph.BufferOf(planet_loom::DiagKillStats),
                                                          killStatsBytes);
        const std::vector<std::byte> motionReadback = ReadBack(resources, graph, plateMotion, motionBytes);

        if (forceBytes.empty() || killBytes.size() != killStatsBytes || motionReadback.size() != motionBytes)
        {
            std::println(stderr, "PlanetGenLoom: the diagnostics readback failed after step {}", step);
            return false;
        }

        std::vector<math::Float4> forces(forceCount);
        std::vector<uint32_t> kills(killCount);
        std::vector<math::Float4> poles(plateCount);
        std::memcpy(forces.data(), forceBytes.data(), forceBytes.size());
        std::memcpy(kills.data(), killBytes.data(), killCount * sizeof(uint32_t));
        std::memcpy(poles.data(), motionReadback.data() + static_cast<size_t>(plateCount) * 3u * sizeof(math::Float4),
                    static_cast<size_t>(plateCount) * sizeof(math::Float4));

        for (uint32_t plate = 0u; plate < plateCount; ++plate)
        {
            const math::Float4* rows = forces.data() + static_cast<size_t>(plate) * planet_loom::k_DiagPlateForceRows;
            const math::Float4& pole = poles[plate];
            log.Plates << std::format("{},{:.2f},{},{},{:.4f},{:.6f},{:.6f},{:.6f},",
                                      step, timeMy, plate, static_cast<uint32_t>(rows[2].w), pole.w * k_RadiusKm,
                                      pole.x, pole.y, pole.z);
            log.Plates << std::format("{:.5f},{:.5f},{:.5f},{:.5f},{:.5f},{:.5f},{:.5f},{:.5f},",
                                      rows[0].x, rows[0].y, rows[0].z, rows[0].w, rows[1].x, rows[1].y, rows[1].z, rows[1].w);
            log.Plates << std::format("{:.5f},{:.5f},{:.5f},{:.5f},{:.3f},{:.5f}\n",
                                      rows[2].x, rows[2].y, rows[2].z, rows[3].x, rows[3].y, rows[3].z);

            const size_t base = static_cast<size_t>(plate) * planet_loom::k_DiagCellLossWords;
            std::string row;
            uint32_t stepKills = 0u;

            for (uint32_t bin = 0u; bin < planet_loom::k_DiagCellLossWords; ++bin)
            {
                const uint32_t delta = kills[base + bin] - log.PreviousKills[base + bin];
                stepKills += delta;
                row += std::format(",{}", delta);
            }

            if (stepKills > 0u)
            {
                log.Kills << std::format("{},{:.2f},{}", step, timeMy, plate) << row << "\n";
            }
        }

        log.PreviousKills = std::move(kills);

        // QpWarmState: word 0 = row count, then 1024 x (key, lambda), then 1024 x (lambdaMax, lengthKm, cells)
        constexpr uint32_t k_QpMaxRows = 1024u;
        constexpr uint32_t k_QpDiagBase = 4u + k_QpMaxRows * 2u;
        constexpr uint32_t k_QpDiagStride = 3u;
        const std::vector<std::byte> warmBytes = ReadBack(resources, graph, graph.BufferOf(planet_loom::QpWarmState),
                                                          static_cast<size_t>(planet_loom::k_QpWarmStateWordCount) * sizeof(uint32_t));

        if (warmBytes.size() != static_cast<size_t>(planet_loom::k_QpWarmStateWordCount) * sizeof(uint32_t))
        {
            std::println(stderr, "PlanetGenLoom: the QP row readback failed after step {}", step);
            return false;
        }

        std::vector<uint32_t> warm(planet_loom::k_QpWarmStateWordCount);
        std::memcpy(warm.data(), warmBytes.data(), warmBytes.size());
        const uint32_t rowCount = std::min(warm[0], k_QpMaxRows);

        for (uint32_t row = 0u; row < rowCount; ++row)
        {
            const uint32_t key = warm[4u + row * 2u];
            const float lambda = std::bit_cast<float>(warm[4u + row * 2u + 1u]);
            const uint32_t diag = k_QpDiagBase + row * k_QpDiagStride;
            const float lambdaMax = std::bit_cast<float>(warm[diag]);
            const float lengthKm = std::bit_cast<float>(warm[diag + 1u]);
            log.QpRows << std::format("{},{},{},{},{},{:.4f},{:.4f},{:.1f},{}\n",
                                      step, (key >> 22u) & 3u, (key >> 17u) & 31u, (key >> 12u) & 31u, key & 0xFFFu,
                                      lambda, lambdaMax, lengthKm, warm[diag + 2u]);
        }

        return static_cast<bool>(log.Plates) && static_cast<bool>(log.Kills) && static_cast<bool>(log.QpRows);
    }

    // Writes the state dump of the step that was just submitted (the dump pass ran at its end) as a .pghp file.
    [[nodiscard]] bool WriteDiagDump(ResourceContext& resources,
                                     loom::Graph& graph,
                                     const std::filesystem::path& dir,
                                     const planet::HealpixInitialState& initial,
                                     uint32_t order,
                                     uint32_t step,
                                     float timeMy)
    {
        const uint32_t strideBytes = planet_loom::k_HealpixDumpWordsPerCell * static_cast<uint32_t>(sizeof(uint32_t));
        const size_t payloadBytes = static_cast<size_t>(initial.PointCount) * strideBytes;
        const std::vector<std::byte> payload = ReadBack(resources, graph, graph.BufferOf(planet_loom::HealpixStateDump),
                                                        payloadBytes);

        if (payload.size() != payloadBytes)
        {
            std::println(stderr, "PlanetGenLoom: the state dump readback failed after step {}", step);
            return false;
        }

        std::array<uint8_t, 256> seenPlates{};

        for (uint32_t point = 0u; point < initial.PointCount; ++point)
        {
            seenPlates[std::to_integer<uint8_t>(payload[static_cast<size_t>(point) * strideBytes])] = 1u;
        }

        // 255 is "no plate"
        seenPlates[255] = 0u;
        uint32_t activePlates = 0u;

        for (const uint8_t seen : seenPlates)
        {
            activePlates += seen;
        }

        const planet_loom::HealpixDumpHeader header
        {
            .Magic = { 'P', 'G', 'H', 'P' },
            .Version = 1u,
            .HealpixOrder = order,
            .PointCount = initial.PointCount,
            .PlateSlotCount = initial.PlateCount,
            .Step = static_cast<int32_t>(step),
            .TimeMy = timeMy,
            .RecordStrideBytes = strideBytes,
            .ActivePlateCount = activePlates,
            .Flags = 0u,
        };

        std::vector<std::byte> fileBytes(sizeof(planet_loom::HealpixDumpHeader) + payloadBytes);
        std::memcpy(fileBytes.data(), &header, sizeof(planet_loom::HealpixDumpHeader));
        std::memcpy(fileBytes.data() + sizeof(planet_loom::HealpixDumpHeader), payload.data(), payloadBytes);

        const uint32_t wholeMy = static_cast<uint32_t>(std::lround(timeMy));
        const std::filesystem::path path = dir / std::format("state_{:04}.pghp", wholeMy);

        if (!WriteBinaryFile(path, fileBytes))
        {
            std::println(stderr, "PlanetGenLoom: cannot write '{}'", path.string());
            return false;
        }

        // the cumulative young-under-young kill count per world point, raw uint32 in nested HEALPix order
        const size_t lossBytes = static_cast<size_t>(initial.PlateCount) * planet_loom::k_DiagCellLossWords * sizeof(uint32_t);
        const size_t mapBytes = static_cast<size_t>(initial.PointCount) * sizeof(uint32_t);
        const std::vector<std::byte> killStats = ReadBack(resources, graph, graph.BufferOf(planet_loom::DiagKillStats), lossBytes + mapBytes);
        const std::filesystem::path mapPath = dir / std::format("youngkills_{:04}.bin", wholeMy);

        if (killStats.size() != lossBytes + mapBytes ||
            !WriteBinaryFile(mapPath, std::span{ killStats }.subspan(lossBytes, mapBytes)))
        {
            std::println(stderr, "PlanetGenLoom: cannot write '{}'", mapPath.string());
            return false;
        }

        return true;
    }

    [[nodiscard]] bool RunLoomSimulation(std::span<char* const> arguments,
                                         const LoomOptions& options,
                                         const planet::HealpixInitialState& initial,
                                         VerifySnapshot* out_snapshot)
    {
        const bool useBytes = !options.Words;
        std::vector<bootstrap::Need> appNeeds;
        appNeeds.append_range(bootstrap::ShaderObjectNeeds());

        if (options.Timestamps)
        {
            appNeeds.append_range(bootstrap::QueryPoolNeeds());
        }

        const bool validationFull = options.ValidationFull.value_or(false);
        const bootstrap::DeviceConfig deviceConfig
        {
            .ApiVersion = rhi::ApiVersion::Latest,
            .Validation = validationFull ? rhi::ValidationLayers::Full : rhi::ValidationLayers::None,
            .ApplicationName = "PlanetGenLoom",
        };

        HeadlessBoot boot;

        if (!StartHeadlessBoot(boot, arguments, k_Bundles, appNeeds, deviceConfig))
        {
            return false;
        }

        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();

        const bool diagEnabled = !options.DiagDir.empty();
        const bool diagDumps = diagEnabled && options.DiagDumpEvery > 0u;
        const planet_loom::PlanetGraphConfig graphConfig
        {
            .HealpixOrder = options.Order,
            .PlateCount = initial.PlateCount,
            .MapWidth = options.Width,
            .MapHeight = options.Height,
            .UseByteCrustFlags = useBytes,
            .SubgroupCap = options.SubgroupCap,
            // only the last step's map is read (the capture), so the map renders on that step alone
            .RenderOnTrigger = true,
            .InteractiveControl = false,
            .LiveMode = false,
            .EnableCapturePass = false,
            .EnableStateDump = diagDumps,
            .EnableFrontSnapshot = !options.FrontSnapshotDir.empty(),
        };

        loom::GraphBuilder builder{ "PlanetGen.Graph", "PlanetLab" };
        planet_loom::ZeroCountersRecorder zeroRecorder;
        const planet_loom::PlanetGraphCallbacks graphCallbacks
        {
            .ZeroCounters = &zeroRecorder,
            .CaptureCallback = {},
            .UiCallback = {},
        };
        planet_loom::RegisterPlanetGraph(builder, graphConfig, graphCallbacks);

        loom::CollectingSink sink;
        const loom::CompileInputs compileInputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, compileInputs, sink);

        if (!compiled.has_value())
        {
            std::println(stderr, "PlanetGenLoom: Compile failed");
            PrintDiagnostics(sink);
            return false;
        }

        const loom::RealizeInputs realizeInputs
        {
            .Resources = resources,
            .Device = device,
            .FrameSlots = 1,
            .Timestamps = options.Timestamps ? loom::PassTimestamps::On : loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::Off,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            std::println(stderr, "PlanetGenLoom: Realize failed: {}", loom::ToString(realized.error()));
            PrintDiagnostics(sink);
            return false;
        }

        std::unique_ptr<loom::Graph> graph = std::move(*realized);
        planet_loom::PlanetGraphImports imports;
        const planet_loom::PlumeSystemState plumeState = options.PlumesEnabled
            ? planet_loom::PresetPlumes(options.Preset, initial.InitialTime, options.Seed)
            : planet_loom::EmptyPlumeSystem();
        planet_loom::ShapingState shapingState = planet_loom::ShapingStateForPreset(
            options.Shaping.value_or(planet_loom::ShapingPreset::Legacy),
            static_cast<uint32_t>(options.Seed));
        shapingState.ErosionEnabled = ErosionWanted(options);

        if (options.CollisionBrakingOverride.has_value())
        {
            shapingState.CollisionBrakingStrength = *options.CollisionBrakingOverride;
        }

        if (options.MinPlateSpeedOverride.has_value())
        {
            shapingState.MinPlateSpeedKmPerMy = *options.MinPlateSpeedOverride;
        }

        if (options.DragAreaExponentOverride.has_value())
        {
            shapingState.BasalDragAreaExponent = *options.DragAreaExponentOverride;
        }

        if (options.BorderPullOverride.has_value())
        {
            shapingState.SubductionBorderPullWeight = *options.BorderPullOverride;
        }

        if (options.RidgePushOverride.has_value())
        {
            shapingState.RidgePushRatio = *options.RidgePushOverride;
        }

        if (options.SlabSinkTimeOverride.has_value())
        {
            shapingState.SlabSinkTimeMy = *options.SlabSinkTimeOverride;
        }

        if (options.TrenchAnchorOverride.has_value())
        {
            shapingState.TrenchAnchorStrength = *options.TrenchAnchorOverride;
        }

        if (options.SubductionGuardOverride.has_value())
        {
            shapingState.SubductionGuardAgeMy = *options.SubductionGuardOverride;
        }

        DiagLog diagLog;

        if (diagEnabled && !OpenDiagLog(options.DiagDir, initial.PlateCount, diagLog))
        {
            graph.reset();
            return false;
        }

        std::ofstream plateLog;

        if (!options.PlateLogPath.empty())
        {
            plateLog.open(options.PlateLogPath, std::ios::trunc);
            plateLog << "step,time_my,plate,speed_km_my\n";
        }

        imports.RiftEnabled = RiftWanted(options);

        const planet_loom::RenderMapView mapView
        {
            .Mode = options.Mode,
            .Projection = planet_loom::ShaderIndexToProjection(static_cast<int32_t>(options.Projection)),
        };

        if (!imports.SupplyAll(*graph, resources, initial, options.Dt, options.Order,
                               options.Width, options.Height, mapView, useBytes, plumeState, shapingState))
        {
            graph.reset();
            imports.Destroy(resources);
            return false;
        }

        std::println("PlanetGenLoom: {} points (HEALPix order {}), {} plates, {} steps (dt = {} My), crust flags in {}, plumes={}",
                     initial.PointCount, options.Order, initial.PlateCount, options.Steps, options.Dt,
                     useBytes ? "bytes" : "words", options.PlumesEnabled ? "default" : "none");

        const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        // a Tick before every row and pipeline exists skips the passes that need them, and that is not a whole step
        while (!graph->Ready() && std::chrono::steady_clock::now() < readyDeadline)
        {
            const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
            resources.Tick(std::span{ &pending, 1u });
            std::this_thread::yield();
        }

        if (!graph->Ready())
        {
            std::println(stderr, "PlanetGenLoom: the graph resources did not come to exist before the first step");
            graph.reset();
            imports.Destroy(resources);
            return false;
        }

        std::vector<std::byte> preFinalStepRotations;

        for (uint32_t step = 0u; step < options.Steps; ++step)
        {
            if (!graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
            {
                std::println(stderr, "PlanetGenLoom: timed out waiting for frame slot before step {}", step);
                graph.reset();
                imports.Destroy(resources);
                return false;
            }

            // the state after the previous step: pole rate (rad/My) as km/My at the surface
            if (plateLog.is_open() && step % options.PlateLogEvery == 0u)
            {
                // the radius the shaders use (PlanetRadiusKm)
                constexpr float k_PlateLogRadiusKm = 6370.0f;
                const size_t slots = initial.PoleRates.size();
                const size_t motionBytes = slots * 5u * sizeof(math::Float4);
                const std::vector<std::byte> motionBytesReadback = ReadBack(resources, *graph, imports.PlateMotion, motionBytes);
                const float timeMy = initial.InitialTime + static_cast<float>(step) * options.Dt;
                const size_t poleOffset = slots * 3u * sizeof(math::Float4);

                for (size_t plate = 0u; plate < slots && motionBytesReadback.size() == motionBytes; ++plate)
                {
                    math::Float4 pole{};
                    std::memcpy(&pole, motionBytesReadback.data() + poleOffset + plate * sizeof(math::Float4), sizeof(math::Float4));
                    plateLog << std::format("{},{:.2f},{},{:.4f}\n", step, timeMy, plate, pole.w * k_PlateLogRadiusKm);
                }
            }

            if (!options.FrontSnapshotDir.empty() && step + 1u == options.Steps)
            {
                const size_t rotBytes = initial.Rotations.size() * sizeof(math::Float4);
                if (step == 0u)
                {
                    const auto initialSpan = std::as_bytes(std::span{ initial.Rotations });
                    preFinalStepRotations.assign(initialSpan.begin(), initialSpan.end());
                }
                else
                {
                    const size_t motionBytes = static_cast<size_t>(initial.PlateCount) * 5u * sizeof(math::Float4);
                    const std::vector<std::byte> motionBytesReadback = ReadBack(resources, *graph, imports.PlateMotion, motionBytes);
                    if (motionBytesReadback.size() >= rotBytes)
                    {
                        preFinalStepRotations.assign(motionBytesReadback.begin(),
                                                     motionBytesReadback.begin() + static_cast<ptrdiff_t>(rotBytes));
                    }
                }
            }

            const float stepTime = initial.InitialTime + static_cast<float>(step + 1u) * options.Dt;

            if (step + 1u == options.Steps)
            {
                graph->Trigger(planet_loom::RenderMapPass);
            }

            const bool dumpThisStep = diagDumps && (step + 1u) % options.DiagDumpEvery == 0u;

            if (dumpThisStep)
            {
                graph->Trigger(planet_loom::DumpHealpixStatePass);
            }

            if (!imports.UpdateUniforms(resources, stepTime, options.Width, options.Height, mapView, plumeState, shapingState))
            {
                graph.reset();
                imports.Destroy(resources);
                return false;
            }

            // each step gets the whole timeout: one deadline for the run failed long runs (a run of 800 steps at
            // order 8 takes ~8 s, and diagnostics or a cold start pushed it past 10 s)
            bool submitted = false;
            const auto stepDeadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

            while (!submitted && std::chrono::steady_clock::now() < stepDeadline)
            {
                const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
                resources.Tick(std::span{ &pending, 1u });

                const loom::TickResult result = graph->Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

                switch (result.Status)
                {
                case loom::TickStatus::Submitted:
                    submitted = true;
                    break;
                case loom::TickStatus::NoFrameSlot:
                    if (!graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
                    {
                        std::println(stderr, "PlanetGenLoom: frame slot wait timed out");
                        graph.reset();
                        imports.Destroy(resources);
                        return false;
                    }
                    break;
                case loom::TickStatus::NothingToRun:
                    std::this_thread::yield();
                    break;
                case loom::TickStatus::Invalid:
                case loom::TickStatus::TargetNotReady:
                case loom::TickStatus::Failed:
                    std::println(stderr, "PlanetGenLoom: Tick failed:\n{}", graph->ExplainLastTick());
                    PrintDiagnostics(sink);
                    graph.reset();
                    imports.Destroy(resources);
                    return false;
                }
            }

            if (!submitted)
            {
                std::println(stderr, "PlanetGenLoom: timed out waiting for step {} submission\n{}",
                             step, graph->ExplainLastTick());
                graph.reset();
                imports.Destroy(resources);
                return false;
            }

            const bool diagWritten = !diagEnabled ||
                WriteDiagStep(resources, *graph, imports.PlateMotion, initial.PointCount, initial.PlateCount, step + 1u, stepTime, diagLog);
            const bool dumpWritten = !dumpThisStep ||
                WriteDiagDump(resources, *graph, options.DiagDir, initial, options.Order, step + 1u, stepTime);

            if (!diagWritten || !dumpWritten)
            {
                graph.reset();
                imports.Destroy(resources);
                return false;
            }
        }

        if (!graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
        {
            std::println(stderr, "PlanetGenLoom: timed out waiting for final step");
            graph.reset();
            imports.Destroy(resources);
            return false;
        }

        if (options.Explain)
        {
            std::println("=== ExplainLastTick ===\n{}", graph->ExplainLastTick());
        }

        if (!options.ExplainOrderPath.empty())
        {
            const foundation::content::JsonResult<std::string> order =
                loom::ExplainOrderJson(graph->Compiled(), foundation::content::JsonStyle::Pretty);

            if (order.has_value())
            {
                std::ofstream file{ options.ExplainOrderPath, std::ios::binary };
                file << *order;
                std::println("PlanetGenLoom: wrote the order explain to {}", options.ExplainOrderPath.string());
            }
            else
            {
                std::println(stderr, "PlanetGenLoom: ExplainOrderJson failed: {}",
                             foundation::content::ToString(order.error()));
            }
        }

        if (options.Timestamps)
        {
            const std::optional<rhi::GpuTimingBlock> timings = graph->LatestTimings();
            std::println("=== LatestTimings ===");

            if (!timings.has_value())
            {
                std::println("  (no completed GPU timing block yet; run with --steps >= 2)");
            }
            else
            {
                double totalUs = 0.0;

                for (const rhi::GpuTiming& timing : timings->Timings)
                {
                    const double us = timing.Nanoseconds * 1.0e-3;
                    totalUs += us;
                    std::println("  {:<42} {:9.2f} us", planet_loom::PassNameForHash(*graph, timing.Hash), us);
                }

                std::println("  {:<42} {:9.2f} us (top-level {:.2f} us, dropped {})",
                             "TOTAL", totalUs, timings->TopLevelNanoseconds * 1.0e-3, timings->DroppedScopes);
            }
        }

        bool ok = true;

        {
            const planet::TilePoolSize allocPool =
                planet::ComputeTilePoolSize(initial.PointCount, initial.PlateCount, imports.SparseTilePool);
            const size_t allocFullBytes =
                (static_cast<size_t>(planet::k_TileAllocatorWords) + static_cast<size_t>(allocPool.PoolTiles) * 2u) * sizeof(uint32_t);
            const std::vector<std::byte> allocBytes =
                ReadBack(resources, *graph, graph->BufferOf(planet_loom::TileAllocator), allocFullBytes);
            if (allocBytes.size() == allocFullBytes)
            {
                int32_t allocWords[planet::k_TileAllocatorWords]{};
                std::memcpy(allocWords, allocBytes.data(), sizeof(allocWords));
                if (allocWords[planet::k_TileSlotOverflow] != 0)
                {
                    std::println(stderr, "PlanetGenLoom: FAIL - sparse tile pool overflowed ({} failed pops, free top {})",
                                 allocWords[planet::k_TileSlotOverflow], allocWords[planet::k_TileSlotTop]);
                    ok = false;
                }
            }
            else
            {
                std::println(stderr, "PlanetGenLoom: failed to read back TileAllocator");
                ok = false;
            }
        }

        const auto readDenseCrust = [&](std::vector<std::byte>& denseFlags, std::vector<std::byte>& denseState) -> bool
        {
            const planet::TilePoolSize pool = planet::ComputeTilePoolSize(initial.PointCount, initial.PlateCount, imports.SparseTilePool);
            const size_t poolCells = static_cast<size_t>(pool.PoolTiles) * planet::k_TileCells;
            const size_t poolFlagBytes = poolCells * (useBytes ? 1u : sizeof(uint32_t));
            const size_t poolStateBytes = poolCells * sizeof(math::Float4);
            const size_t pageTableBytes = static_cast<size_t>(pool.PageEntries) * sizeof(uint32_t);

            const std::vector<std::byte> pageBytes = ReadBack(resources, *graph, imports.TilePageTable, pageTableBytes);
            const std::vector<std::byte> poolFlags = ReadBack(resources, *graph, imports.CrustFlags, poolFlagBytes);
            const std::vector<std::byte> poolState = ReadBack(resources, *graph, imports.CrustState, poolStateBytes);

            if (pageBytes.size() != pageTableBytes || poolFlags.size() != poolFlagBytes || poolState.size() != poolStateBytes)
            {
                return false;
            }

            std::vector<uint32_t> pageTable(pool.PageEntries);
            std::memcpy(pageTable.data(), pageBytes.data(), pageTableBytes);
            planet::UnpackCrustTilesToDense(pageTable, poolFlags, poolState, initial.PointCount, initial.PlateCount,
                                            useBytes, denseFlags, denseState);
            return true;
        };

        if (out_snapshot != nullptr)
        {
            const size_t ownersBytes = static_cast<size_t>(initial.PointCount) * planet::k_OwnerWordsPerPoint * sizeof(uint32_t);
            const size_t flagsBytes = initial.CrustFlags.size();
            const size_t stateBytes = initial.CrustState.size() * sizeof(math::Float4);
            const size_t rotBytes = initial.Rotations.size() * sizeof(math::Float4);
            const size_t poleBytes = initial.PoleRates.size() * sizeof(math::Float4);
            const size_t motionBytes = static_cast<size_t>(initial.PlateCount) * 5u * sizeof(math::Float4);

            out_snapshot->Owners = ReadBack(resources, *graph, graph->BufferOf(planet_loom::Owners), ownersBytes);
            const bool unpackedCrust = readDenseCrust(out_snapshot->CrustFlags, out_snapshot->CrustState);
            const std::vector<std::byte> motionReadback = ReadBack(resources, *graph, imports.PlateMotion, motionBytes);

            if (motionReadback.size() == motionBytes)
            {
                out_snapshot->Rotations.assign(motionReadback.begin(),
                                               motionReadback.begin() + static_cast<ptrdiff_t>(rotBytes));
                out_snapshot->PoleRates.assign(motionReadback.begin() + static_cast<ptrdiff_t>(rotBytes),
                                               motionReadback.begin() + static_cast<ptrdiff_t>(rotBytes + poleBytes));
            }

            if (!unpackedCrust ||
                out_snapshot->Owners.size() != ownersBytes ||
                out_snapshot->CrustFlags.size() != flagsBytes ||
                out_snapshot->CrustState.size() != stateBytes ||
                out_snapshot->Rotations.size() != rotBytes ||
                out_snapshot->PoleRates.size() != poleBytes)
            {
                std::println(stderr, "PlanetGenLoom: Loom readback failed");
                ok = false;
            }
        }

        if (!options.FrontSnapshotDir.empty())
        {
            const planet::TilePoolSize snapPool = planet::ComputeTilePoolSize(initial.PointCount, initial.PlateCount, imports.SparseTilePool);
            const size_t snapPoolCells = static_cast<size_t>(snapPool.PoolTiles) * planet::k_TileCells;
            const size_t ownersBytes = static_cast<size_t>(initial.PointCount) * planet::k_OwnerWordsPerPoint * sizeof(uint32_t);
            const size_t frontBytes = static_cast<size_t>(initial.PointCount) * sizeof(math::Float4);
            const size_t cellFrontsBytes = snapPoolCells * 2u * sizeof(int32_t);
            const size_t flagsBytes = initial.CrustFlags.size();
            const size_t stateBytes = initial.CrustState.size() * sizeof(math::Float4);
            const size_t liveHeaderBytes = static_cast<size_t>(planet::k_LiveOffsetHeaderWords) * sizeof(uint32_t);
            const size_t liveOffsetsBytes = (static_cast<size_t>(initial.PlateCount) + 1u) * sizeof(uint32_t);
            const size_t riftJobBytes = static_cast<size_t>(planet::k_RiftJobWords) * sizeof(uint32_t);

            const std::vector<std::byte> snapOwners = ReadBack(resources, *graph, graph->BufferOf(planet_loom::Owners), ownersBytes);
            const std::vector<std::byte> snapFrontData = ReadBack(resources, *graph, graph->BufferOf(planet_loom::FrontData), frontBytes);
            const std::vector<std::byte> snapCellFronts = ReadBack(resources, *graph, graph->BufferOf(planet_loom::CellFronts), cellFrontsBytes);
            std::vector<std::byte> snapFlags;
            std::vector<std::byte> snapState;
            const bool unpackedSnapCrust = readDenseCrust(snapFlags, snapState);
            (void)unpackedSnapCrust;
            const size_t liveCellFullBytes = liveHeaderBytes + snapPoolCells * sizeof(uint32_t);
            const std::vector<std::byte> snapLiveBuffer = ReadBack(resources, *graph, graph->BufferOf(planet_loom::LiveCell), liveCellFullBytes);
            const std::vector<std::byte> snapRiftJob = ReadBack(resources, *graph, graph->BufferOf(planet_loom::RiftJob), riftJobBytes);

            uint32_t liveCount = 0u;
            if (snapLiveBuffer.size() >= liveOffsetsBytes)
            {
                std::memcpy(&liveCount, snapLiveBuffer.data() + static_cast<size_t>(initial.PlateCount) * sizeof(uint32_t), sizeof(uint32_t));
            }
            const size_t liveCellBytes = static_cast<size_t>(liveCount) * sizeof(uint32_t);

            uint32_t riftActive = 0u;
            if (snapRiftJob.size() >= sizeof(uint32_t))
            {
                std::memcpy(&riftActive, snapRiftJob.data(), sizeof(uint32_t));
            }

            std::error_code dirError;
            std::filesystem::create_directories(options.FrontSnapshotDir, dirError);

            const planet_loom::ShapingParamsHost packedShaping = planet_loom::PackShapingUniform(shapingState);
            const float finalTime = initial.InitialTime + static_cast<float>(options.Steps) * options.Dt;

            const bool wroteFiles =
                !dirError &&
                preFinalStepRotations.size() == initial.Rotations.size() * sizeof(math::Float4) &&
                snapOwners.size() == ownersBytes &&
                snapFrontData.size() == frontBytes &&
                snapCellFronts.size() == cellFrontsBytes &&
                snapFlags.size() == flagsBytes &&
                snapState.size() == stateBytes &&
                snapLiveBuffer.size() == liveCellFullBytes &&
                liveHeaderBytes + liveCellBytes <= snapLiveBuffer.size() &&
                WriteBinaryFile(options.FrontSnapshotDir / "rotations.bin", preFinalStepRotations) &&
                WriteBinaryFile(options.FrontSnapshotDir / "owners.bin", snapOwners) &&
                WriteBinaryFile(options.FrontSnapshotDir / "front_data.bin", snapFrontData) &&
                WriteBinaryFile(options.FrontSnapshotDir / "cell_fronts.bin", snapCellFronts) &&
                WriteBinaryFile(options.FrontSnapshotDir / "crust_flags.bin", snapFlags) &&
                WriteBinaryFile(options.FrontSnapshotDir / "crust_state.bin", snapState) &&
                WriteBinaryFile(options.FrontSnapshotDir / "plate_live_offset.bin", std::span{ snapLiveBuffer }.first(liveOffsetsBytes)) &&
                WriteBinaryFile(options.FrontSnapshotDir / "live_cell.bin", std::span{ snapLiveBuffer }.subspan(liveHeaderBytes, liveCellBytes)) &&
                WriteBinaryFile(options.FrontSnapshotDir / "shaping_params.bin", std::as_bytes(std::span{ &packedShaping, 1u }));

            if (wroteFiles)
            {
                std::ofstream meta{ options.FrontSnapshotDir / "meta.txt", std::ios::trunc };
                meta << "order=" << options.Order << "\n"
                     << "point_count=" << initial.PointCount << "\n"
                     << "plate_count=" << initial.PlateCount << "\n"
                     << "live_count=" << liveCount << "\n"
                     << "steps=" << options.Steps << "\n"
                     << "dt=" << options.Dt << "\n"
                     << "time=" << finalTime << "\n"
                     << "seed=" << options.Seed << "\n"
                     << "use_byte_crust_flags=" << (useBytes ? 1 : 0) << "\n"
                     << "rift_active_on_final_step=" << riftActive << "\n";
                std::println("PlanetGenLoom: wrote front snapshot ({} live cells, riftActive={}) to {}",
                             liveCount, riftActive, options.FrontSnapshotDir.string());
            }
            else
            {
                std::println(stderr,
                             "PlanetGenLoom: failed to write front snapshot to {} (dirErr={} rot={}/{} owners={}/{} front={}/{} cellFronts={}/{} flags={}/{} state={}/{} liveBuf={}/{})",
                             options.FrontSnapshotDir.string(), dirError.message(),
                             preFinalStepRotations.size(), initial.Rotations.size() * sizeof(math::Float4),
                             snapOwners.size(), ownersBytes,
                             snapFrontData.size(), frontBytes,
                             snapCellFronts.size(), cellFrontsBytes,
                             snapFlags.size(), flagsBytes,
                             snapState.size(), stateBytes,
                             snapLiveBuffer.size(), liveHeaderBytes + liveCellBytes);
                ok = false;
            }
        }

        if (!options.CaptureDir.empty())
        {
            const GraphicsResource mapImage = graph->ImageOf(planet_loom::MapOutput);
            if (mapImage)
            {
                capture::FrameCapture capture{ resources, 1u, options.CaptureDir, 1u };
                rhi::CommandPool pool{
                    device.Handle(),
                    rhi::CommandPool::Type::Compute,
                    device.GetQueueFamilyIndices().Graphics
                };
                if (pool.AllocateCommandBuffers(1u).IsSuccess())
                {
                    rhi::CommandBuffer cmd{ pool.GetCommandBuffer(0u) };
                    if (cmd.Begin().IsSuccess())
                    {
                        const capture::CaptureSource source
                        {
                            .Image = rhi::ImageHandle{ mapImage.VkHandle },
                            .Width = options.Width,
                            .Height = options.Height,
                            .Format = ImageFormat{ ImageComponentFormats::RGBA8, ImageDataType::UNorm },
                            .Encoding = capture::CaptureEncoding::sRGB,
                            .CurrentLayout = rhi::ImageLayout::General,
                            .SrcStages = rhi::PipelineStage::ComputeShader,
                            .SrcAccess = rhi::Access::ShaderStorageWrite,
                            .LinearScale = 1.0f,
                            .FinalLayout = rhi::ImageLayout::General,
                            .DstStages = rhi::PipelineStage::AllCommands,
                            .DstAccess = rhi::Access::MemoryRead | rhi::Access::MemoryWrite,
                            .Aspect = rhi::ImageAspect::Color,
                            .OffsetX = 0,
                            .OffsetY = 0,
                            .Downsample = 1u,
                        };
                        const std::string capName = std::format("loom_order{}_step{}_mode{}",
                                                                options.Order, options.Steps, options.Mode);
                        static_cast<void>(capture.RecordTrackedCopy(cmd, 0u, source, capName, capture::CaptureOutput::Png));
                        static_cast<void>(cmd.End());
                        const rhi::CommandBufferHandle handle = cmd.Handle();
                        rhi::Fence fence{ device.Handle() };
                        const rhi::Result submitted = rhi::QueueSubmit(
                            device.GetGeneralQueue(),
                            rhi::SubmitInfo{ {}, std::span{ &handle, 1u }, {} },
                            fence.Handle());
                        if (submitted.IsSuccess())
                        {
                            static_cast<void>(fence.Wait());
                        }
                    }
                }
                capture.Flush();
                const std::vector<capture::CaptureResult> capResults = capture.TakeResults();
                for (const capture::CaptureResult& cap : capResults)
                {
                    std::println("Captured PNG: {} ({}x{}, ok={})", cap.Path.string(), cap.Width, cap.Height, cap.Succeeded);
                }
            }
        }

        if (sink.ErrorCount() != 0)
        {
            PrintDiagnostics(sink);
            ok = false;
        }

        graph.reset();
        imports.Destroy(resources);
        return ok;
    }

    struct DiffReport
    {
        size_t ByteDiffs{ 0u };
        size_t FloatDiffs{ 0u };
        float MaxAbsFloatDiff{ 0.0f };
    };

    // Owners holds two packed words (best, second) per point (OwnersPacking.hpp). A plate id at or past the plate
    // count has no crust and no front-list range, so per-plate passes read and write past their buffers.
    [[nodiscard]] size_t CountOwnersOutOfRange(std::span<const std::byte> owners, uint32_t plate_count) noexcept
    {
        size_t outOfRange = 0u;
        const size_t points = owners.size() / (planet::k_OwnerWordsPerPoint * sizeof(uint32_t));

        for (size_t point = 0u; point < points; ++point)
        {
            uint32_t words[2];
            std::memcpy(words, owners.data() + point * sizeof(words), sizeof(words));
            const int32_t bestPlate = planet::OwnerPlate(words[0]);
            const int32_t secondPlate = planet::OwnerPlate(words[1]);
            const bool bestBad = bestPlate >= static_cast<int32_t>(plate_count);
            const bool secondBad = secondPlate >= static_cast<int32_t>(plate_count);
            outOfRange += (bestBad || secondBad) ? 1u : 0u;
        }

        return outOfRange;
    }

    [[nodiscard]] size_t CountByteDiffs(std::span<const std::byte> lhs, std::span<const std::byte> rhs) noexcept
    {
        if (lhs.size() != rhs.size())
        {
            return std::max(lhs.size(), rhs.size());
        }

        size_t diffs = 0u;

        for (size_t i = 0u; i < lhs.size(); ++i)
        {
            if (lhs[i] != rhs[i])
            {
                ++diffs;
            }
        }

        return diffs;
    }

    [[nodiscard]] DiffReport CompareFloat4Buffer(std::span<const std::byte> lhs,
                                                   std::span<const std::byte> rhs,
                                                   bool w_is_int,
                                                   float tol = 1.0e-5f) noexcept
    {
        DiffReport report;
        report.ByteDiffs = CountByteDiffs(lhs, rhs);

        if (lhs.size() != rhs.size() || lhs.size() % sizeof(math::Float4) != 0u)
        {
            report.FloatDiffs = std::max(lhs.size(), rhs.size());
            return report;
        }

        const size_t count = lhs.size() / sizeof(math::Float4);

        for (size_t i = 0u; i < count; ++i)
        {
            math::Float4 a{};
            math::Float4 b{};
            std::memcpy(&a, lhs.data() + i * sizeof(math::Float4), sizeof(math::Float4));
            std::memcpy(&b, rhs.data() + i * sizeof(math::Float4), sizeof(math::Float4));

            const float dx = std::fabs(a.x - b.x);
            const float dy = std::fabs(a.y - b.y);
            const float dz = std::fabs(a.z - b.z);
            report.MaxAbsFloatDiff = std::max({ report.MaxAbsFloatDiff, dx, dy, dz });

            bool differs = dx > tol || dy > tol || dz > tol;

            if (w_is_int)
            {
                if (std::memcmp(&a.w, &b.w, sizeof(float)) != 0)
                {
                    differs = true;
                }
            }
            else
            {
                const float dw = std::fabs(a.w - b.w);
                report.MaxAbsFloatDiff = std::max(report.MaxAbsFloatDiff, dw);

                if (dw > tol)
                {
                    differs = true;
                }
            }

            if (differs)
            {
                if (report.FloatDiffs < 8u)
                {
                    std::println(stderr,
                                 "    diff[{}]: loom=({:.4f}, {:.4f}, {:.4f}, w=0x{:08x}) legacy=({:.4f}, {:.4f}, {:.4f}, w=0x{:08x})",
                                 i,
                                 a.x, a.y, a.z, std::bit_cast<uint32_t>(a.w),
                                 b.x, b.y, b.z, std::bit_cast<uint32_t>(b.w));
                }
                ++report.FloatDiffs;
            }
        }

        return report;
    }
}

int main(int argc, char* argv[])
{
    const std::span<char* const> arguments{ argv, static_cast<size_t>(argc) };
    const std::optional<LoomOptions> options = ParseOptions(arguments);

    if (!options.has_value())
    {
        return 1;
    }

    const planet::CrustFlagStorage storage = options->Words
        ? planet::CrustFlagStorage::Words
        : planet::CrustFlagStorage::Bytes;

    const planet_loom::PlanetPreset activePreset =
        (options->Preset == planet_loom::PlanetPreset::Reference)
            ? planet_loom::PlanetPreset::Earth
            : options->Preset;

    const uint32_t plateCount = options->PlateCount != 0u
        ? options->PlateCount
        : (activePreset == planet_loom::PlanetPreset::Atoll ? 28u : 20u);

    std::optional<planet::HealpixInitialState> initial = planet_loom::GenerateProceduralHealpixState(
        activePreset, options->Order, plateCount, options->Seed, storage);
    if (!initial.has_value())
    {
        std::println(stderr, "PlanetGenLoom: failed to generate procedural state for preset '{}'",
                     planet_loom::PlanetPresetName(activePreset));
        return 1;
    }

    if (RiftWanted(*options))
    {
        planet_loom::AddRiftSlots(*initial, planet_loom::k_DefaultRiftSlots, storage);
    }

    if (options->Live)
    {
        return planet_loom::RunLivePlanetApp(arguments, ToLiveOptions(*options), *initial);
    }

    if (options->ToolPort >= 0)
    {
        return planet_loom::RunHeadlessToolApp(arguments, ToLiveOptions(*options), *initial);
    }

    if (!options->RecordDir.empty())
    {
        bool validation = true;
#ifdef NDEBUG
        validation = false;
#endif
        if (options->ValidationFull.has_value())
        {
            validation = *options->ValidationFull;
        }

        const planet_loom::PlanetRecordOptions recordOptions
        {
            .OutputDir = options->RecordDir,
            .Prefix = options->RecordPrefix,
            .Layers = options->RecordLayers,
            .Layout = options->RecordLayout,
            .Preset = options->Preset,
            .Shaping = options->Shaping.value_or(planet_loom::ShapingPreset::Legacy),
            .Seed = options->Seed,
            .Order = options->Order,
            .Steps = options->Steps,
            .Dt = options->Dt,
            .Width = options->Width,
            .Height = options->Height,
            .Projection = options->Projection,
            .RecordEvery = options->RecordEvery,
            .FrameRate = options->RecordFps,
            .ConstantQp = options->RecordQp,
            .GopLength = options->RecordGop,
            .QualityLevel = options->RecordQuality,
            .QueueOverride = options->RecordQueue,
            .RawAnnexB = options->RecordRaw,
            .Words = options->Words,
            .ValidationFull = validation,
            .Timestamps = options->Timestamps,
            .PlumesEnabled = options->PlumesEnabled,
            .RiftEnabled = RiftWanted(*options),
            .ErosionEnabled = ErosionWanted(*options),
            .Explain = options->Explain,
        };
        return planet_loom::RunRecordSimulation(arguments, recordOptions, *initial) ? 0 : 1;
    }

    const bool needSnapshot = options->SelfVerify;
    VerifySnapshot firstSnapshot;

    if (!RunLoomSimulation(arguments, *options, *initial, needSnapshot ? &firstSnapshot : nullptr))
    {
        return 1;
    }

    if (!needSnapshot)
    {
        return 0;
    }

    VerifySnapshot secondSnapshot;

    if (!RunLoomSimulation(arguments, *options, *initial, &secondSnapshot))
    {
        return 1;
    }

    const size_t ownersDiffs = CountByteDiffs(firstSnapshot.Owners, secondSnapshot.Owners);
    const size_t flagsDiffs = CountByteDiffs(firstSnapshot.CrustFlags, secondSnapshot.CrustFlags);
    const DiffReport stateDiffs = CompareFloat4Buffer(firstSnapshot.CrustState, secondSnapshot.CrustState, true);
    const DiffReport rotDiffs = CompareFloat4Buffer(firstSnapshot.Rotations, secondSnapshot.Rotations, false);
    const DiffReport poleDiffs = CompareFloat4Buffer(firstSnapshot.PoleRates, secondSnapshot.PoleRates, false);

    std::println("=== Self-Verify Determinism Check ({} steps) ===", options->Steps);
    std::println("  Owners     : {} byte diffs (of {} bytes)", ownersDiffs, firstSnapshot.Owners.size());
    std::println("  CrustFlags : {} byte diffs (of {} bytes)", flagsDiffs, firstSnapshot.CrustFlags.size());
    std::println("  CrustState : {} byte diffs, {} float4 diffs (>1e-5, max={:.3g})",
                 stateDiffs.ByteDiffs, stateDiffs.FloatDiffs, stateDiffs.MaxAbsFloatDiff);
    std::println("  Rotations  : {} byte diffs, {} float4 diffs (>1e-5, max={:.3g})",
                 rotDiffs.ByteDiffs, rotDiffs.FloatDiffs, rotDiffs.MaxAbsFloatDiff);
    std::println("  PoleRates  : {} byte diffs, {} float4 diffs (>1e-5, max={:.3g})",
                 poleDiffs.ByteDiffs, poleDiffs.FloatDiffs, poleDiffs.MaxAbsFloatDiff);

    const size_t ownersOutOfRange = CountOwnersOutOfRange(firstSnapshot.Owners, initial->PlateCount);
    std::println("  Owners plate ids out of range [-1, {}): {} points", initial->PlateCount, ownersOutOfRange);

    if (ownersOutOfRange != 0u)
    {
        std::println(stderr, "FAIL: Owners names plates that do not exist.");
        return 1;
    }

    const bool exactMatch = ownersDiffs == 0u &&
                            flagsDiffs == 0u &&
                            stateDiffs.ByteDiffs == 0u &&
                            rotDiffs.ByteDiffs == 0u &&
                            poleDiffs.ByteDiffs == 0u;

    const bool floatMatch = ownersDiffs == 0u &&
                            flagsDiffs == 0u &&
                            stateDiffs.FloatDiffs == 0u &&
                            rotDiffs.FloatDiffs == 0u &&
                            poleDiffs.FloatDiffs == 0u;

    if (exactMatch)
    {
        std::println("PASS: bit-exact parity across all 5 buffers.");
        return 0;
    }

    if (floatMatch)
    {
        std::println(stderr, "FAIL: float-tolerant match only (non-zero byte diffs).");
        return 1;
    }

    std::println(stderr, "FAIL: parity mismatch detected.");
    return 1;
}
