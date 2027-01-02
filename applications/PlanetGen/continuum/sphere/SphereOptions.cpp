#include "SphereOptions.hpp"
#include "DescriptorFile.hpp"
#include "PlanetConstants.hpp"
#include "RhiFlags.hpp"
#include "SphereConstants.hpp"
#include "SphereControls.hpp"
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
            .CompressFiles = true,
            .DumpRawFromMy = 0.0,
            .DumpRawToMy = std::numeric_limits<double>::max(),
            .DumpSolveStep = -1,
            .SpanMy = 600.0,
            .CaptureEveryMy = 5.0,
            .CheckpointEveryMy = 0.0,
            .StopMy = 0.0,
            .ResumeFile = {},
            .Argand = 0.6,
            .ChannelScale = 1.0,
            .TraitLog2Span = 2.5,
            .ArcDepositRate = 0.85,
            .SlabDepthKm = 105.0,
            .SlabDipDeg = 35.0,
            .ArcBandWidthKm = 45.0,
            .ArcGroups = 0.0,
            .ArcPauses = 0.0,
            .TerraneCount = 6,
            .FlexureGain = 1.25,
            .LipScale = 1.0,
            .DynamicTopoScale = 1.0,
            .HotspotScale = 1.0,
            .HotspotGroups = 0.0,
            .RockDensityContrast = 1.0,
            .RockFlowContrast = 3.0,
            .RockHeatContrast = 0.0,
            .DeepBasaltContrast = 0.0,
            .EruptionOceanShare = 0.6,
            .EruptionLandScale = 1.0,
            .RiverWear = 0.25,
            .RiverClosedDepthKm = 0.0,
            .RiverValleys = 0.25,
            .RainFromSea = 0.0,
            .WaveWear = 0.0,
            .PlateDrift = 0.0,
            .SlabPull = 0.3,
            .QuietCoast = 0.0,
            .TrenchScrape = 0.0,
            .SurfaceDelay = 1,
            .WaveRock = 1.0,
            .Wear = 0.25,
            .ContinentShape = ContinentShapeSpec
            {
                .MacroFreq = k_NoiseMacroFreq,
                .WarpAmp = k_NoiseWarpAmp,
                .WarpFreq = k_NoiseWarpFreq,
                .MacroWeight = k_NoiseMacroWeight,
                .DetailFreq = k_NoiseDetailFreq,
                .NoiseGain = k_NoiseGain,
                .CoastRampKm = k_NoiseCoastRampKm,
                .CratonThickSpreadKm = 0.0,
                .CratonOutlineMix = 0.0,
                .CratonIsolation = 0.0,
            },
            .TraitField = TraitFieldSpec
            {
                .VoronoiCount = 28,
                .VoronoiBeltKm = 700.0,
                .VoronoiBeltShare = 0.7,
                .VoronoiBeltSpread = 1.0,
                .VoronoiBeltGaps = 0.0,
                .VoronoiMobileShare = 0.15,
                .BeltTrait = -0.95,
                .ProvinceSpread = 1.0,
            },
            .DriveShape = DriveShapeSpec
            {
                .SegmentDeg = 15.0,
                .Bend = 0.15,
                .StrengthJitter = 0.45,
                .TimeJitter = 0.35,
                .CellCount = 6,
                .WaveMy = 210.0,
                .WaveBlend = 45.0 / 210.0,
                .SpeedScale = 1.0,
                .HotspotCount = k_HotspotCount,
                .HotspotFrequency = 1.0,
                .LipPerWave = 2,
            },
            .HeatRift = HeatRiftSpec{ .Threshold = 0.62, .SpeedKmPerMy = 35.0, .RadiusKm = 260.0, .RampMy = 40.0, .CooldownMy = 55.0, .PlateShare = 1.0, .WeakStart = 0.25, .CrackStrain = 0.9 },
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

    foundation::io::MappedFile::StorageIntent StorageOfFiles(const RunOptions& options) noexcept
    {
        using StorageIntent = foundation::io::MappedFile::StorageIntent;
        return options.CompressFiles ? StorageIntent::Compressed : StorageIntent::Plain;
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
        std::optional<double> waterOceans;

        FlagSet runFlags("Files & Run");
        runFlags
            .Value("planet", out_options.PlanetFile, "file", "Planet descriptor (JSON). Without it: Earth. Other options win over it.")
            .Value("out-dir", out_options.OutDir, "dir", "Output capture directory.")
            .Value("order", out_options.Order, ValueRange<uint32_t>{ 3u, 9u }, "N", "HEALPix grid order. A tile of markers needs order 3.")
            .Value("span-my", out_options.SpanMy, ValueRange<double>{ 0.01, 10000.0 }, "My", "Length of the run in My.")
            .Value("capture-every-my", out_options.CaptureEveryMy, ValueRange<double>{ 0.01, 10000.0 }, "My", "Time between two frames in My.")
            .Value("checkpoint-every-my", out_options.CheckpointEveryMy, ValueRange<double>{ 0.0, 10000.0 }, "My", "Time between two checkpoints in My, and one at the end. 0: none.")
            .Value("stop-my", out_options.StopMy, ValueRange<double>{ 0.0, 10000.0 }, "My", "Write a checkpoint at this time and stop. 0: run the whole span.")
            .Value("resume", out_options.ResumeFile, "file", "Go on from this checkpoint. Give the options of its run again; those that do not set the start may change. A checkpoint one order below --order is split.")
            .Toggle("dump-raw", out_options.DumpRawFrames, "Write the raw frames that the patch tool and the climate read.")
            .Toggle("compress-files", out_options.CompressFiles, "Let the file system compress the planet archive and the checkpoints.")
            .List("dump-raw-window", dumpRawWindow, "from,to", "Write raw frames only in [from, to] My.")
            .Choice("validation", out_options.Validation, std::span<const NamedValue<rhi::ValidationLayers>>{ k_ValidationChoices }, "Vulkan validation layer level.");

        FlagSet worldFlags("Dials of the planet file");
        worldFlags
            .Value("seed", out_options.Seed, "N", "Seed of the continents and the mantle.")
            .Value("land-fraction", out_options.LandFraction, "F", "Share of continental crust at the start.")
            .Value("water-oceans", waterOceans, ValueRange<double>{ 0.0, 5.0 }, "O", "Ocean water inventory in Earth oceans (overrides descriptor Water).")
            .Value("channel-scale", out_options.ChannelScale, ValueRange<double>{ 0.0, 10.0 }, "S", "Flow of the lower crust.")
            .Value("lip-scale", out_options.LipScale, ValueRange<double>{ 0.0, 5.0 }, "S", "Flood basalt volume.")
            .Value("hotspot-scale", out_options.HotspotScale, ValueRange<double>{ 0.0, 5.0 }, "S", "Lava of one hotspot eruption pulse.")
            .Value("hotspot-frequency", out_options.DriveShape.HotspotFrequency, ValueRange<double>{ 0.1, 5.0 }, "S", "How often hotspots erupt.");

        FlagSet rockFlags("Dials: rock and mountains");
        rockFlags
            .Value("argand", out_options.Argand, ValueRange<double>{ k_MinArgand, 20.0 }, "Ar",
                   "Sheet Argand number at Earth's gravity. The planet scales it, so the rock stays the same.")
            .Value("wear", out_options.Wear, ValueRange<double>{ 0.0, 10.0 }, "S", "How fast steep land wears; 0.25 = default (rivers wear the rest), 1 = as in our erosion, 0 = none.")
            .Value("river-wear", out_options.RiverWear, ValueRange<double>{ 0.0, 10.0 }, "S", "How fast rivers wear ground that stands above them, flat tops too; 1 = as in nature, 0 = off.")
            .Value("river-closed-depth-km", out_options.RiverClosedDepthKm, ValueRange<double>{ 0.0, 100.0 }, "km", "Rivers end in a closed basin at least this deep; shallower ones overflow. 0 = all overflow.")
            .Value("river-valleys", out_options.RiverValleys, ValueRange<double>{ 0.0, 10.0 }, "S", "How fast large rivers cut valleys, a way out of high basins too; 1 = the full river law, 0 = off.")
            .Value("rain-from-sea", out_options.RainFromSea, ValueRange<double>{ 0.0, 10.0 }, "S", "How strongly a small sea means little rain, so that water wears the land less; 1 = rain goes with the share of the planet under water, 0 = off.")
            .Value("wave-wear", out_options.WaveWear, ValueRange<double>{ 0.0, 10.0 }, "S", "How fast waves wear coasts down to 0.15 km under the sea; 1 = 10 km per My in open sea, 0 = off.")
            .Value("surface-delay", out_options.SurfaceDelay, ValueRange<int32_t>{ 0, 1 }, "N", "Rivers, waves, volcanoes, basins and the sea act N slow updates (0.2 My each) after the surface that they come from. 1 = their CPU work runs beside the GPU, 0 = the GPU waits.")
            .Value("wave-rock", out_options.WaveRock, ValueRange<double>{ 0.0, 1.0 }, "F", "How much faster waves wear weak rock than hard rock; 1 = as in nature, 0 = all rock alike.")
            .Value("plate-drift", out_options.PlateDrift, ValueRange<double>{ 0.0, 1.0 }, "F", "Share of the mantle's push that a continent takes as one stiff plate; the rest squeezes it. 0 = off.")
            .Value("slab-pull", out_options.SlabPull, ValueRange<double>{ 0.0, 1.0 }, "F", "Share of the weight of a sinking plate that pulls the arc toward the trench and opens seas behind it, 0 = off.")
            .Value("quiet-coast", out_options.QuietCoast, ValueRange<double>{ 0.0, 100.0 }, "KM_PER_MY", "How much more push a quiet coast needs to start a trench than a trench needs to go on, 0 = no more.")
            .Value("trench-scrape", out_options.TrenchScrape, ValueRange<double>{ 0.0, 1.0 }, "F", "Share of the mud at a trench that is scraped off the sinking plate and lifts a coast range, 0 = off.")
            .Value("trait-span", out_options.TraitLog2Span, ValueRange<double>{ 0.0, 4.0 }, "log2", "How much stiffer cratons are than belts.")
            .Value("flexure-gain", out_options.FlexureGain, ValueRange<double>{ 0.0, 5.0 }, "G", "How far the plate bends under mountains.")
            .Value("dynamic-topo-scale", out_options.DynamicTopoScale, ValueRange<double>{ 0.0, 5.0 }, "S", "Swells and troughs of the mantle.")
            .Value("terrane-count", out_options.TerraneCount, ValueRange<int32_t>{ 0, 32 }, "N", "Small plateaus in the ocean at the start.")
            .Value("voronoi-cratons", out_options.TraitField.VoronoiCount, ValueRange<int32_t>{ 4, 400 }, "N", "Number of cratons.")
            .Value("voronoi-belt-km", out_options.TraitField.VoronoiBeltKm, ValueRange<double>{ 25.0, 1000.0 }, "km", "Half-width of the weak belts between cratons.")
            .Value("voronoi-belt-share", out_options.TraitField.VoronoiBeltShare, ValueRange<double>{ 0.0, 1.0 }, "F", "Share of craton edges with a belt.")
            .Value("voronoi-belt-spread", out_options.TraitField.VoronoiBeltSpread, ValueRange<double>{ 0.0, 3.0 }, "S", "Log2 spread of the belt widths.")
            .Value("voronoi-belt-gaps", out_options.TraitField.VoronoiBeltGaps, ValueRange<double>{ 0.0, 0.8 }, "F", "Share of the belts' length that is as stiff as the cratons beside it, 0 = belts without gaps.")
            .Value("province-spread", out_options.TraitField.ProvinceSpread, ValueRange<double>{ 0.0, 1.0 }, "F", "How much the rock of the cratons differs, granite-rich to basalt-rich.")
            .Value("rock-density-contrast", out_options.RockDensityContrast, ValueRange<double>{ 0.0, 2.0 }, "S", "How much denser basalt is than granite; 1 = as in nature.")
            .Value("rock-flow-contrast", out_options.RockFlowContrast, ValueRange<double>{ 0.0, 6.0 }, "D", "Hot basalt is 10^D times stiffer than hot granite.")
            .Value("rock-heat-contrast", out_options.RockHeatContrast, ValueRange<double>{ 0.0, 3.0 }, "S", "How much more radioactive heat granite makes; 1 = as in nature, 0 = off.")
            .Value("deep-basalt-contrast", out_options.DeepBasaltContrast, ValueRange<double>{ 0.0, 2.0 }, "S", "How much heavier deep basalt gets; 1 = as in nature, 0 = off.")
            .Value("voronoi-mobile-share", out_options.TraitField.VoronoiMobileShare, ValueRange<double>{ 0.0, 0.8 }, "F", "Share of cratons that start as weak mobile blocks.")
            .Value("voronoi-belt-trait", out_options.TraitField.BeltTrait, ValueRange<double>{ -1.0, 0.5 }, "T", "Stiffness trait inside weak suture belts.");

        FlagSet startFlags("Dials: starting continent outline");
        startFlags
            .Value("start-macro-freq", out_options.ContinentShape.MacroFreq, ValueRange<double>{ 0.4, 6.0 }, "F", "Outline macro noise frequency (few large vs many small continents).")
            .Value("start-warp-amp", out_options.ContinentShape.WarpAmp, ValueRange<double>{ 0.0, 1.5 }, "A", "Domain warp amplitude for outlines and cratons.")
            .Value("start-warp-freq", out_options.ContinentShape.WarpFreq, ValueRange<double>{ 0.4, 6.0 }, "F", "Domain warp frequency.")
            .Value("start-macro-weight", out_options.ContinentShape.MacroWeight, ValueRange<double>{ 0.0, 1.0 }, "W", "Share of macro vs detail noise in the outline.")
            .Value("start-detail-freq", out_options.ContinentShape.DetailFreq, ValueRange<double>{ 1.0, 14.0 }, "F", "Unwarped detail noise frequency for the outline.")
            .Value("start-noise-gain", out_options.ContinentShape.NoiseGain, ValueRange<double>{ 0.15, 0.85 }, "G", "Per-octave amplitude gain of outline fBm.")
            .Value("start-coast-ramp-km", out_options.ContinentShape.CoastRampKm, ValueRange<double>{ 20.0, 600.0 }, "km", "Distance over which coastal crust ramps to interior thickness.")
            .Value("start-thick-spread-km", out_options.ContinentShape.CratonThickSpreadKm, ValueRange<double>{ 0.0, 15.0 }, "km", "Per-craton interior crust thickness spread (+/- km).")
            .Value("start-craton-outline", out_options.ContinentShape.CratonOutlineMix, ValueRange<double>{ 0.0, 1.0 }, "M", "Blend from noise outline (0) to craton-block outline (1).")
            .Value("start-craton-isolation", out_options.ContinentShape.CratonIsolation, ValueRange<double>{ 0.0, 1.0 }, "I", "Carve ocean channels along craton sutures to isolate starting continents.");

        FlagSet arcFlags("Dials: volcanic arcs");
        arcFlags
            .Value("arc-rate", out_options.ArcDepositRate, ValueRange<double>{ 0.0, 5.0 }, "R", "How much crust the arcs build.")
            .Value("slab-depth-km", out_options.SlabDepthKm, ValueRange<double>{ 30.0, 300.0 }, "km", "Depth of the sinking plate under the arc.")
            .Value("slab-dip-deg", out_options.SlabDipDeg, ValueRange<double>{ 10.0, 75.0 }, "deg", "Dip of the sinking plate. Flat: arcs far inland.")
            .Value("arc-band-width-km", out_options.ArcBandWidthKm, ValueRange<double>{ 10.0, 150.0 }, "km", "Half-width of the arc.")
            .Value("arc-pauses", out_options.ArcPauses, ValueRange<double>{ 0.0, 1.0 }, "F", "Two thirds of an arc rest while the others flare up, with the same lava in all; 0 = lava all along, 1 = full rests. Needs --arc-groups.")
            .Value("arc-groups", out_options.ArcGroups, ValueRange<double>{ 0.0, 1.0 }, "F", "Arcs of separate volcanoes behind a sharp front; 1 = as in nature, 0 = an even band.")
            .Value("hotspot-groups", out_options.HotspotGroups, ValueRange<double>{ 0.0, 1.0 }, "F", "Hotspot chains of separate volcanoes; 1 = as in nature, 0 = one wide pile per pulse.")
            .Value("eruption-ocean-share", out_options.EruptionOceanShare, ValueRange<double>{ 0.0, 1.0 }, "F", "Share of large hotspot pulses on thin crust.")
            .Value("eruption-land-scale", out_options.EruptionLandScale, ValueRange<double>{ 0.0, 2.0 }, "S", "Size of large hotspot pulses on land.");

        FlagSet driveFlags("Dials: mantle drive and rifts");
        driveFlags
            .Value("drive-segment-deg", out_options.DriveShape.SegmentDeg, ValueRange<double>{ 0.0, 90.0 }, "deg", "Drive arc segment length (0 = straight).")
            .Value("drive-bend", out_options.DriveShape.Bend, ValueRange<double>{ 0.0, 0.5 }, "F", "Drive arc bend fraction.")
            .Value("drive-strength-jitter", out_options.DriveShape.StrengthJitter, ValueRange<double>{ 0.0, 0.9 }, "F", "Per-segment drive strength jitter.")
            .Value("drive-time-jitter", out_options.DriveShape.TimeJitter, ValueRange<double>{ 0.0, 1.0 }, "F", "Per-segment drive timing jitter.")
            .Value("drive-cells", out_options.DriveShape.CellCount, ValueRange<int32_t>{ 4, 16 }, "N", "Mantle convection cells per wave (default 6).")
            .Value("drive-wave-my", out_options.DriveShape.WaveMy, ValueRange<double>{ 60.0, 450.0 }, "My", "Duration of one mantle convection wave in My (default 210).")
            .Value("drive-wave-blend", out_options.DriveShape.WaveBlend, ValueRange<double>{ 0.0, 1.0 }, "B", "Crossfade blend strength between mantle waves (0 sharp, 1 continuous).")
            .Value("drive-speed", out_options.DriveShape.SpeedScale, ValueRange<double>{ 0.1, 2.0 }, "S", "Scale mantle convection drive speed (default 1.0).")
            .Value("drive-hotspots", out_options.DriveShape.HotspotCount, ValueRange<int32_t>{ 0, 24 }, "N", "Number of drifting mantle hotspot plumes (default 7).")
            .Value("drive-lips", out_options.DriveShape.LipPerWave, ValueRange<int32_t>{ 0, 8 }, "N", "Number of flood basalt traps per convection wave (default 2).")
            .Value("heat-threshold", out_options.HeatRift.Threshold, ValueRange<double>{ 0.1, 1.0 }, "H", "Heat under a continent at which it rifts.")
            .Value("rift-cooldown-my", out_options.HeatRift.CooldownMy, ValueRange<double>{ 0.0, 1000.0 }, "My", "Minimum time between two rifts.")
            .Value("rift-speed", out_options.HeatRift.SpeedKmPerMy, ValueRange<double>{ 1.0, 80.0 }, "km/My", "Peak speed of a rift.")
            .Value("rift-radius-km", out_options.HeatRift.RadiusKm, ValueRange<double>{ 80.0, 800.0 }, "km", "Width of the mantle flow under a rift.")
            .Value("rift-plates", out_options.HeatRift.PlateShare, ValueRange<double>{ 0.0, 1.0 }, "S", "Share of a rift's push that moves its two sides as stiff plates.")
            .Value("rift-weak-start", out_options.HeatRift.WeakStart, ValueRange<double>{ 0.0, 1.0 }, "H", "Heat that weak crust saves a rift, and that stiff crust costs it.")
            .Value("rift-crack", out_options.HeatRift.CrackStrain, ValueRange<double>{ 0.0, 1.5 }, "D", "Strain that the crust along a new rift's line starts with.")
            .Value("rift-ramp-my", out_options.HeatRift.RampMy, ValueRange<double>{ 1.0, 200.0 }, "My", "Time until a rift has its full speed.")
            .Value("rift-onset", out_options.RiftOnsetStrain, "D", "Strain at which a rift gets weak.");

        FlagSet testFlags("For tests");
        testFlags
            .Choice("scene", out_options.Scene, std::span<const NamedValue<SphereSceneKind>>{ k_SceneChoices }, "spin_pole: a stiff continent that turns over the pole.")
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

        const std::array<const FlagSet*, 8> layers
        {
            &runFlags,
            &worldFlags,
            &rockFlags,
            &startFlags,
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

        const bool writesCheckpoints = out_options.CheckpointEveryMy > 0.0 || out_options.StopMy > 0.0;

        if (writesCheckpoints && out_options.OutDir.empty())
        {
            std::cerr << "PlanetContinuumSphere: a checkpoint needs --out-dir\n";
            return ParseOptionsResult::Error;
        }

        if (waterOceans.has_value())
        {
            out_options.Planet.Water.Water = planet::Quantity<planet::MassUnit>{ *waterOceans, planet::MassUnit::EarthOcean };
            out_options.World = planet::MakePlanetConstants(out_options.Planet);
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

            planet::PlanetDescriptor& world = out_options.Planet;
            world = loaded.Descriptor;

            if (HasControls(world.Controls))
            {
                ApplyControls(world.Controls, out_options);

                // what the file names itself wins over a control
                if (loaded.FileNames("Crust", "ContinentShare"))
                {
                    world.Crust.ContinentShare = loaded.Descriptor.Crust.ContinentShare;
                }

                if (loaded.FileNames("Water", "Water"))
                {
                    world.Water.Water = loaded.Descriptor.Water.Water;
                }

                if (loaded.FileNames("Art", "HotspotScale"))
                {
                    world.Art.HotspotScale = loaded.Descriptor.Art.HotspotScale;
                }

                if (loaded.FileNames("Art", "HotspotFrequency"))
                {
                    world.Art.HotspotFrequency = loaded.Descriptor.Art.HotspotFrequency;
                }

                if (loaded.FileNames("Art", "FloodBasaltScale"))
                {
                    world.Art.FloodBasaltScale = loaded.Descriptor.Art.FloodBasaltScale;
                }
            }

            out_options.World = planet::MakePlanetConstants(world);
            out_options.Seed = world.Seed;
            out_options.LandFraction = world.Crust.ContinentShare;
            out_options.ChannelScale = world.Crust.LowerCrustFlow;
            out_options.HotspotScale = world.Art.HotspotScale;
            out_options.DriveShape.HotspotFrequency = world.Art.HotspotFrequency;
            out_options.LipScale = world.Art.FloodBasaltScale;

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
