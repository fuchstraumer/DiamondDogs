#include "SphereOptions.hpp"
#include "DescriptorFile.hpp"
#include "PlanetConstants.hpp"
#include "RhiFlags.hpp"
#include "SphereConstants.hpp"
#include "SphereTypes.hpp"
#include "cli/CommandLine.hpp"
#include <array>
#include <cstdint>
#include <format>
#include <iostream>
#include <limits>
#include <optional>
#include <span>
#include <string>

namespace continuum::sphere
{
    namespace
    {
        void PrintCliError(const foundation::cli::CliResult& result);
        // Reads --planet before the other options, so that an option on the command line wins over the file.
        [[nodiscard]] bool ApplyPlanetFile(std::span<char* const> arguments, RunOptions& out_options);
    }

    RunOptions DefaultRunOptions()
    {
        return RunOptions
        {
            .Scene = SphereSceneKind::NoiseEarth,
            .Order = 8u,
            .OutDir = {},
            .Validation = rhi::ValidationLayers::Full,
            .DumpRawFrames = true,
            .DumpRawFromMy = 0.0,
            .DumpRawToMy = std::numeric_limits<double>::max(),
            .DumpSolveStep = -1,
            .SpanMy = 600.0,
            .CaptureEveryMy = 5.0,
            .Argand = 0.32,
            .ChannelScale = 1.0,
            .TraitLog2Span = 2.5,
            .ArcDepositRate = 0.85,
            .SlabDepthKm = 105.0,
            .SlabDipDeg = 35.0,
            .ArcBandWidthKm = 45.0,
            .TerraneCount = 6,
            .FlexureGain = 1.25,
            .LipScale = 1.0,
            .DynamicTopoScale = 1.0,
            .HotspotScale = 1.0,
            .EruptionOceanShare = 0.6,
            .EruptionLandScale = 1.0,
            .DenudeTauMy = 420.0,
            .TraitField = TraitFieldSpec{ .VoronoiCount = 28, .VoronoiBeltKm = 700.0, .VoronoiBeltShare = 0.7, .VoronoiBeltSpread = 1.0 },
            .DriveShape = DriveShapeSpec{ .SegmentDeg = 15.0, .Bend = 0.15, .StrengthJitter = 0.45, .TimeJitter = 0.35 },
            .HeatRift = HeatRiftSpec{ .Threshold = 0.62, .SpeedKmPerMy = 35.0, .RadiusKm = 260.0, .RampMy = 40.0, .CooldownMy = 55.0 },
            .GalAssemble = GalAssembleKind::Direct,
            .RiftOnsetStrain = k_DamageSoftScale,
            .Seed = 1u,
            .LandFraction = 0.55,
            .CommandLine = {},
            .PlanetFile = {},
            .Planet = {},
            .World = planet::MakePlanetConstants(planet::PlanetDescriptor{}),
            .LoomFullBarriers = false,
            .LoomHostFence = false,
            .LoomPoison = false,
            .LoomBarrierFirst = -1,
            .LoomBarrierLast = -1,
            .LoomListPasses = false,
            .LoomDiagnostics = false,
            .LoomAliasingOff = false,
            .LoomTimestampsOff = false,
            .LoomOneFrameSlot = false,
            .RobustBuffers = false,
            .DumpGroupsDir = {},
            .DumpGroupsStep = 0,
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

        CommandLine cmd(arguments);
        out_options.CommandLine = cmd.Echo();

        if (!ApplyPlanetFile(arguments, out_options))
        {
            return ParseOptionsResult::Error;
        }

        constexpr std::array<NamedValue<SphereSceneKind>, 2> k_SceneChoices
        {
            NamedValue<SphereSceneKind>{ "spin_pole", SphereSceneKind::SpinPole },
            NamedValue<SphereSceneKind>{ "noise_earth", SphereSceneKind::NoiseEarth },
        };
        constexpr std::array<NamedValue<GalAssembleKind>, 2> k_GalAssembleChoices
        {
            NamedValue<GalAssembleKind>{ "direct", GalAssembleKind::Direct },
            NamedValue<GalAssembleKind>{ "probe", GalAssembleKind::Probe },
        };
        constexpr std::array<NamedValue<rhi::ValidationLayers>, 2> k_ValidationChoices
        {
            NamedValue<rhi::ValidationLayers>{ "none", rhi::ValidationLayers::None },
            NamedValue<rhi::ValidationLayers>{ "full", rhi::ValidationLayers::Full },
        };

        std::optional<std::array<double, 2>> dumpRawWindow;
        std::optional<std::array<int32_t, 2>> loomBarrierRange;

        FlagSet runFlags("Files & Run");
        runFlags
            .Value("planet", out_options.PlanetFile, "file", "Planet descriptor (JSON). Without it: Earth. Other options win over it.")
            .Value("out-dir", out_options.OutDir, "dir", "Output capture directory.")
            .Value("order", out_options.Order, ValueRange<uint32_t>{ 3u, 9u }, "N", "HEALPix grid order. A tile of markers needs order 3.")
            .Value("span-my", out_options.SpanMy, ValueRange<double>{ 0.01, 10000.0 }, "My", "Length of the run in My.")
            .Value("capture-every-my", out_options.CaptureEveryMy, ValueRange<double>{ 0.01, 10000.0 }, "My", "Time between two frames in My.")
            .Toggle("dump-raw", out_options.DumpRawFrames, "Write the raw frames that the patch tool and the climate read.")
            .List("dump-raw-window", dumpRawWindow, "from,to", "Write raw frames only in [from, to] My.")
            .Choice("validation", out_options.Validation, std::span<const NamedValue<rhi::ValidationLayers>>{ k_ValidationChoices }, "Vulkan validation layer level.");

        FlagSet worldFlags("Dials of the planet file");
        worldFlags
            .Value("seed", out_options.Seed, "N", "Seed of the continents and the mantle.")
            .Value("land-fraction", out_options.LandFraction, "F", "Share of continental crust at the start.")
            .Value("channel-scale", out_options.ChannelScale, ValueRange<double>{ 0.0, 10.0 }, "S", "Flow of the lower crust.")
            .Value("lip-scale", out_options.LipScale, ValueRange<double>{ 0.0, 5.0 }, "S", "Flood basalt volume.")
            .Value("hotspot-scale", out_options.HotspotScale, ValueRange<double>{ 0.0, 5.0 }, "S", "Hotspot volcano volume.");

        FlagSet rockFlags("Dials: rock and mountains");
        rockFlags
            .Value("argand", out_options.Argand, ValueRange<double>{ k_MinArgand, 20.0 }, "Ar",
                   "Sheet Argand number at Earth's gravity. The planet scales it, so the rock stays the same.")
            .Value("trait-span", out_options.TraitLog2Span, ValueRange<double>{ 0.0, 4.0 }, "log2", "How much stiffer cratons are than belts.")
            .Value("flexure-gain", out_options.FlexureGain, ValueRange<double>{ 0.0, 5.0 }, "G", "How far the plate bends under mountains.")
            .Value("dynamic-topo-scale", out_options.DynamicTopoScale, ValueRange<double>{ 0.0, 5.0 }, "S", "Swells and troughs of the mantle.")
            .Value("terrane-count", out_options.TerraneCount, ValueRange<int32_t>{ 0, 16 }, "N", "Small plateaus in the ocean at the start.")
            .Value("voronoi-cratons", out_options.TraitField.VoronoiCount, ValueRange<int32_t>{ 4, 400 }, "N", "Number of cratons.")
            .Value("voronoi-belt-km", out_options.TraitField.VoronoiBeltKm, ValueRange<double>{ 25.0, 1000.0 }, "km", "Half-width of the weak belts between cratons.")
            .Value("voronoi-belt-share", out_options.TraitField.VoronoiBeltShare, ValueRange<double>{ 0.0, 1.0 }, "F", "Share of craton edges with a belt.")
            .Value("voronoi-belt-spread", out_options.TraitField.VoronoiBeltSpread, ValueRange<double>{ 0.0, 3.0 }, "S", "Log2 spread of the belt widths.");

        FlagSet arcFlags("Dials: volcanic arcs");
        arcFlags
            .Value("arc-rate", out_options.ArcDepositRate, ValueRange<double>{ 0.0, 5.0 }, "R", "How much crust the arcs build.")
            .Value("slab-depth-km", out_options.SlabDepthKm, ValueRange<double>{ 30.0, 300.0 }, "km", "Depth of the sinking plate under the arc.")
            .Value("slab-dip-deg", out_options.SlabDipDeg, ValueRange<double>{ 10.0, 75.0 }, "deg", "Dip of the sinking plate. Flat: arcs far inland.")
            .Value("arc-band-width-km", out_options.ArcBandWidthKm, ValueRange<double>{ 10.0, 150.0 }, "km", "Half-width of the arc.")
            .Value("eruption-ocean-share", out_options.EruptionOceanShare, ValueRange<double>{ 0.0, 1.0 }, "F", "Share of large hotspot pulses on thin crust.")
            .Value("eruption-land-scale", out_options.EruptionLandScale, ValueRange<double>{ 0.0, 2.0 }, "S", "Size of large hotspot pulses on land.");

        FlagSet driveFlags("Dials: mantle drive and rifts");
        driveFlags
            .Value("drive-segment-deg", out_options.DriveShape.SegmentDeg, ValueRange<double>{ 0.0, 90.0 }, "deg", "Drive arc segment length (0 = straight).")
            .Value("drive-bend", out_options.DriveShape.Bend, ValueRange<double>{ 0.0, 0.5 }, "F", "Drive arc bend fraction.")
            .Value("drive-strength-jitter", out_options.DriveShape.StrengthJitter, ValueRange<double>{ 0.0, 0.9 }, "F", "Per-segment drive strength jitter.")
            .Value("drive-time-jitter", out_options.DriveShape.TimeJitter, ValueRange<double>{ 0.0, 1.0 }, "F", "Per-segment drive timing jitter.")
            .Value("heat-threshold", out_options.HeatRift.Threshold, ValueRange<double>{ 0.1, 1.0 }, "H", "Heat under a continent at which it rifts.")
            .Value("rift-cooldown-my", out_options.HeatRift.CooldownMy, ValueRange<double>{ 0.0, 1000.0 }, "My", "Minimum time between two rifts.")
            .Value("rift-speed", out_options.HeatRift.SpeedKmPerMy, ValueRange<double>{ 1.0, 80.0 }, "km/My", "Peak speed of a rift.")
            .Value("rift-radius-km", out_options.HeatRift.RadiusKm, ValueRange<double>{ 80.0, 800.0 }, "km", "Width of the mantle flow under a rift.")
            .Value("rift-ramp-my", out_options.HeatRift.RampMy, ValueRange<double>{ 1.0, 200.0 }, "My", "Time until a rift has its full speed.")
            .Value("rift-onset", out_options.RiftOnsetStrain, "D", "Strain at which a rift gets weak.");

        FlagSet testFlags("For tests");
        testFlags
            .Choice("scene", out_options.Scene, std::span<const NamedValue<SphereSceneKind>>{ k_SceneChoices }, "spin_pole: a stiff continent that turns over the pole.")
            .Value("denude-tau-my", out_options.DenudeTauMy, ValueRange<double>{ 0.0, 100000.0 }, "My", "Time constant of the wear of land (0 = no wear).")
            .Choice("gal-assemble", out_options.GalAssemble, std::span<const NamedValue<GalAssembleKind>>{ k_GalAssembleChoices }, "probe: the slow assembly that checks the direct one.")
            .Value("dump-solve-step", out_options.DumpSolveStep, "N", "Write the inputs and the result of the velocity solve at step N.")
            .Value("dump-groups", out_options.DumpGroupsDir, "dir", "Write the buffers after each group of passes.")
            .Value("dump-groups-step", out_options.DumpGroupsStep, "N", "Step of --dump-groups.");

        FlagSet debugFlags("Loom & Debug");
        debugFlags
            .Switch("loom-full-barriers", out_options.LoomFullBarriers, "Insert full pipeline barriers between passes.")
            .Switch("loom-host-fence", out_options.LoomHostFence, "Wait on host fence after each submit.")
            .List("loom-barrier-range", loomBarrierRange, "first,last", "Restrict full barriers to pass range.")
            .Switch("loom-list-passes", out_options.LoomListPasses, "Print compiled Loom pass list.")
            .Switch("loom-diagnostics", out_options.LoomDiagnostics, "Print Loom graph diagnostics.")
            .Switch("loom-aliasing-off", out_options.LoomAliasingOff, "Disable Loom transient memory aliasing.")
            .Switch("loom-timestamps-off", out_options.LoomTimestampsOff, "Disable Loom GPU timestamp queries.")
            .Switch("loom-one-frame-slot", out_options.LoomOneFrameSlot, "Use a single in-flight frame slot.")
            .Switch("loom-poison", out_options.LoomPoison, "Poison transient buffers before each pass.")
            .Switch("robust-buffers", out_options.RobustBuffers, "Enable Vulkan robustBufferAccess.");

        const std::array<const FlagSet*, 7> layers
        {
            &runFlags,
            &worldFlags,
            &rockFlags,
            &arcFlags,
            &driveFlags,
            &testFlags,
            &debugFlags,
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

        if (dumpRawWindow.has_value())
        {
            out_options.DumpRawFrames = true;
            out_options.DumpRawFromMy = (*dumpRawWindow)[0];
            out_options.DumpRawToMy = (*dumpRawWindow)[1];
        }

        if (loomBarrierRange.has_value())
        {
            out_options.LoomFullBarriers = true;
            out_options.LoomBarrierFirst = (*loomBarrierRange)[0];
            out_options.LoomBarrierLast = (*loomBarrierRange)[1];
        }

        return ParseOptionsResult::Success;
    }

    namespace
    {
        bool ApplyPlanetFile(std::span<char* const> arguments, RunOptions& out_options)
        {
            foundation::cli::CommandLine cmd(arguments);
            foundation::cli::FlagSet planetFlag("Planet");
            planetFlag.Value("planet", out_options.PlanetFile, "file", "Planet descriptor (JSON).");
            const foundation::cli::CliResult claimed = cmd.Claim(planetFlag);

            if (!claimed.Succeeded())
            {
                PrintCliError(claimed);
                return false;
            }

            if (out_options.PlanetFile.empty())
            {
                return true;
            }

            const planet::DescriptorResult loaded = planet::LoadPlanetDescriptor(out_options.PlanetFile);
            const std::string fileName = out_options.PlanetFile.string();

            for (const planet::DescriptorIssue& issue : loaded.Issues)
            {
                std::cerr << std::format("PlanetContinuumSphere: {}: {}: {}\n",
                                         fileName,
                                         issue.Field,
                                         issue.Message);
            }

            if (!loaded.Succeeded())
            {
                return false;
            }

            std::string earthFields;

            for (const std::string& field : loaded.EarthFields)
            {
                earthFields += std::format(" {}", field);
            }

            std::cout << std::format("[planet] {} from {}. As on Earth:{}\n",
                                     loaded.Descriptor.Name,
                                     fileName,
                                     earthFields.empty() ? " nothing" : earthFields);

            out_options.Planet = loaded.Descriptor;
            out_options.World = planet::MakePlanetConstants(loaded.Descriptor);
            out_options.Seed = loaded.Descriptor.Seed;
            out_options.LandFraction = loaded.Descriptor.Crust.ContinentShare;
            out_options.ChannelScale = loaded.Descriptor.Crust.LowerCrustFlow;
            out_options.HotspotScale = loaded.Descriptor.Art.HotspotScale;
            out_options.LipScale = loaded.Descriptor.Art.FloodBasaltScale;

            return true;
        }

        void PrintCliError(const foundation::cli::CliResult& result)
        {
            if (result.Flag.empty())
            {
                std::cerr << std::format("PlanetContinuumSphere: {} ({})\n",
                                         result.Detail,
                                         foundation::cli::ToString(result.Code));
            }
            else
            {
                std::cerr << std::format("PlanetContinuumSphere: {}: {} ({})\n",
                                         result.Flag,
                                         result.Detail,
                                         foundation::cli::ToString(result.Code));
            }
        }
    }
}
