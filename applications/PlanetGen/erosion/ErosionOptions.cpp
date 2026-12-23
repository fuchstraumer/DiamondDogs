#include "ErosionOptions.hpp"
#include "ErosionTypes.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>

namespace
{
    [[nodiscard]] bool ParseDouble(std::string_view text, double& out_value) noexcept;
    [[nodiscard]] bool ParseInt32(std::string_view text, int32_t& out_value) noexcept;
    [[nodiscard]] bool ParseLayerMask(std::string_view text, uint32_t& out_mask) noexcept;

    // Switches that only store a number (README, "Tuning knobs")
    struct TuningKnob
    {
        std::string_view Key;
        double planet::erosion::RunOptions::* Value;
        double Min;
        double Max;
        std::string_view Help;
    };

    constexpr std::array<TuningKnob, 15> k_TuningKnobs
    {
        TuningKnob{ "--ice-balance-gradient", &planet::erosion::RunOptions::IceBalanceGradient, 0.0, 0.1, "ice gain per year per metre above the snow line" },
        TuningKnob{ "--ice-max-gain", &planet::erosion::RunOptions::IceMaxAccumulationMYr, 0.0, 20.0, "most ice a cell gains, m/yr" },
        TuningKnob{ "--ice-max-melt", &planet::erosion::RunOptions::IceMaxAblationMYr, 0.0, 50.0, "most ice a cell melts, m/yr" },
        TuningKnob{ "--ice-sliding", &planet::erosion::RunOptions::IceSlidingFraction, 0.0, 0.95, "share of the ice flow that slides and cuts" },
        TuningKnob{ "--ice-climb-fade", &planet::erosion::RunOptions::IceClimbFadeStart, 0.0, 1.0, "bed slope toward the outlet where the cut starts to fade" },
        TuningKnob{ "--ice-climb-max", &planet::erosion::RunOptions::IceClimbMax, 0.0, 1.0, "bed slope toward the outlet where the cut ends" },
        TuningKnob{ "--headwater-m", &planet::erosion::RunOptions::HeadwaterM, 0.0, 5000.0, "length of slope above the start of a stream, m; 0 = off" },
        TuningKnob{ "--frost-k", &planet::erosion::RunOptions::FrostKBoost, 0.0, 10.0, "extra rock weakness at -2 C" },
        TuningKnob{ "--frost-creep", &planet::erosion::RunOptions::FrostDiffBoost, 0.0, 10.0, "extra soil creep at -2 C" },
        TuningKnob{ "--frost-talus", &planet::erosion::RunOptions::FrostTalusCut, 0.0, 0.9, "how much gentler scree gets at -2 C" },
        TuningKnob{ "--rebound", &planet::erosion::RunOptions::ReboundStrength, 0.0, 1.1, "isostatic rebound of the first level; 1 = physical, 0 = off" },
        TuningKnob{ "--plate-km", &planet::erosion::RunOptions::PlateKm, 0.0, 120.0, "elastic thickness of the plate that spreads it; 0 = each cell alone" },
        TuningKnob{ "--lake-min-depth", &planet::erosion::RunOptions::LakeMinDepthM, 0.0, 1.0e6, "m; a lake at least this deep is handed to the next level, a smaller one is a seasonal pond" },
        TuningKnob{ "--lake-mud", &planet::erosion::RunOptions::LakeMud, 0.0, 1000.0, "how fast mud levels out under lakes; 1 = default, 0 = off" },
        TuningKnob{ "--anchor-max", &planet::erosion::RunOptions::AnchorMaxMmYr, 0.0, 50.0, "fastest anchor correction, mm/yr" },
    };
    void PrintUsage();
}

namespace planet::erosion
{
    RunOptions DefaultOptions() noexcept
    {
        return RunOptions
        {
            .PatchDir = {},
            .ParentDir = {},
            .OutputDir = {},
            .StrataModelPath = std::nullopt,
            .Steps = 200,
            .DtYr = 15000.0,
            .FillPasses = 8,
            .FillLdsIters = 8,
            .AreaPasses = 256,
            .AreaLdsIters = 8,
            .StreamPasses = 8,
            .StreamLdsIters = 8,
            .TalusPasses = 8,
            .MfdExponent = 1.1,
            .PerturbM = 5.0,
            .BaseK = 7.0e-6,
            .StreamM = 0.5,
            .StreamN = 1.0,
            .BaseDiffusivity = 0.3,
            .DefaultTalusDeg = 40.0,
            .DefaultScreeDeg = 35.0,
            .TalusRelax = 0.5,
            .DepositionG = 1.0,
            .SedimentKFactor = 4.0,
            .FillEpsM = 1.0e-3,
            .SeaLevelOffsetM = 0.0,
            .SeaSwingM = 0.0,
            .SeaPeriodYr = 100000.0,
            .CoastalStrength = 1.0,
            .WindX = 0.0,
            .WindY = 0.0,
            .HasWindOverride = false,
            .GlacialStrength = 1.0,
            .GlacialFirstLevel = 1,
            .IceBalanceGradient = 0.007,
            .IceMaxAccumulationMYr = 2.0,
            .IceMaxAblationMYr = 10.0,
            .IceSlidingFraction = 0.5,
            .IceClimbFadeStart = 0.014,
            .IceClimbMax = 0.02,
            .HeadwaterM = 156.25,
            .FrostKBoost = 1.25,
            .FrostDiffBoost = 0.60,
            .FrostTalusCut = 0.15,
            .SeaLevelTempC = 15.0,
            .HasTempOverride = false,
            .LateralStrength = 1.0,
            .OrographicStrength = 0.0,
            .OrographicPeriod = 25,
            .OrographicWindMs = 12.0,
            .OrographicTauS = 1000.0,
            .OrographicNm = 0.005,
            .OrographicHwM = 2500.0,
            .OrographicMinPrecip = 0.15,
            .ShelfWidthKm = 80.0,
            .UpliftScale = 1.0,
            .ReboundStrength = 1.0,
            .PlateKm = 40.0,
            .PrecipScale = 1.0,
            .MaxDevM = 0.0,
            .AnchorBlock = 0,
            .ParentAnchorBlock = 0,
            .AnchorMaxMmYr = 2.0,
            .Lakes = true,
            .LakeTrap = true,
            .LakeEvery = 1,
            .LakeEvapM = 1.2,
            .LakeSeepScale = 1.0,
            .LakeMinDepthM = 10.0,
            .LakeMud = 1.0,
            .EdgeFollow = true,
            .RecordFrames = false,
            .RecordFromStep = 0,
            .CascadeLevels = 1,
            .RoiCenterX = 0.5,
            .RoiCenterY = 0.5,
            .FinePerturbM = 40.0,
            .FineUOctave = 0.0,
            .FineResponseTimes = 9.0,
            .FineDiffusivity = 0.002,
            .ChannelHeadCM2 = 4500.0,
            .ChannelHeadKm2 = 1.0,
            .GpuAmplify = false,
            .AmpFoldURel = 30.0,
            .AmpSegmentKm = 70.0,
            .AmpOldBeltKBoost = 4.0,
            .AmpOldBeltExhumLo = 3.0,
            .AmpOldBeltExhumHi = 9.0,
            .AmpPlainsURel = 2.0,
            .AmpVolcanoes = true,
            .AmpVolcanoKMult = 0.3,
            .AmpSeed = 41,
            .ValidationFull = false,
            .Audit = false,
            .LayerMask = k_LayerAll,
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
            else if (i + 1u < arguments.size() &&
                     key != "--validation-full" &&
                     key != "--audit" &&
                     key != "--gpu-amplify" &&
                     key != "--amp-volcanoes" &&
                     key != "--no-amp-volcanoes" &&
                     key != "--no-orographic")
            {
                val = std::string_view{ arguments[++i] };
            }

            if (key == "--patch-dir")
            {
                out_options.PatchDir = std::filesystem::path{ val };
            }
            else if (key == "--parent-dir")
            {
                out_options.ParentDir = std::filesystem::path{ val };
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
                // The implicit stream solve is linear in the slope, so only n = 1 is implemented.
                if (!ParseDouble(val, out_options.StreamN) || out_options.StreamN != 1.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --stream-n '{}' (only 1 is implemented)\n", val);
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
            else if (key == "--talus-passes")
            {
                if (!ParseInt32(val, out_options.TalusPasses) || out_options.TalusPasses < 0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --talus-passes '{}'\n", val);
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
            else if (key == "--sediment-k-factor")
            {
                if (!ParseDouble(val, out_options.SedimentKFactor) || out_options.SedimentKFactor < 1.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --sediment-k-factor '{}' (must be >= 1)\n", val);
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
            else if (key == "--sea-swing-m")
            {
                if (!ParseDouble(val, out_options.SeaSwingM) || out_options.SeaSwingM < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --sea-swing-m '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--sea-period-yr")
            {
                if (!ParseDouble(val, out_options.SeaPeriodYr) || out_options.SeaPeriodYr <= 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --sea-period-yr '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--coastal-strength")
            {
                if (!ParseDouble(val, out_options.CoastalStrength) || out_options.CoastalStrength < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --coastal-strength '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--wind-x")
            {
                if (!ParseDouble(val, out_options.WindX))
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --wind-x '{}'\n", val);
                    return false;
                }

                out_options.HasWindOverride = true;
            }
            else if (key == "--wind-y")
            {
                if (!ParseDouble(val, out_options.WindY))
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --wind-y '{}'\n", val);
                    return false;
                }

                out_options.HasWindOverride = true;
            }
            else if (key == "--glacial-strength")
            {
                if (!ParseDouble(val, out_options.GlacialStrength) || out_options.GlacialStrength < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --glacial-strength '{}'\n", val);
                    return false;
                }
            }
            else if (const auto knob = std::ranges::find(k_TuningKnobs, key, &TuningKnob::Key); knob != k_TuningKnobs.end())
            {
                double& target = out_options.*(knob->Value);

                if (!ParseDouble(val, target) || target < knob->Min || target > knob->Max)
                {
                    std::cerr << std::format("PlanetErosionPatch: {} must be in [{}, {}], got '{}'\n", key, knob->Min, knob->Max, val);
                    return false;
                }
            }
            else if (key == "--glacial-first-level")
            {
                if (!ParseInt32(val, out_options.GlacialFirstLevel) || out_options.GlacialFirstLevel < 0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --glacial-first-level '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--sea-level-temp-c")
            {
                if (!ParseDouble(val, out_options.SeaLevelTempC))
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --sea-level-temp-c '{}'\n", val);
                    return false;
                }

                out_options.HasTempOverride = true;
            }
            else if (key == "--lateral-strength")
            {
                if (!ParseDouble(val, out_options.LateralStrength) || out_options.LateralStrength < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --lateral-strength '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--orographic-strength")
            {
                if (!ParseDouble(val, out_options.OrographicStrength) || out_options.OrographicStrength < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --orographic-strength '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--no-orographic")
            {
                out_options.OrographicStrength = 0.0;
            }
            else if (key == "--orographic-period")
            {
                if (!ParseInt32(val, out_options.OrographicPeriod) || out_options.OrographicPeriod < 0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --orographic-period '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--orographic-wind-ms")
            {
                if (!ParseDouble(val, out_options.OrographicWindMs) || out_options.OrographicWindMs < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --orographic-wind-ms '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--orographic-tau-s")
            {
                if (!ParseDouble(val, out_options.OrographicTauS) || out_options.OrographicTauS < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --orographic-tau-s '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--orographic-nm")
            {
                if (!ParseDouble(val, out_options.OrographicNm) || out_options.OrographicNm <= 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --orographic-nm '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--orographic-hw-m")
            {
                if (!ParseDouble(val, out_options.OrographicHwM) || out_options.OrographicHwM < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --orographic-hw-m '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--orographic-min-precip")
            {
                if (!ParseDouble(val, out_options.OrographicMinPrecip) || out_options.OrographicMinPrecip < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --orographic-min-precip '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--shelf-width-km")
            {
                if (!ParseDouble(val, out_options.ShelfWidthKm) || out_options.ShelfWidthKm < 1.0 || out_options.ShelfWidthKm > 400.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --shelf-width-km '{}' (1 to 400)\n", val);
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
            else if (key == "--max-dev-m")
            {
                if (!ParseDouble(val, out_options.MaxDevM) || out_options.MaxDevM < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --max-dev-m '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--lakes")
            {
                int32_t on = 0;
                if (!ParseInt32(val, on) || on < 0 || on > 1)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --lakes '{}'\n", val);
                    return false;
                }
                out_options.Lakes = (on != 0);
            }
            else if (key == "--edge-follow")
            {
                int32_t on = 0;
                if (!ParseInt32(val, on) || on < 0 || on > 1)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --edge-follow '{}'\n", val);
                    return false;
                }
                out_options.EdgeFollow = (on != 0);
            }
            else if (key == "--lake-every")
            {
                if (!ParseInt32(val, out_options.LakeEvery) || out_options.LakeEvery < 1)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --lake-every '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--lake-trap")
            {
                int32_t on = 0;
                if (!ParseInt32(val, on) || on < 0 || on > 1)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --lake-trap '{}'\n", val);
                    return false;
                }
                out_options.LakeTrap = (on != 0);
            }
            else if (key == "--lake-evap-m")
            {
                if (!ParseDouble(val, out_options.LakeEvapM) || out_options.LakeEvapM < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --lake-evap-m '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--lake-seep-scale")
            {
                if (!ParseDouble(val, out_options.LakeSeepScale) || out_options.LakeSeepScale < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --lake-seep-scale '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--anchor-block")
            {
                if (!ParseInt32(val, out_options.AnchorBlock) || out_options.AnchorBlock < 0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --anchor-block '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--parent-anchor-block")
            {
                if (!ParseInt32(val, out_options.ParentAnchorBlock) || out_options.ParentAnchorBlock < 0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --parent-anchor-block '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--cascade-levels")
            {
                if (!ParseInt32(val, out_options.CascadeLevels) || out_options.CascadeLevels < 1 || out_options.CascadeLevels > 5)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --cascade-levels '{}' (use 1..4, or 2..5 with --parent-dir)\n", val);
                    return false;
                }
            }
            else if (key == "--roi-x")
            {
                if (!ParseDouble(val, out_options.RoiCenterX) || out_options.RoiCenterX < 0.0 || out_options.RoiCenterX > 1.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --roi-x '{}' (use 0..1)\n", val);
                    return false;
                }
            }
            else if (key == "--roi-y")
            {
                if (!ParseDouble(val, out_options.RoiCenterY) || out_options.RoiCenterY < 0.0 || out_options.RoiCenterY > 1.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --roi-y '{}' (use 0..1)\n", val);
                    return false;
                }
            }
            else if (key == "--fine-perturb-m")
            {
                if (!ParseDouble(val, out_options.FinePerturbM) || out_options.FinePerturbM < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --fine-perturb-m '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--fine-response-times")
            {
                if (!ParseDouble(val, out_options.FineResponseTimes) || out_options.FineResponseTimes <= 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --fine-response-times '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--fine-diffusivity")
            {
                if (!ParseDouble(val, out_options.FineDiffusivity) || out_options.FineDiffusivity < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --fine-diffusivity '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--channel-head-c-m2")
            {
                if (!ParseDouble(val, out_options.ChannelHeadCM2) || out_options.ChannelHeadCM2 < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --channel-head-c-m2 '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--channel-head-km2")
            {
                if (!ParseDouble(val, out_options.ChannelHeadKm2) || out_options.ChannelHeadKm2 < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --channel-head-km2 '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--fine-u-octave")
            {
                if (!ParseDouble(val, out_options.FineUOctave) || out_options.FineUOctave < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --fine-u-octave '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--gpu-amplify")
            {
                out_options.GpuAmplify = true;
            }
            else if (key == "--amp-fold-u-rel")
            {
                if (!ParseDouble(val, out_options.AmpFoldURel) || out_options.AmpFoldURel < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --amp-fold-u-rel '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--amp-segment-km")
            {
                if (!ParseDouble(val, out_options.AmpSegmentKm) || out_options.AmpSegmentKm < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --amp-segment-km '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--amp-old-belt-k-boost")
            {
                if (!ParseDouble(val, out_options.AmpOldBeltKBoost) || out_options.AmpOldBeltKBoost < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --amp-old-belt-k-boost '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--amp-old-belt-exhum-lo")
            {
                if (!ParseDouble(val, out_options.AmpOldBeltExhumLo) || out_options.AmpOldBeltExhumLo < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --amp-old-belt-exhum-lo '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--amp-old-belt-exhum-hi")
            {
                if (!ParseDouble(val, out_options.AmpOldBeltExhumHi) || out_options.AmpOldBeltExhumHi <= 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --amp-old-belt-exhum-hi '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--amp-plains-u-rel")
            {
                if (!ParseDouble(val, out_options.AmpPlainsURel) || out_options.AmpPlainsURel < 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --amp-plains-u-rel '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--amp-volcanoes")
            {
                out_options.AmpVolcanoes = true;
            }
            else if (key == "--no-amp-volcanoes")
            {
                out_options.AmpVolcanoes = false;
            }
            else if (key == "--amp-volcano-k-mult")
            {
                if (!ParseDouble(val, out_options.AmpVolcanoKMult) || out_options.AmpVolcanoKMult <= 0.0)
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --amp-volcano-k-mult '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--amp-seed")
            {
                if (!ParseInt32(val, out_options.AmpSeed))
                {
                    std::cerr << std::format("PlanetErosionPatch: invalid --amp-seed '{}'\n", val);
                    return false;
                }
            }
            else if (key == "--fft-selftest")
            {
                out_options.FftSelftestDir = std::filesystem::path{ val };
            }
            else if (key == "--validation-full")
            {
                out_options.ValidationFull = true;
            }
            else if (key == "--audit")
            {
                out_options.Audit = true;
            }
            else if (key == "--layers")
            {
                if (!ParseLayerMask(val, out_options.LayerMask))
                {
                    std::cerr << std::format(
                        "PlanetErosionPatch: invalid --layers '{}' (use comma-separated uplift,fluvial,diffuse,talus,lateral,coastal,glacial,orographic,amplify,rebound,all,none)\n",
                        val);
                    return false;
                }
            }
            else
            {
                std::cerr << std::format("PlanetErosionPatch: unknown option '{}'\n", arg);
                return false;
            }
        }

        if (out_options.IceClimbFadeStart >= out_options.IceClimbMax)
        {
            std::cerr << "PlanetErosionPatch: --ice-climb-fade must be smaller than --ice-climb-max\n";
            return false;
        }

        if (out_options.FftSelftestDir.has_value())
        {
            return true;
        }

        if (out_options.PatchDir.empty() || out_options.OutputDir.empty())
        {
            std::cerr << "PlanetErosionPatch: --patch-dir and --out are required\n";
            PrintUsage();
            return false;
        }

        const int32_t parentLevels = out_options.ParentDir.empty() ? 0 : 1;

        if ((out_options.CascadeLevels <= parentLevels) || (out_options.CascadeLevels > parentLevels + 4))
        {
            std::cerr << std::format("PlanetErosionPatch: --cascade-levels={} is out of range (use 1..4, or 2..5 with --parent-dir)\n",
                                     out_options.CascadeLevels);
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

        if (out_options.TalusPasses > 0 && (out_options.TalusPasses & 1) != 0)
        {
            ++out_options.TalusPasses;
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

    bool ParseLayerMask(std::string_view text, uint32_t& out_mask) noexcept
    {
        using namespace planet::erosion;

        if (text.empty())
        {
            return false;
        }

        uint32_t mask = 0u;
        size_t pos = 0u;

        while (pos <= text.size())
        {
            const size_t comma = text.find(',', pos);
            const std::string_view token = (comma == std::string_view::npos) ? text.substr(pos) : text.substr(pos, comma - pos);

            if (token == "all")
            {
                mask = k_LayerAll;
            }
            else if (token == "none")
            {
                mask = 0u;
            }
            else if (token == "uplift")
            {
                mask |= k_LayerUplift;
            }
            else if (token == "fluvial")
            {
                mask |= k_LayerFluvial;
            }
            else if (token == "diffuse")
            {
                mask |= k_LayerDiffuse;
            }
            else if (token == "talus")
            {
                mask |= k_LayerTalus;
            }
            else if (token == "lateral")
            {
                mask |= k_LayerLateral;
            }
            else if (token == "coastal")
            {
                mask |= k_LayerCoastal;
            }
            else if (token == "glacial")
            {
                mask |= k_LayerGlacial;
            }
            else if (token == "orographic")
            {
                mask |= k_LayerOrographic;
            }
            else if (token == "amplify")
            {
                mask |= k_LayerAmplify;
            }
            else if (token == "rebound")
            {
                mask |= k_LayerRebound;
            }
            else
            {
                return false;
            }

            if (comma == std::string_view::npos)
            {
                break;
            }

            pos = comma + 1u;
        }

        out_mask = mask;
        return true;
    }

    void PrintUsage()
    {
        std::cerr <<
            "Usage: PlanetErosionPatch --patch-dir=<dir> --out=<dir> [options]\n"
            "  --fft-selftest=<dir>     Run the GPU FFT self-test, write .npy files, and exit (no patch needed)\n"
            "  --steps=N                Simulation steps (default 200)\n"
            "  --dt-yr=F                Time step in years (default 15000)\n"
            "  --fill-passes=N          Planchon-Darboux dispatches per step (default 8)\n"
            "  --fill-lds-iters=N       Inner wave iterations per fill pass (default 8)\n"
            "  --area-passes=N          Area dispatches per step (default 256)\n"
            "  --area-lds-iters=N       Inner wave/LDS iterations per area pass (default 8)\n"
            "  --stream-passes=N        Stream-power dispatches per step (default 8)\n"
            "  --mfd-p=F                MFD flow exponent, 0 for D8 (default 1.1)\n"
            "  --perturb-m=F            Smooth sigma=2 px start perturbation in m (default 5)\n"
            "  --base-k=F               Base stream-power erodibility, one value for every level (default 7e-6)\n"
            "  --stream-m=F             Stream-power area exponent m (default 0.5)\n"
            "  --stream-n=F             Stream-power slope exponent n, only 1 (default 1.0)\n"
            "  --diffusivity=F          Level-0 hillslope diffusivity in m^2/yr (default 0.3)\n"
            "  --talus-deg=F            Default bedrock talus angle in deg (default 40)\n"
            "  --scree-deg=F            Default scree repose angle in deg (default 35)\n"
            "  --talus-relax=F          Talus relaxation factor (default 0.5)\n"
            "  --talus-passes=N         Talus dispatches per step (default 8)\n"
            "  --deposition-g=F         S1 sediment transport (Yuan 2019): deposit G Qs / Q; 0 = off, no deposition (default 1)\n"
            "  --sediment-k-factor=F    stream power K on a sediment-covered bed, times the rock K (default 4)\n"
            "  --sea-level-offset-m=F   Sea level offset for ria lowstands (default 0)\n"
            "  --sea-swing-m=F          Sine swing of the sea level around the offset, in m (default 0 = off)\n"
            "  --sea-period-yr=F        Period of the sea level swing in years (default 100000)\n"
            "  --coastal-strength=F     Wind-driven wave erosion & beach drift strength, 0=off (default 1)\n"
            "  --wind-x=F --wind-y=F    Override prevailing wind vector from patch_meta.json\n"
            "  --uplift-scale=F         Multiplier on uplift_m_yr (default 1)\n"
            "  --precip-scale=F         Multiplier on precip (default 1)\n"
            "  --max-dev-m=F            Schott max elevation deviation on fine levels, 0=off (default 0)\n"
            "  --lakes=0|1              S2 lake water balance (default 1)\n"
            "  --lake-every=<n>         steps between lake updates; 25 is a fast preview (default 1)\n"
            "  --lake-trap=0|1          debug: 0 = lakes pass sediment on (default 1)\n"
            "  --lake-evap-m=F          lake evaporation at 20 C, m/yr (default 1.2)\n"
            "  --lake-seep-scale=F      multiplier on the rock seepage table (default 1)\n"
            "  --anchor-block=N         fine levels: U correction keeps each NxN-coarse-cell block mean on the coarse level, 0=off (default 0)\n"
            "  --parent-dir=<folder>    patch with larger cells around --patch-dir; it runs first, as level 0, and gives border ground, water,\n"
            "                           sediment and rain through time\n"
            "  --parent-anchor-block=N  like --anchor-block, for the patch of --patch-dir under its parent (default 0 = off)\n"
            "  --edge-follow=0|1        debug: 0 = the border of a fine level never moves (default 1)\n"
            "  --cascade-levels=N       Multi-level GPU cascade count 1..4; 4 zooms x2 at every level; one more with --parent-dir (default 1)\n"
            "  --roi-x=F                Normalized [0..1] ROI center X for cascade zoom (default 0.5)\n"
            "  --roi-y=F                Normalized [0..1] ROI center Y for cascade zoom (default 0.5)\n"
            "  --fine-perturb-m=F       Fine-level micro-perturbation amplitude in m (default 40)\n"
            "  --fine-response-times=F  Fine-level run time in fluvial response times 1/base-k (default 9)\n"
            "  --fine-diffusivity=F     Fine-level hillslope diffusivity in m^2/yr (default 0.002)\n"
            "  --channel-head-c-m2=F    Channel head A*S^2 constant in m^2, 0=area only (default 4500)\n"
            "  --channel-head-km2=F     Area that always cuts, km^2; both 0 = no channel head (default 1)\n"
            "  --fine-u-octave=F        Strike-aligned fine uplift octave amplitude in mm/yr at cascade levels 1 and 2 (default 0 = off)\n"
            "  --gpu-amplify            Run GPU amplification pre-pass (A1-A3, F2-F3) before step 0 on Level 0\n"
            "  --amp-fold-u-rel=F       GPU amp fold uplift multiplier (default 30)\n"
            "  --amp-segment-km=F       GPU amp along-strike segment length in km (default 70)\n"
            "  --amp-old-belt-k-boost=F GPU amp old-belt K contrast boost (default 4)\n"
            "  --amp-plains-u-rel=F     GPU amp rolling plains uplift multiplier (default 2)\n"
            "  --no-amp-volcanoes       Disable F3 stratovolcanoes/scoria in GPU amp\n"
            "  --strata-model=<json>    Optional ddStrata JSON model\n"
            "  --orographic-strength=F  Smith & Barstad (2004) FFT rainshadow strength, 0=off (default 0)\n"
            "  --no-orographic          Disable orographic precipitation (sets strength to 0)\n"
            "  --orographic-period=N    Steps between orographic refreshes, 0=step 0 only (default 25)\n"
            "  --orographic-wind-ms=F   Orographic wind speed in m/s (default 12)\n"
            "  --orographic-tau-s=F     Orographic condensation/fallout time in s (default 1000)\n"
            "  --orographic-nm=F        Orographic moist Brunt-Vaisala freq in 1/s (default 0.005)\n"
            "  --orographic-hw-m=F      Orographic moisture scale height in m (default 2500)\n"
            "  --orographic-min-precip=F Minimum effective normalized precip (default 0.15)\n"
            "  --validation-full        Enable Vulkan ValidationLayers::Full\n"
            "  --audit                  Run the mass ledger per pass and write audit.json (slower)\n"
            "  --layers=LIST            Comma-separated active layers (uplift,fluvial,diffuse,talus,lateral,coastal,glacial,orographic,amplify,rebound,all,none)\n";

        const planet::erosion::RunOptions defaults = planet::erosion::DefaultOptions();
        std::cerr << "Tuning knobs:\n";

        for (const TuningKnob& knob : k_TuningKnobs)
        {
            std::cerr << std::format("  {:<24} {} (default {})\n", std::format("{}=F", knob.Key), knob.Help, defaults.*(knob.Value));
        }
    }
}
