#include "ErosionOptions.hpp"
#include "ErosionTypes.hpp"
#include "cli/CommandLine.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <iostream>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace
{
    void PrintCliError(const foundation::cli::CliResult& result);
    [[nodiscard]] std::expected<uint32_t, std::string> ParseLayerMask(std::string_view text);

    struct TuningKnob
    {
        std::string_view Key;
        double planet::erosion::RunOptions::* Value;
        double Min;
        double Max;
        std::string_view Help;
    };

    constexpr std::array<TuningKnob, 28> k_TuningKnobs
    {
        TuningKnob{ "ice-balance-gradient", &planet::erosion::RunOptions::IceBalanceGradient, 0.0, 0.1, "Ice gain per year per metre above the snow line." },
        TuningKnob{ "ice-max-gain", &planet::erosion::RunOptions::IceMaxAccumulationMYr, 0.0, 20.0, "Most ice a cell gains, m/yr." },
        TuningKnob{ "ice-max-melt", &planet::erosion::RunOptions::IceMaxAblationMYr, 0.0, 50.0, "Most ice a cell melts, m/yr." },
        TuningKnob{ "ice-sliding", &planet::erosion::RunOptions::IceSlidingFraction, 0.0, 0.95, "Share of the ice flow that slides and cuts." },
        TuningKnob{ "ice-climb-fade", &planet::erosion::RunOptions::IceClimbFadeStart, 0.0, 1.0, "Bed slope toward the outlet where the cut starts to fade." },
        TuningKnob{ "ice-climb-max", &planet::erosion::RunOptions::IceClimbMax, 0.0, 1.0, "Bed slope toward the outlet where the cut ends." },
        TuningKnob{ "headwater-m", &planet::erosion::RunOptions::HeadwaterM, 0.0, 5000.0, "Length of slope above the start of a stream, m; 0 = off." },
        TuningKnob{ "ice-inflow", &planet::erosion::RunOptions::IceInflow, 0.0, 1.0, "Share of the parent's glaciers that flows on across the border of a fine level; 1 = all, 0 = default, each glacier ends at the border." },
        TuningKnob{ "ice-ground-hollows", &planet::erosion::RunOptions::IceGroundHollows, 0.0, 1.0, "1 = only hollows of the ground hold ice up; 0 = default, hollows of the ice surface too, so thick ice never gets thinner." },
        TuningKnob{ "frost-k", &planet::erosion::RunOptions::FrostKBoost, 0.0, 10.0, "Extra rock weakness at -2 C." },
        TuningKnob{ "frost-creep", &planet::erosion::RunOptions::FrostDiffBoost, 0.0, 10.0, "Extra soil creep at -2 C." },
        TuningKnob{ "frost-talus", &planet::erosion::RunOptions::FrostTalusCut, 0.0, 0.9, "How much gentler scree gets at -2 C." },
        TuningKnob{ "rebound", &planet::erosion::RunOptions::ReboundStrength, 0.0, 1.1, "Isostatic rebound of the first level; 1 = physical, 0 = off." },
        TuningKnob{ "plate-km", &planet::erosion::RunOptions::PlateKm, 0.0, 120.0, "Elastic thickness of the plate that spreads rebound, km; 0 = each cell alone. Default: from the planet." },
        TuningKnob{ "lake-min-depth", &planet::erosion::RunOptions::LakeMinDepthM, 0.0, 1.0e6, "Minimum lake depth handed to the next level, m; smaller ones are seasonal ponds." },
        TuningKnob{ "lake-mud", &planet::erosion::RunOptions::LakeMud, 0.0, 1000.0, "How fast mud levels out under lakes; 1 = default, 0 = off." },
        TuningKnob{ "rock-contrast", &planet::erosion::RunOptions::RockContrast, 0.0, 3.0, "How much the rocks differ in strength, around a middle rock that stays; 1.8 = default, 1 = our rock table as it stands, 0 = all rock alike." },
        TuningKnob{ "fault-softness", &planet::erosion::RunOptions::FaultSoftness, 0.0, 10.0, "How much softer rock is at old faults; 1 = default, 0 = off." },
        TuningKnob{ "basement-grade", &planet::erosion::RunOptions::BasementGrade, 0.0, 2.0, "How much the basement hardens where deep rock comes up (slate, gneiss, granulite); 0.5 = default, 1 = our rock table with the full --rock-contrast, 0 = one strength at every depth." },
        TuningKnob{ "cracks", &planet::erosion::RunOptions::Cracks, 0.0, 2.0, "How much harder basement is that no mountain building has cracked: it wears slower and stands steeper; 1 = our law, 0 = off." },
        TuningKnob{ "soil-rate", &planet::erosion::RunOptions::SoilRateMmYr, 0.0, 100.0, "Fastest that bare rock turns into soil, mm/yr. Creep moves only soil, so faster wear leaves bare cliffs; 1 = default, 0 = off, creep moves rock like soil." },
        TuningKnob{ "cliff-angles", &planet::erosion::RunOptions::CliffAngles, 0.0, 2.0, "How steep hard rock may stand; 0 = the angles of the patch, 1 = default, our research table (granite 50, limestone 55, basalt 58)." },
        TuningKnob{ "volcano-strength", &planet::erosion::RunOptions::VolcanoStrength, 0.0, 10.0, "Scales the volume of every eruption; 1 = default, 0 = no volcanoes." },
        TuningKnob{ "fold-growth", &planet::erosion::RunOptions::FoldGrowth, 0.0, 3.0, "Share of the squeeze of the crust that goes into growing folds (with --gpu-amplify); 0.6 = default, 0 = off." },
        TuningKnob{ "level-bend", &planet::erosion::RunOptions::LevelBend, 0.0, 2.0, "Bends the ground sideways when a level is made from its parent, so that rivers lose the straight pieces of the coarse grid; 0 = off." },
        TuningKnob{ "start-relief-m", &planet::erosion::RunOptions::StartReliefM, 0.0, 500.0, "Rms height of the start relief of a level cut from the planet, m, in waves of 20 km and shorter; 0 = off." },
        TuningKnob{ "anchor-rock", &planet::erosion::RunOptions::AnchorRock, 0.0, 1.0, "What the anchor holds at the parent's height: 0 = default, the ground; 1 = the rock, so silt does not push the rock down." },
        TuningKnob{ "anchor-max", &planet::erosion::RunOptions::AnchorMaxMmYr, 0.0, 50.0, "Fastest anchor correction, mm/yr." },
    };
}

namespace planet::erosion
{

RunOptions DefaultOptions() noexcept
{
    return RunOptions
    {
        .PatchDir = {},
        .ParentDir = {},
        .TileTreePath = {},
        .WorldNoise = false,
        .TileCells = 512,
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
        .IceGroundHollows = 0.0,
        .IceInflow = 0.0,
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
        .PlateKm = k_PlateOfPlanet,
        .PrecipScale = 1.0,
        .MaxDevM = 0.0,
        .AnchorBlock = 0,
        .ParentAnchorBlock = 0,
        .AnchorRock = 0.0,
        .AnchorMaxMmYr = 2.0,
        .Lakes = true,
        .LakeTrap = true,
        .LakeEvery = 1,
        .LakeEvapM = 1.2,
        .LakeSeepScale = 1.0,
        .LakeMinDepthM = 10.0,
        .LakeMud = 1.0,
        .RockContrast = 1.8,
        .FaultSoftness = 1.0,
        .BasementGrade = 0.5,
        .Cracks = 0.0,
        .SoilRateMmYr = 1.0,
        .CliffAngles = 1.0,
        .VolcanoStrength = 1.0,
        .EdgeFollow = true,
        .RecordFrames = false,
        .RecordFromStep = 0,
        .CascadeLevels = 1,
        .RoiCenterX = 0.5,
        .RoiCenterY = 0.5,
        .FinePerturbM = 40.0,
        .LevelBend = 1.0,
        .StartReliefM = 20.0,
        .FineUOctave = 0.0,
        .FineResponseTimes = 9.0,
        .FineDiffusivity = 0.002,
        .ChannelHeadCM2 = 4500.0,
        .ChannelHeadKm2 = 1.0,
        .GpuAmplify = false,
        .FoldGrowth = 0.6,
        .AmpPlainsURel = 2.0,
        .AmpSeed = 41,
        .ValidationFull = false,
        .Audit = false,
        .LayerMask = k_LayerAll,
    };
}

ParseOptionsResult ParseOptions(std::span<char* const> arguments, RunOptions& out_options)
{
    using foundation::cli::CliCode;
    using foundation::cli::CliResult;
    using foundation::cli::CommandLine;
    using foundation::cli::FlagSet;
    using foundation::cli::NamedValue;
    using foundation::cli::ValueRange;

    out_options = DefaultOptions();
    CommandLine cmd(arguments);

    constexpr std::array<NamedValue<bool>, 2> k_Bool01Choices
    {
        NamedValue<bool>{ "0", false },
        NamedValue<bool>{ "1", true },
    };

    constexpr int32_t k_MaxInt = std::numeric_limits<int32_t>::max();
    constexpr double k_MaxDouble = std::numeric_limits<double>::max();

    std::optional<double> windX;
    std::optional<double> windY;
    std::optional<double> seaLevelTempC;
    bool noOrographic = false;

    FlagSet ioFlags("IO & Run");
    ioFlags
        .Value("patch-dir", out_options.PatchDir, "dir", "Input patch directory.")
        .Value("parent-dir", out_options.ParentDir, "dir", "Patch with larger cells around --patch-dir; runs first as level 0.")
        .Value("tile-tree", out_options.TileTreePath, "json", "Tiles to run under --patch-dir, each inside its parent; sets the count of levels.")
        .Value("out", out_options.OutputDir, "dir", "Output directory.")
        .Value("strata-model", out_options.StrataModelPath, "json", "Optional ddStrata JSON model.")
        .Value("fft-selftest", out_options.FftSelftestDir, "dir", "Run the GPU FFT self-test, write .npy files, and exit (no patch needed).")
        .Value("steps", out_options.Steps, ValueRange<int32_t>{ 1, k_MaxInt }, "N", "Simulation steps (default 200).")
        .Value("dt-yr", out_options.DtYr, "F", "Time step in years, > 0 (default 15000).")
        .Custom("layers", out_options.LayerMask, &ParseLayerMask, "LIST", "Comma-separated active layers (uplift,fluvial,diffuse,talus,lateral,coastal,glacial,orographic,amplify,rebound,all,none).")
        .Switch("validation-full", out_options.ValidationFull, "Enable Vulkan ValidationLayers::Full.")
        .Switch("audit", out_options.Audit, "Run the mass ledger per pass and write audit.json (slower).");

    FlagSet passFlags("Solver & Passes");
    passFlags
        .Value("fill-passes", out_options.FillPasses, ValueRange<int32_t>{ 2, k_MaxInt }, "N", "Planchon-Darboux dispatches per step (default 8).")
        .Value("fill-lds-iters", out_options.FillLdsIters, ValueRange<int32_t>{ 1, k_MaxInt }, "N", "Inner wave iterations per fill pass (default 8).")
        .Value("area-passes", out_options.AreaPasses, ValueRange<int32_t>{ 2, k_MaxInt }, "N", "Area dispatches per step (default 256).")
        .Value("area-lds-iters", out_options.AreaLdsIters, ValueRange<int32_t>{ 1, k_MaxInt }, "N", "Inner wave/LDS iterations per area pass (default 8).")
        .Value("stream-passes", out_options.StreamPasses, ValueRange<int32_t>{ 2, k_MaxInt }, "N", "Stream-power dispatches per step (default 8).")
        .Value("talus-passes", out_options.TalusPasses, ValueRange<int32_t>{ 0, k_MaxInt }, "N", "Talus dispatches per step (default 8).")
        .Value("mfd-p", out_options.MfdExponent, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "MFD flow exponent, 0 for D8 (default 1.1).")
        .Value("perturb-m", out_options.PerturbM, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Smooth sigma=2 px start perturbation in m (default 5).");

    FlagSet fluvialFlags("Fluvial & Hillslope");
    fluvialFlags
        .Value("base-k", out_options.BaseK, "F", "Base stream-power erodibility at Earth gravity, > 0 (default 7e-6); the planet scales it.")
        .Value("stream-m", out_options.StreamM, "F", "Stream-power area exponent m (default 0.5).")
        .Value("stream-n", out_options.StreamN, "F", "Stream-power slope exponent n; only 1 is implemented (default 1.0).")
        .Value("diffusivity", out_options.BaseDiffusivity, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Level-0 hillslope diffusivity in m^2/yr (default 0.3).")
        .Value("talus-deg", out_options.DefaultTalusDeg, "F", "Default bedrock talus angle in deg (default 40).")
        .Value("scree-deg", out_options.DefaultScreeDeg, "F", "Default scree repose angle in deg (default 35).")
        .Value("talus-relax", out_options.TalusRelax, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Talus relaxation factor (default 0.5).")
        .Value("deposition-g", out_options.DepositionG, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Sediment transport deposition G Qs / Q at Earth gravity; 0 = off (default 1); the planet scales it.")
        .Value("sediment-k-factor", out_options.SedimentKFactor, ValueRange<double>{ 1.0, k_MaxDouble }, "F", "Stream-power K factor on sediment-covered bed (default 4).")
        .Value("lateral-strength", out_options.LateralStrength, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Lateral erosion strength (default 1).")
        .Value("uplift-scale", out_options.UpliftScale, "F", "Multiplier on uplift_m_yr (default 1).")
        .Value("precip-scale", out_options.PrecipScale, "F", "Multiplier on precip (default 1).")
        .Value("max-dev-m", out_options.MaxDevM, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Max elevation deviation on fine levels; 0 = off (default 0).")
        .Value("shelf-width-km", out_options.ShelfWidthKm, ValueRange<double>{ 1.0, 400.0 }, "F", "Coastal shelf width in km (default 80).");

    FlagSet climateFlags("Sea, Climate & Glaciers");
    climateFlags
        .Value("sea-level-offset-m", out_options.SeaLevelOffsetM, "F", "Sea level offset for ria lowstands (default 0).")
        .Value("sea-swing-m", out_options.SeaSwingM, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Sine swing of sea level around offset in m; 0 = off (default 0).")
        .Value("sea-period-yr", out_options.SeaPeriodYr, "F", "Period of sea level swing in years, > 0 (default 100000).")
        .Value("coastal-strength", out_options.CoastalStrength, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Wind-driven wave erosion and beach drift strength; 0 = off (default 1).")
        .Value("wind-x", windX, "F", "Override prevailing wind X from patch_meta.json.")
        .Value("wind-y", windY, "F", "Override prevailing wind Y from patch_meta.json.")
        .Value("sea-level-temp-c", seaLevelTempC, "F", "Override sea-level temperature in C (default 15).")
        .Value("glacial-strength", out_options.GlacialStrength, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Glacial erosion strength (default 1).")
        .Value("glacial-first-level", out_options.GlacialFirstLevel, ValueRange<int32_t>{ 0, k_MaxInt }, "N", "First cascade level that runs glaciers (default 1).")
        .Value("orographic-strength", out_options.OrographicStrength, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Smith & Barstad (2004) FFT rainshadow strength; 0 = off (default 0).")
        .Switch("no-orographic", noOrographic, "Disable orographic precipitation (sets strength to 0).")
        .Value("orographic-period", out_options.OrographicPeriod, ValueRange<int32_t>{ 0, k_MaxInt }, "N", "Steps between orographic refreshes; 0 = step 0 only (default 25).")
        .Value("orographic-wind-ms", out_options.OrographicWindMs, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Orographic wind speed in m/s (default 12).")
        .Value("orographic-tau-s", out_options.OrographicTauS, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Orographic condensation/fallout time in s (default 1000).")
        .Value("orographic-nm", out_options.OrographicNm, "F", "Orographic moist Brunt-Vaisala freq in 1/s, > 0 (default 0.005).")
        .Value("orographic-hw-m", out_options.OrographicHwM, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Orographic moisture scale height in m (default 2500).")
        .Value("orographic-min-precip", out_options.OrographicMinPrecip, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Minimum effective normalized precip (default 0.15).");

    FlagSet cascadeFlags("Lakes & Cascade");
    cascadeFlags
        .Choice("lakes", out_options.Lakes, std::span<const NamedValue<bool>>{ k_Bool01Choices }, "S2 lake water balance (default 1).")
        .Value("lake-every", out_options.LakeEvery, ValueRange<int32_t>{ 1, k_MaxInt }, "N", "Steps between lake updates (default 1).")
        .Choice("lake-trap", out_options.LakeTrap, std::span<const NamedValue<bool>>{ k_Bool01Choices }, "Debug: 0 = lakes pass sediment on (default 1).")
        .Value("lake-evap-m", out_options.LakeEvapM, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Lake evaporation at 20 C, m/yr (default 1.2).")
        .Value("lake-seep-scale", out_options.LakeSeepScale, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Multiplier on the rock seepage table (default 1).")
        .Choice("edge-follow", out_options.EdgeFollow, std::span<const NamedValue<bool>>{ k_Bool01Choices }, "Debug: 0 = fine-level border never moves (default 1).")
        .Value("anchor-block", out_options.AnchorBlock, ValueRange<int32_t>{ 0, k_MaxInt }, "N", "Fine-level block-mean anchor size; 0 = off (default 0).")
        .Value("parent-anchor-block", out_options.ParentAnchorBlock, ValueRange<int32_t>{ 0, k_MaxInt }, "N", "Parent block-mean anchor size; 0 = off (default 0).")
        .Value("cascade-levels", out_options.CascadeLevels, ValueRange<int32_t>{ 1, 5 }, "N", "Cascade count 1..4, or 2..5 with --parent-dir (default 1).")
        .Value("roi-x", out_options.RoiCenterX, ValueRange<double>{ 0.0, 1.0 }, "F", "Normalized [0..1] ROI center X for cascade zoom (default 0.5).")
        .Value("roi-y", out_options.RoiCenterY, ValueRange<double>{ 0.0, 1.0 }, "F", "Normalized [0..1] ROI center Y for cascade zoom (default 0.5).")
        .Value("fine-perturb-m", out_options.FinePerturbM, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Fine-level micro-perturbation amplitude in m (default 40).")
        .Value("fine-response-times", out_options.FineResponseTimes, "F", "Fine-level run time in fluvial response times 1/base-k, > 0 (default 9).")
        .Value("fine-diffusivity", out_options.FineDiffusivity, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Fine-level hillslope diffusivity in m^2/yr (default 0.002).")
        .Value("channel-head-c-m2", out_options.ChannelHeadCM2, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Channel head A*S^2 constant in m^2; 0 = area only (default 4500).")
        .Value("channel-head-km2", out_options.ChannelHeadKm2, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Area that always cuts, km^2 (default 1).")
        .Value("fine-u-octave", out_options.FineUOctave, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "Fine uplift octave amplitude in mm/yr; 0 = off (default 0).");

    FlagSet ampFlags("GPU Amplify");
    ampFlags
        .Switch("gpu-amplify", out_options.GpuAmplify, "Run GPU amplification pre-pass before step 0 on level 0.")
        .Value("amp-plains-u-rel", out_options.AmpPlainsURel, ValueRange<double>{ 0.0, k_MaxDouble }, "F", "GPU amp rolling plains uplift multiplier (default 2).")
        .Value("amp-seed", out_options.AmpSeed, "N", "GPU amp random seed (default 41).");

    FlagSet tuningFlags("Tuning Knobs");

    for (const TuningKnob& knob : k_TuningKnobs)
    {
        tuningFlags.Value(knob.Key,
                          out_options.*(knob.Value),
                          ValueRange<double>{ knob.Min, knob.Max },
                          "F",
                          knob.Help);
    }

    const std::array<const FlagSet*, 7> layers
    {
        &ioFlags,
        &passFlags,
        &fluvialFlags,
        &climateFlags,
        &cascadeFlags,
        &ampFlags,
        &tuningFlags,
    };

    for (const FlagSet* layer : layers)
    {
        const CliResult res = cmd.Claim(*layer);

        if (!res.Succeeded())
        {
            PrintCliError(res);
            return ParseOptionsResult::Error;
        }
    }

    const CliResult finishRes = cmd.Finish();

    if (finishRes.Code == CliCode::HelpRequested)
    {
        std::cout << cmd.Usage();
        return ParseOptionsResult::HelpRequested;
    }

    if (!finishRes.Succeeded())
    {
        PrintCliError(finishRes);
        return ParseOptionsResult::Error;
    }

    if (windX.has_value())
    {
        out_options.WindX = *windX;
        out_options.HasWindOverride = true;
    }

    if (windY.has_value())
    {
        out_options.WindY = *windY;
        out_options.HasWindOverride = true;
    }

    if (seaLevelTempC.has_value())
    {
        out_options.SeaLevelTempC = *seaLevelTempC;
        out_options.HasTempOverride = true;
    }

    if (noOrographic)
    {
        out_options.OrographicStrength = 0.0;
    }

    if (out_options.DtYr <= 0.0)
    {
        std::cerr << std::format("PlanetErosionPatch: invalid --dt-yr '{}'\n", out_options.DtYr);
        return ParseOptionsResult::Error;
    }

    if (out_options.BaseK <= 0.0)
    {
        std::cerr << std::format("PlanetErosionPatch: invalid --base-k '{}'\n", out_options.BaseK);
        return ParseOptionsResult::Error;
    }

    // The implicit stream solve is linear in the slope, so only n = 1 is implemented.
    if (out_options.StreamN != 1.0)
    {
        std::cerr << std::format("PlanetErosionPatch: invalid --stream-n '{}' (only 1 is implemented)\n", out_options.StreamN);
        return ParseOptionsResult::Error;
    }

    if (out_options.SeaPeriodYr <= 0.0)
    {
        std::cerr << std::format("PlanetErosionPatch: invalid --sea-period-yr '{}'\n", out_options.SeaPeriodYr);
        return ParseOptionsResult::Error;
    }

    if (out_options.OrographicNm <= 0.0)
    {
        std::cerr << std::format("PlanetErosionPatch: invalid --orographic-nm '{}'\n", out_options.OrographicNm);
        return ParseOptionsResult::Error;
    }

    if (out_options.FineResponseTimes <= 0.0)
    {
        std::cerr << std::format("PlanetErosionPatch: invalid --fine-response-times '{}'\n", out_options.FineResponseTimes);
        return ParseOptionsResult::Error;
    }

    // The rock of the parent through time comes with its lakes.
    if ((out_options.AnchorRock > 0.0) && !out_options.Lakes)
    {
        std::cerr << "PlanetErosionPatch: --anchor-rock needs --lakes=1\n";
        return ParseOptionsResult::Error;
    }

    if (out_options.IceClimbFadeStart >= out_options.IceClimbMax)
    {
        std::cerr << "PlanetErosionPatch: --ice-climb-fade must be smaller than --ice-climb-max\n";
        return ParseOptionsResult::Error;
    }

    if (out_options.FftSelftestDir.has_value())
    {
        return ParseOptionsResult::Success;
    }

    if (out_options.PatchDir.empty() || out_options.OutputDir.empty())
    {
        std::cerr << "PlanetErosionPatch: --patch-dir and --out are required\n";
        std::cerr << cmd.Usage();
        return ParseOptionsResult::Error;
    }

    const int32_t parentLevels = out_options.ParentDir.empty() ? 0 : 1;
    out_options.WorldNoise = !out_options.TileTreePath.empty();

    if (!out_options.WorldNoise && ((out_options.CascadeLevels <= parentLevels) || (out_options.CascadeLevels > parentLevels + 4)))
    {
        std::cerr << std::format("PlanetErosionPatch: --cascade-levels={} is out of range (use 1..4, or 2..5 with --parent-dir)\n",
                                 out_options.CascadeLevels);
        return ParseOptionsResult::Error;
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

    return ParseOptionsResult::Success;
}

}

namespace
{
    void PrintCliError(const foundation::cli::CliResult& result)
    {
        if (result.Flag.empty())
        {
            std::cerr << std::format("PlanetErosionPatch: {} ({})\n",
                                     result.Detail,
                                     foundation::cli::ToString(result.Code));
        }
        else
        {
            std::cerr << std::format("PlanetErosionPatch: {}: {} ({})\n",
                                     result.Flag,
                                     result.Detail,
                                     foundation::cli::ToString(result.Code));
        }
    }

    std::expected<uint32_t, std::string> ParseLayerMask(std::string_view text)
    {
        using namespace planet::erosion;

        if (text.empty())
        {
            return std::unexpected(std::string{ "Layer list must not be empty." });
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
                return std::unexpected(std::format("Unknown layer \"{}\".", token));
            }

            if (comma == std::string_view::npos)
            {
                break;
            }

            pos = comma + 1u;
        }

        return mask;
    }
}
