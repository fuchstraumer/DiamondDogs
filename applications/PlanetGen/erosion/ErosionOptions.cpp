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
    using planet::erosion::RunOptions;

    constexpr double k_NoLimit = std::numeric_limits<double>::max();

    struct Knob
    {
        std::string_view Key;
        double RunOptions::* Value;
        double Min;
        double Max;
        std::string_view Help;
    };

    void PrintCliError(const foundation::cli::CliResult& result);
    void AddKnobs(foundation::cli::FlagSet& io_flags, std::span<const Knob> knobs, RunOptions& io_options);
    [[nodiscard]] std::expected<uint32_t, std::string> ParseLayerMask(std::string_view text);

    // What the user turns. The value on Earth: the planet scales it.
    constexpr std::array<Knob, 14> k_Dials
    {
        Knob{ "base-k", &RunOptions::BaseK, 1.0e-12, 1.0, "How fast a river of steepness 250 m cuts (default 4e-6). The planet scales it by its gravity." },
        Knob{ "rebound", &RunOptions::ReboundStrength, 0.0, 1.1, "How much the crust rises when rock wears off; 1 = physical (default), 0 = none." },
        Knob{ "rock-contrast", &RunOptions::RockContrast, 0.0, 3.0, "How much the rocks differ in strength; 1.8 = default, 1 = our rock table, 0 = all rock alike." },
        Knob{ "basement-grade", &RunOptions::BasementGrade, 0.0, 2.0, "How much harder deep rock is (slate, gneiss, granulite); 0.5 = default, 0 = one strength at every depth." },
        Knob{ "cracks", &RunOptions::Cracks, 0.0, 2.0, "How much harder rock is that no mountain building has cracked; 0.5 = default, 1 = our law, 0 = none." },
        Knob{ "fault-softness", &RunOptions::FaultSoftness, 0.0, 10.0, "How much softer rock is at old faults; 1 = default, 0 = none." },
        Knob{ "soil-rate", &RunOptions::SoilRateMmYr, 0.0, 100.0, "Fastest that bare rock turns into soil, mm/yr (default 1). Faster wear leaves bare cliffs. 0 = creep moves rock like soil." },
        Knob{ "cliff-angles", &RunOptions::CliffAngles, 0.0, 2.0, "How steep hard rock may stand; 1 = our research table (default), 0 = the angles of the patch." },
        Knob{ "fold-growth", &RunOptions::FoldGrowth, 0.0, 3.0, "Share of the squeeze of the crust that goes into growing folds; 0.6 = default, 0 = none." },
        Knob{ "volcano-strength", &RunOptions::VolcanoStrength, 0.0, 10.0, "Scales the volume of every eruption; 1 = default, 0 = no volcanoes." },
        Knob{ "glacial-strength", &RunOptions::GlacialStrength, 0.0, 100.0, "How hard glaciers cut; 1 = default, 0 = no glaciers." },
        Knob{ "coastal-strength", &RunOptions::CoastalStrength, 0.0, 100.0, "How hard waves cut and move sand; 1 = default, 0 = no waves." },
        Knob{ "sea-level-offset-m", &RunOptions::SeaLevelOffsetM, -5000.0, 5000.0, "Raises or lowers the sea during the run, m (default 0). A low sea cuts valleys that drown later." },
        Knob{ "sea-swing-m", &RunOptions::SeaSwingM, 0.0, 1000.0, "Swing of the sea around that level over the ice ages, m (default 0)." },
    };

    // Numbers that a run never changes. A test sets one to look at one process alone.
    constexpr std::array<Knob, 21> k_TestNumbers
    {
        Knob{ "perturb-m", &RunOptions::PerturbM, 0.0, k_NoLimit, "Start noise of the patch, m." },
        Knob{ "fine-perturb-m", &RunOptions::FinePerturbM, 0.0, k_NoLimit, "Start noise of a finer level, m." },
        Knob{ "start-relief-m", &RunOptions::StartReliefM, 0.0, 500.0, "Start relief in waves of 20 km and shorter, m." },
        Knob{ "level-bend", &RunOptions::LevelBend, 0.0, 2.0, "Sideways bend of the ground of a finer level." },
        Knob{ "mfd-p", &RunOptions::MfdExponent, 0.0, k_NoLimit, "Exponent of the split of the flow; 0 = one receiver." },
        Knob{ "stream-n", &RunOptions::StreamN, 1.0, 5.0, "Power of the steepness in the river law (default 2); 1 = linear." },
        Knob{ "headwater-m", &RunOptions::HeadwaterM, 0.0, 5000.0, "Length of slope above the start of a stream, m; 0 = the plain river law." },
        Knob{ "deposition-g", &RunOptions::DepositionG, 0.0, k_NoLimit, "Settling of river sediment; 0 = none." },
        Knob{ "sediment-k-factor", &RunOptions::SedimentKFactor, 1.0, k_NoLimit, "How much faster loose sediment wears than rock." },
        Knob{ "channel-head-c-m2", &RunOptions::ChannelHeadCM2, 0.0, k_NoLimit, "Area x slope^2 that starts a channel, m2." },
        Knob{ "channel-head-km2", &RunOptions::ChannelHeadKm2, 0.0, k_NoLimit, "Area that always cuts, km2." },
        Knob{ "diffusivity", &RunOptions::BaseDiffusivity, 0.0, k_NoLimit, "Creep of the first level, m2/yr." },
        Knob{ "talus-deg", &RunOptions::DefaultTalusDeg, 1.0, 89.0, "Steepest rock without a table, degrees." },
        Knob{ "scree-deg", &RunOptions::DefaultScreeDeg, 1.0, 89.0, "Steepest scree without a table, degrees." },
        Knob{ "frost-k", &RunOptions::FrostKBoost, 0.0, 10.0, "Extra weakness of rock at -2 C." },
        Knob{ "fine-response-times", &RunOptions::FineResponseTimes, 1.0e-9, k_NoLimit, "Time of a finer level, in 1 / river K." },
        Knob{ "lake-evap-m", &RunOptions::LakeEvapM, 0.0, k_NoLimit, "Evaporation of a lake at 20 C, m/yr." },
        Knob{ "lake-seep-scale", &RunOptions::LakeSeepScale, 0.0, k_NoLimit, "Scales what lakes lose into the rock." },
        Knob{ "lake-min-depth", &RunOptions::LakeMinDepthM, 0.0, 1.0e6, "Shallowest lake that the next level gets, m." },
        Knob{ "orographic-strength", &RunOptions::OrographicStrength, 0.0, k_NoLimit, "Strength of the rain on slopes." },
        Knob{ "amp-plains-u-rel", &RunOptions::AmpPlainsURel, 0.0, k_NoLimit, "Size of the swells on plains." },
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
        .Steps = 500,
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
        .BaseK = 4.0e-6,
        .StreamM = 0.5,
        .StreamN = 2.0,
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
        .GlacialStrength = 1.0,
        .GlacialFirstLevel = 1,
        .IceBalanceGradient = 0.007,
        .IceMaxAccumulationMYr = 2.0,
        .IceMaxAblationMYr = 10.0,
        .IceSlidingFraction = 0.5,
        .IceInflow = 1.0,
        .IceClimbFadeStart = 0.014,
        .IceClimbMax = 0.02,
        .HeadwaterM = 156.25,
        .FrostKBoost = 1.25,
        .FrostDiffBoost = 0.60,
        .FrostTalusCut = 0.15,
        .LateralStrength = 1.0,
        .OrographicStrength = 1.0,
        .OrographicPeriod = 25,
        .OrographicWindMs = 12.0,
        .OrographicTauS = 1000.0,
        .OrographicNm = 0.005,
        .OrographicHwM = 2500.0,
        .OrographicMinPrecip = 0.15,
        .ShelfWidthKm = 80.0,
        .ReboundStrength = 1.0,
        .PlateKm = k_PlateOfPlanet,
        .AnchorBlock = 8,
        .AnchorRock = 1.0,
        .AnchorMaxMmYr = 2.0,
        .LakeEvapM = 1.2,
        .LakeSeepScale = 1.0,
        .LakeMinDepthM = 10.0,
        .LakeMud = 1.0,
        .RockContrast = 1.8,
        .FaultSoftness = 1.0,
        .BasementGrade = 0.5,
        .Cracks = 0.5,
        .SoilRateMmYr = 1.0,
        .CliffAngles = 1.0,
        .VolcanoStrength = 1.0,
        .RecordFrames = false,
        .RecordFromStep = 0,
        .CascadeLevels = 1,
        .RoiCenterX = 0.5,
        .RoiCenterY = 0.5,
        .FinePerturbM = 40.0,
        .LevelBend = 1.0,
        .StartReliefM = 20.0,
        .FineResponseTimes = 2.6,
        .FineDiffusivity = 0.01,
        .ChannelHeadCM2 = 4500.0,
        .ChannelHeadKm2 = 1.0,
        .FoldGrowth = 0.6,
        .AmpPlainsURel = 2.0,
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

    constexpr int32_t k_MaxInt = std::numeric_limits<int32_t>::max();
    FlagSet runFlags("Files & Run");
    runFlags
        .Value("patch-dir", out_options.PatchDir, "dir", "The patch to erode, with its rock, wind and temperature.")
        .Value("parent-dir", out_options.ParentDir, "dir", "Patch with larger cells around --patch-dir; runs first as level 0.")
        .Value("tile-tree", out_options.TileTreePath, "json", "Tiles to run under --patch-dir, each inside its parent; sets the count of levels.")
        .Value("out", out_options.OutputDir, "dir", "Output directory.")
        .Value("cascade-levels", out_options.CascadeLevels, ValueRange<int32_t>{ 1, 5 }, "N", "Count of levels: 1 to 4, or 2 to 5 with --parent-dir (default 1).")
        .Value("roi-x", out_options.RoiCenterX, ValueRange<double>{ 0.0, 1.0 }, "F", "Where the finer levels look, 0 to 1 from the west (default 0.5).")
        .Value("roi-y", out_options.RoiCenterY, ValueRange<double>{ 0.0, 1.0 }, "F", "Where the finer levels look, 0 to 1 from the north (default 0.5).")
        .Value("steps", out_options.Steps, ValueRange<int32_t>{ 1, k_MaxInt }, "N", "Steps of each level (default 500).")
        .Value("dt-yr", out_options.DtYr, "F", "Years per step of the first level, > 0 (default 15000).")
        .Custom("layers", out_options.LayerMask, &ParseLayerMask, "LIST", "Processes that run: uplift, fluvial, diffuse, talus, lateral, coastal, glacial, orographic, amplify, rebound, lakes, all (default) or none.");

    FlagSet dialFlags("Dials");
    AddKnobs(dialFlags, k_Dials, out_options);

    FlagSet testFlags("For tests");
    testFlags
        .Switch("audit", out_options.Audit, "Books the mass of each pass and writes audit.json (slower).")
        .Switch("validation-full", out_options.ValidationFull, "Turns on all Vulkan validation.")
        .Value("fft-selftest", out_options.FftSelftestDir, "dir", "Runs the FFT self-test into this folder and exits (no patch needed).")
        .Value("glacial-first-level", out_options.GlacialFirstLevel, ValueRange<int32_t>{ 0, k_MaxInt }, "N", "First level under the patch with glaciers.")
        .Value("anchor-block", out_options.AnchorBlock, ValueRange<int32_t>{ 0, k_MaxInt }, "N", "Side of a block that holds its parent's height, in parent cells; 0 = none.")
        .Value("fill-passes", out_options.FillPasses, ValueRange<int32_t>{ 2, k_MaxInt }, "N", "Passes of the water fill per step.")
        .Value("area-passes", out_options.AreaPasses, ValueRange<int32_t>{ 2, k_MaxInt }, "N", "Passes of the drainage area per step.")
        .Value("stream-passes", out_options.StreamPasses, ValueRange<int32_t>{ 2, k_MaxInt }, "N", "Passes of the river solve per step.")
        .Value("talus-passes", out_options.TalusPasses, ValueRange<int32_t>{ 0, k_MaxInt }, "N", "Passes of the talus per step.");
    AddKnobs(testFlags, k_TestNumbers, out_options);

    const std::array<const FlagSet*, 3> layers
    {
        &runFlags,
        &dialFlags,
        &testFlags,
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

    if (out_options.DtYr <= 0.0)
    {
        std::cerr << std::format("PlanetErosionPatch: invalid --dt-yr '{}'\n", out_options.DtYr);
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

    void AddKnobs(foundation::cli::FlagSet& io_flags, std::span<const Knob> knobs, RunOptions& io_options)
    {
        for (const Knob& knob : knobs)
        {
            io_flags.Value(knob.Key,
                           io_options.*(knob.Value),
                           foundation::cli::ValueRange<double>{ knob.Min, knob.Max },
                           "F",
                           knob.Help);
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
            else if (token == "lakes")
            {
                mask |= k_LayerLakes;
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
