#include "PatchIo.hpp"
#include "PatchTransforms.hpp"
#include "PatchTypes.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <string>
#include <string_view>

namespace
{
    struct CliOptions
    {
        std::filesystem::path RunDir;
        std::filesystem::path OutDir;
        int32_t FrameIndex{ -1 };
        double TargetTimeMy{ -1.0 };
        double CenterLatDeg{ 0.0 };
        double CenterLonDeg{ 0.0 };
        bool HasCenter{ false };
        double SizeKm{ 640.0 };
        int32_t InnerPx{ 512 };
        double MarginFrac{ 0.25 };
        int32_t MarginPxOverride{ -1 };
        double InflowContext{ 2.5 };
        bool UseL0ConnectedOcean{ true };
        bool KeepEnclosedOcean{ false };
        bool EmitStrata{ true };
        bool ShowHelp{ false };
    };

    void PrintUsage();
    [[nodiscard]] bool ParseDouble(std::string_view sv, double& out_val);
    [[nodiscard]] bool ParseInt(std::string_view sv, int32_t& out_val);
    [[nodiscard]] bool ParseArgs(int argc, char** argv, CliOptions& out_opts);
}

int main(int argc, char** argv)
{
    CliOptions opts{};

    if (!ParseArgs(argc, argv, opts))
    {
        PrintUsage();
        return 1;
    }

    if (opts.ShowHelp)
    {
        PrintUsage();
        return 0;
    }

    if (opts.RunDir.empty() || opts.OutDir.empty() || !opts.HasCenter || (opts.FrameIndex < 0 && opts.TargetTimeMy < 0.0))
    {
        std::cerr << "PlanetPatchExtract: --run, --out, --center, and --frame or --t-my are required.\n";
        PrintUsage();
        return 1;
    }

    planet::patch::PatchGridSpec spec{};
    spec.CenterLatDeg = opts.CenterLatDeg;
    spec.CenterLonDeg = opts.CenterLonDeg;
    spec.SizeKm = opts.SizeKm;
    spec.InnerPx = opts.InnerPx;
    spec.MarginPx = (opts.MarginPxOverride >= 0)
        ? opts.MarginPxOverride
        : static_cast<int32_t>(std::llround(opts.MarginFrac * static_cast<double>(opts.InnerPx)));
    spec.InflowContext = opts.InflowContext;
    spec.UseL0ConnectedOcean = opts.UseL0ConnectedOcean;
    spec.KeepEnclosedOcean = opts.KeepEnclosedOcean;
    spec.EmitStrata = opts.EmitStrata;

    const auto tStart = std::chrono::steady_clock::now();
    planet::patch::PatchResult<planet::patch::PatchGrid2D> patchRes =
        planet::patch::ExtractPatchPipeline(opts.RunDir, opts.FrameIndex, opts.TargetTimeMy, spec);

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
    return 0;
}

namespace
{
    void PrintUsage()
    {
        std::cout
            << "Usage: PlanetPatchExtract --run=<dir> --out=<dir> --center=<lat,lon> (--frame=<N> | --t-my=<My>)\n"
            << "  --size-km=<km>            Inner patch width in km (default 640)\n"
            << "  --px=<N>                  Inner patch pixels per side (default 512)\n"
            << "  --margin=<frac>           Margin fraction per side (default 0.25)\n"
            << "  --margin-px=<N>           Explicit margin in pixels (overrides --margin)\n"
            << "  --inflow-context=<mult>   Context grid width multiple for edge inflow (default 2.5; 0 disables)\n"
            << "  --no-l0-connected-ocean   Disable global L0 connected-ocean flood\n"
            << "  --keep-enclosed-ocean     Keep below-sea ponds inside patch as ocean\n"
            << "  --no-strata               Do not emit strata_model.json\n";
    }

    bool ParseDouble(std::string_view sv, double& out_val)
    {
        const auto res = std::from_chars(sv.data(), sv.data() + sv.size(), out_val);
        return res.ec == std::errc{} && res.ptr == sv.data() + sv.size();
    }

    bool ParseInt(std::string_view sv, int32_t& out_val)
    {
        const auto res = std::from_chars(sv.data(), sv.data() + sv.size(), out_val);
        return res.ec == std::errc{} && res.ptr == sv.data() + sv.size();
    }

    bool ParseArgs(int argc, char** argv, CliOptions& out_opts)
    {
        for (int i = 1; i < argc; ++i)
        {
            const std::string_view arg{ argv[i] };

            if (arg == "--help" || arg == "-h")
            {
                out_opts.ShowHelp = true;
                return true;
            }

            if (arg == "--no-l0-connected-ocean")
            {
                out_opts.UseL0ConnectedOcean = false;
                continue;
            }

            if (arg == "--keep-enclosed-ocean")
            {
                out_opts.KeepEnclosedOcean = true;
                continue;
            }

            if (arg == "--no-strata")
            {
                out_opts.EmitStrata = false;
                continue;
            }

            std::string_view key = arg;
            std::string_view val{};
            const size_t eq = arg.find('=');

            if (eq != std::string_view::npos)
            {
                key = arg.substr(0, eq);
                val = arg.substr(eq + 1);
            }
            else if (i + 1 < argc)
            {
                val = std::string_view{ argv[++i] };
            }
            else
            {
                return false;
            }

            if (key == "--run")
            {
                out_opts.RunDir = std::filesystem::path{ val };
            }
            else if (key == "--out")
            {
                out_opts.OutDir = std::filesystem::path{ val };
            }
            else if (key == "--frame")
            {
                if (!ParseInt(val, out_opts.FrameIndex))
                {
                    return false;
                }
            }
            else if (key == "--t-my")
            {
                if (!ParseDouble(val, out_opts.TargetTimeMy))
                {
                    return false;
                }
            }
            else if (key == "--center")
            {
                const size_t comma = val.find(',');

                if (comma == std::string_view::npos ||
                    !ParseDouble(val.substr(0, comma), out_opts.CenterLatDeg) ||
                    !ParseDouble(val.substr(comma + 1), out_opts.CenterLonDeg))
                {
                    return false;
                }

                out_opts.HasCenter = true;
            }
            else if (key == "--size-km")
            {
                if (!ParseDouble(val, out_opts.SizeKm))
                {
                    return false;
                }
            }
            else if (key == "--px")
            {
                if (!ParseInt(val, out_opts.InnerPx))
                {
                    return false;
                }
            }
            else if (key == "--margin")
            {
                if (!ParseDouble(val, out_opts.MarginFrac))
                {
                    return false;
                }
            }
            else if (key == "--margin-px")
            {
                if (!ParseInt(val, out_opts.MarginPxOverride))
                {
                    return false;
                }
            }
            else if (key == "--inflow-context")
            {
                if (!ParseDouble(val, out_opts.InflowContext))
                {
                    return false;
                }
            }
            else
            {
                std::cerr << std::format("PlanetPatchExtract: unknown option '{}'\n", key);
                return false;
            }
        }

        return true;
    }
}
