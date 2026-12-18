#include "ErosionOptions.hpp"
#include <charconv>
#include <format>
#include <iostream>
#include <string_view>

namespace
{
    [[nodiscard]] bool ParseDouble(std::string_view text, double& out_value) noexcept;
    [[nodiscard]] bool ParseInt32(std::string_view text, int32_t& out_value) noexcept;
    void PrintUsage();
}

namespace planet::erosion
{
    RunOptions DefaultOptions() noexcept
    {
        return RunOptions
        {
            .PatchDir = {},
            .OutputDir = {},
            .StrataModelPath = std::nullopt,
            .Steps = 200,
            .DtYr = 15000.0,
            .AreaSolver = AreaMode::Jacobi,
            .FillPasses = 16,
            .FillLdsIters = 16,
            .AreaPasses = 8,
            .AreaLdsIters = 16,
            .StreamPasses = 6,
            .StreamLdsIters = 16,
            .MfdExponent = 1.1,
            .PerturbM = 5.0,
            .BaseK = 1.0e-6,
            .StreamM = 0.5,
            .StreamN = 1.0,
            .BaseDiffusivity = 1.0e-2,
            .DefaultTalusDeg = 40.0,
            .DefaultScreeDeg = 35.0,
            .TalusRelax = 0.5,
            .DepositionG = 0.0,
            .FillEpsM = 1.0e-3,
            .SeaLevelOffsetM = 0.0,
            .UpliftScale = 1.0,
            .PrecipScale = 1.0,
            .ValidationFull = false,
        };
    }

    bool ParseOptions(std::span<char* const> arguments, RunOptions& out_options)
    {
        out_options = DefaultOptions();

        for (size_t i = 1u; i < arguments.size(); ++i)
        {
            const std::string_view arg{ arguments[i] };

            if (arg == "--help" || arg == "-h")
            {
                PrintUsage();
                return false;
            }

            const size_t eqPos = arg.find('=');
            const std::string_view key = (eqPos == std::string_view::npos) ? arg : arg.substr(0u, eqPos);
            std::string_view val;

            if (eqPos != std::string_view::npos)
            {
                val = arg.substr(eqPos + 1u);
            }
            else if (i + 1u < arguments.size() && key != "--validation-full")
            {
                val = std::string_view{ arguments[++i] };
            }

            if (key == "--patch-dir")
            {
                out_options.PatchDir = std::filesystem::path{ val };
            }
            else if (key == "--out")
            {
                out_options.OutputDir = std::filesystem::path{ val };
            }
            else if (key == "--strata-model")
            {
                out_options.StrataModelPath = std::filesystem::path{ val };
            }
            else if (key == "--steps")
            {
                if (!ParseInt32(val, out_options.Steps) || out_options.Steps <= 0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --steps '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--dt-yr")
            {
                if (!ParseDouble(val, out_options.DtYr) || out_options.DtYr <= 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --dt-yr '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--area-mode")
            {
                if (val == "jacobi")
                {
                    out_options.AreaSolver = AreaMode::Jacobi;
                }
                else if (val == "exact")
                {
                    out_options.AreaSolver = AreaMode::Exact;
                }
                else
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --area-mode '{}' (use jacobi|exact)\n", val);
                    return false;
                }
            }
            else if (key == "--fill-passes")
            {
                if (!ParseInt32(val, out_options.FillPasses) || out_options.FillPasses < 2)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --fill-passes '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--fill-lds-iters")
            {
                if (!ParseInt32(val, out_options.FillLdsIters) || out_options.FillLdsIters < 1)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --fill-lds-iters '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--area-passes")
            {
                if (!ParseInt32(val, out_options.AreaPasses) || out_options.AreaPasses < 2)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --area-passes '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--area-lds-iters")
            {
                if (!ParseInt32(val, out_options.AreaLdsIters) || out_options.AreaLdsIters < 1)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --area-lds-iters '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--stream-passes")
            {
                if (!ParseInt32(val, out_options.StreamPasses) || out_options.StreamPasses < 2)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --stream-passes '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--mfd-p")
            {
                if (!ParseDouble(val, out_options.MfdExponent) || out_options.MfdExponent < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --mfd-p '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--perturb-m")
            {
                if (!ParseDouble(val, out_options.PerturbM) || out_options.PerturbM < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --perturb-m '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--base-k")
            {
                if (!ParseDouble(val, out_options.BaseK) || out_options.BaseK <= 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --base-k '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--stream-m")
            {
                if (!ParseDouble(val, out_options.StreamM))
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --stream-m '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--stream-n")
            {
                if (!ParseDouble(val, out_options.StreamN))
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --stream-n '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--diffusivity")
            {
                if (!ParseDouble(val, out_options.BaseDiffusivity) || out_options.BaseDiffusivity < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --diffusivity '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--talus-deg")
            {
                if (!ParseDouble(val, out_options.DefaultTalusDeg))
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --talus-deg '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--scree-deg")
            {
                if (!ParseDouble(val, out_options.DefaultScreeDeg))
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --scree-deg '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--talus-relax")
            {
                if (!ParseDouble(val, out_options.TalusRelax) || out_options.TalusRelax < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --talus-relax '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--deposition-g")
            {
                if (!ParseDouble(val, out_options.DepositionG) || out_options.DepositionG < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --deposition-g '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--sea-level-offset-m")
            {
                if (!ParseDouble(val, out_options.SeaLevelOffsetM))
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --sea-level-offset-m '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--uplift-scale")
            {
                if (!ParseDouble(val, out_options.UpliftScale))
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --uplift-scale '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--precip-scale")
            {
                if (!ParseDouble(val, out_options.PrecipScale))
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --precip-scale '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--validation-full")
            {
                out_options.ValidationFull = true;
            }
            else
            {
                std::cerr << std::format("PlanetErosionPatch: unknown option '{}'\n", arg);
                return false;
            }
        }

        if (out_options.PatchDir.empty() || out_options.OutputDir.empty())
        {
            std::cerr << "PlanetErosionPatch: --patch-dir and --out are required\n";
            PrintUsage();
            return false;
        }

        // Ping-pong passes must be even so the final result always lands in buffer A.
        if ((out_options.FillPasses & 1) != 0)
        {
            ++out_options.FillPasses;
        }

        if ((out_options.AreaPasses & 1) != 0)
        {
            ++out_options.AreaPasses;
        }

        if ((out_options.StreamPasses & 1) != 0)
        {
            ++out_options.StreamPasses;
        }

        return true;
    }
}

namespace
{
    bool ParseDouble(std::string_view text, double& out_value) noexcept
    {
        const char* const begin = text.data();
        const char* const end = begin + text.size();
        const std::from_chars_result res = std::from_chars(begin, end, out_value);
        return (res.ec == std::errc{}) && (res.ptr == end);
    }

    bool ParseInt32(std::string_view text, int32_t& out_value) noexcept
    {
        const char* const begin = text.data();
        const char* const end = begin + text.size();
        const std::from_chars_result res = std::from_chars(begin, end, out_value);
        return (res.ec == std::errc{}) && (res.ptr == end);
    }

    void PrintUsage()
    {
        std::cerr <<
            "Usage: PlanetErosionPatch --patch-dir=<dir> --out=<dir> [options]\n"
            "  --steps=N                Simulation steps (default 200)\n"
            "  --dt-yr=F                Time step in years (default 15000)\n"
            "  --area-mode=exact|jacobi Drainage area solver (default exact)\n"
            "  --fill-passes=N          Planchon-Darboux dispatches per step (default 16)\n"
            "  --area-passes=N          Area dispatches per step (default 32)\n"
            "  --strata-model=<json>    Optional ddStrata JSON model\n"
            "  --deposition-g=F         Yuan 2019 deposition factor (default 0)\n"
            "  --sea-level-offset-m=F   Sea level offset for ria lowstands (default 0)\n"
            "  --validation-full        Enable Vulkan ValidationLayers::Full\n";
    }
}
