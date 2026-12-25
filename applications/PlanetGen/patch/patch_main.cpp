#include "PatchIo.hpp"
#include "PatchTransforms.hpp"
#include "PatchTypes.hpp"
#include "cli/CommandLine.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <optional>
#include <span>
#include <string>

namespace
{
    constexpr std::array<foundation::cli::NamedValue<planet::patch::CoverRule>, 2> k_CoverChoices
    {
        foundation::cli::NamedValue<planet::patch::CoverRule>{ "terrane", planet::patch::CoverRule::TerraneMean },
        foundation::cli::NamedValue<planet::patch::CoverRule>{ "net", planet::patch::CoverRule::NetOfWear },
    };

    struct CliOptions
    {
        std::filesystem::path RunDir;
        std::filesystem::path OutDir;
        std::optional<int32_t> FrameIndex;
        std::optional<double> TargetTimeMy;
        std::array<double, 2> CenterLatLon{ 0.0, 0.0 };
        double SizeKm{ 640.0 };
        int32_t InnerPx{ 512 };
        double MarginFrac{ 0.25 };
        std::optional<int32_t> MarginPxOverride;
        double InflowContext{ 2.5 };
        bool UseL0ConnectedOcean{ true };
        bool KeepEnclosedOcean{ false };
        bool EmitStrata{ true };
        double MinTerraneKm2{ 6500.0 };
        double SeamSoftness{ 1.0 };
        double FaultHealMy{ 100.0 };
        planet::patch::CoverRule Cover{ planet::patch::CoverRule::NetOfWear };
    };

    void PrintCliError(const foundation::cli::CliResult& result, const foundation::cli::CommandLine& cmd);
}

int main(int argc, char** argv)
{
    CliOptions opts{};
    foundation::cli::CommandLine cmd(std::span<char* const>{ argv, static_cast<size_t>(argc) });
    foundation::cli::FlagSet flags("PlanetPatchExtract");

    flags
        .Value("run", opts.RunDir, "dir", "Continuum sphere capture directory containing raw_frames.json.")
        .Require("run")
        .Value("out", opts.OutDir, "dir", "Output patch directory.")
        .Require("out")
        .List("center", opts.CenterLatLon, "lat,lon", "Patch center in degrees (latitude,longitude).")
        .Require("center")
        .Value("frame", opts.FrameIndex, foundation::cli::ValueRange<int32_t>{ 0, 1'000'000 }, "N",
               "Zero-based raw frame index to extract.")
        .Value("t-my", opts.TargetTimeMy, foundation::cli::ValueRange<double>{ 0.0, 1.0e6 }, "My",
               "Target simulation time in My (nearest frame is selected).")
        .Value("size-km", opts.SizeKm, foundation::cli::ValueRange<double>{ 1.0, 20000.0 }, "km",
               "Inner patch width in km (default 640).")
        .Value("px", opts.InnerPx, foundation::cli::ValueRange<int32_t>{ 16, 8192 }, "N",
               "Inner patch pixels per side (default 512).")
        .Value("margin", opts.MarginFrac, foundation::cli::ValueRange<double>{ 0.0, 2.0 }, "frac",
               "Margin fraction per side (default 0.25).")
        .Value("margin-px", opts.MarginPxOverride, foundation::cli::ValueRange<int32_t>{ 0, 4096 }, "N",
               "Explicit margin in pixels (overrides --margin).")
        .Value("inflow-context", opts.InflowContext, foundation::cli::ValueRange<double>{ 0.0, 10.0 }, "mult",
               "Context grid width multiple for edge inflow (default 2.5; 0 disables).")
        .Value("min-terrane-km2", opts.MinTerraneKm2, foundation::cli::ValueRange<double>{ 0.0, 1.0e6 }, "km2",
               "Smaller pieces of a terrane join their neighbour (default 6500; 0 disables).")
        .Value("seam-softness", opts.SeamSoftness, foundation::cli::ValueRange<double>{ 0.0, 10.0 }, "mult",
               "How much softer the seams between terranes are (default 1; 0 disables).")
        .Value("fault-heal-my", opts.FaultHealMy, foundation::cli::ValueRange<double>{ 0.0, 10000.0 }, "My",
               "Time in which old faults and seams heal by half (default 100; 0 = nothing heals).")
        .Choice("cover", opts.Cover, std::span<const foundation::cli::NamedValue<planet::patch::CoverRule>>{ k_CoverChoices },
                "Where the thickness of the cover comes from (default net).")
        .Toggle("l0-connected-ocean", opts.UseL0ConnectedOcean,
                "Run global L0 connected-ocean flood before sampling (default on).")
        .Toggle("keep-enclosed-ocean", opts.KeepEnclosedOcean,
                "Keep below-sea ponds inside the patch as ocean (default off).")
        .Toggle("strata", opts.EmitStrata,
                "Emit strata_model.json alongside patch fields (default on).");

    const foundation::cli::CliResult claimRes = cmd.Claim(flags);

    if (!claimRes.Succeeded())
    {
        PrintCliError(claimRes, cmd);
        return 1;
    }

    const foundation::cli::CliResult finishRes = cmd.Finish();

    if (finishRes.Code == foundation::cli::CliCode::HelpRequested)
    {
        std::cout << cmd.Usage();
        return 0;
    }

    if (!finishRes.Succeeded())
    {
        PrintCliError(finishRes, cmd);
        return 1;
    }

    if (!opts.FrameIndex.has_value() && !opts.TargetTimeMy.has_value())
    {
        std::cerr << "PlanetPatchExtract: either --frame=<N> or --t-my=<My> is required.\n\n" << cmd.Usage();
        return 1;
    }

    if (opts.CenterLatLon[0] < -90.0 || opts.CenterLatLon[0] > 90.0)
    {
        std::cerr << std::format("PlanetPatchExtract: --center latitude {} must be in [-90, 90].\n", opts.CenterLatLon[0]);
        return 1;
    }

    planet::patch::PatchGridSpec spec{};
    spec.CenterLatDeg = opts.CenterLatLon[0];
    spec.CenterLonDeg = opts.CenterLatLon[1];
    spec.SizeKm = opts.SizeKm;
    spec.InnerPx = opts.InnerPx;
    spec.MarginPx = opts.MarginPxOverride.has_value()
        ? *opts.MarginPxOverride
        : static_cast<int32_t>(std::llround(opts.MarginFrac * static_cast<double>(opts.InnerPx)));
    spec.InflowContext = opts.InflowContext;
    spec.UseL0ConnectedOcean = opts.UseL0ConnectedOcean;
    spec.KeepEnclosedOcean = opts.KeepEnclosedOcean;
    spec.EmitStrata = opts.EmitStrata;
    spec.MinTerraneKm2 = opts.MinTerraneKm2;
    spec.SeamSoftness = opts.SeamSoftness;
    spec.FaultHealMy = opts.FaultHealMy;
    spec.Cover = opts.Cover;

    const int32_t frameIndex = opts.FrameIndex.value_or(-1);
    const double targetTimeMy = opts.TargetTimeMy.value_or(-1.0);

    const auto tStart = std::chrono::steady_clock::now();
    planet::patch::PatchResult<planet::patch::PatchGrid2D> patchRes =
        planet::patch::ExtractPatchPipeline(opts.RunDir, frameIndex, targetTimeMy, spec);

    if (!patchRes.has_value())
    {
        std::cerr << std::format("PlanetPatchExtract: extraction failed ({})\n", planet::patch::ToString(patchRes.error()));
        return 1;
    }

    const planet::patch::PatchGrid2D& patch = *patchRes;
    const planet::patch::PatchError writeErr =
        planet::patch::WritePatchDirectory(opts.OutDir, patch, opts.RunDir, spec.EmitStrata);

    if (writeErr != planet::patch::PatchError::Success)
    {
        std::cerr << std::format("PlanetPatchExtract: write failed ({})\n", planet::patch::ToString(writeErr));
        return 1;
    }

    const double elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tStart).count();
    const auto [minH, maxH] = std::minmax_element(patch.StartM.begin(), patch.StartM.end());
    const auto [minU, maxU] = std::minmax_element(patch.UMPerYr.begin(), patch.UMPerYr.end());

    int32_t oceanCells = 0;
    double inflowKm2 = 0.0;
    int32_t inflowPx = 0;

    for (size_t i = 0u; i < patch.Ocean.size(); ++i)
    {
        if (patch.Ocean[i] > 0.5f)
        {
            ++oceanCells;
        }

        if (patch.EdgeInflowM2[i] > 0.0f)
        {
            inflowKm2 += static_cast<double>(patch.EdgeInflowM2[i]) * 1.0e-6;
            ++inflowPx;
        }
    }

    const double landPct = 100.0 * (1.0 - static_cast<double>(oceanCells) / static_cast<double>(patch.Ocean.size()));
    std::cout << std::format(
        "PlanetPatchExtract: t={:.2f} My, {}x{} (margin {} px, dx={:.0f} m), land {:.1f}%, "
        "elev [{:.0f}, {:.0f}] m, U [{:.3f}, {:.3f}] mm/yr, inflow {:.0f} km2 ({} px), "
        "L0 enclosed basins={} cells, patch enclosed={} cells -> {} ({:.1f} ms)\n",
        patch.TimeMy, patch.Width, patch.Height, patch.MarginPx, patch.DxM, landPct,
        *minH, *maxH, *minU * 1000.0f, *maxU * 1000.0f, inflowKm2, inflowPx,
        patch.L0OceanStats.EnclosedBasinCells, patch.PatchOceanStats.EnclosedBasinCells,
        opts.OutDir.string(), elapsedMs);
    std::cout << std::format("PlanetPatchExtract: terranes on the planet: {} -> {} pieces, {} cells changed; basin rims: {} pixels raised\n",
                             patch.TerraneStats.PiecesBefore,
                             patch.TerraneStats.PiecesAfter,
                             patch.TerraneStats.ChangedCells,
                             patch.RimPixels);
    return 0;
}

namespace
{
    void PrintCliError(const foundation::cli::CliResult& result, const foundation::cli::CommandLine& cmd)
    {
        if (result.Flag.empty())
        {
            std::cerr << std::format("PlanetPatchExtract: {} ({})\n\n",
                                     result.Detail,
                                     foundation::cli::ToString(result.Code));
        }
        else
        {
            std::cerr << std::format("PlanetPatchExtract: {}: {} ({})\n\n",
                                     result.Flag,
                                     result.Detail,
                                     foundation::cli::ToString(result.Code));
        }

        std::cerr << cmd.Usage();
    }
}
