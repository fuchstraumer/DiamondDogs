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
            .Scene = SphereSceneKind::SpinPole,
            .Order = 6u,
            .OutDir = {},
            .PtTol = 1e-3f,
            .PtDamp = 0.90f,
            .PtCfl = 0.35f,
            .PtMaxIters = 2048,
            .Solver = SolverKind::Multigrid,
            .MgMaxIters = 80,
            .MgSetupEvery = k_MgSetupEverySteps,
            .Validation = rhi::ValidationLayers::Full,
            .TraitsEnabled = true,
            .ThincEnabled = true,
            .MarkersEnabled = true,
            .DumpRawFrames = false,
            .DumpRawFromMy = 0.0,
            .DumpRawToMy = std::numeric_limits<double>::max(),
            .DumpSolveStep = -1,
            .SpanMyOverride = 0.0,
            .CaptureEveryMy = 0.0,
            .BasalDragPaSPerM = k_EffectiveBasalDragPaSPerM,
            .Argand = 0.2,
            .ExWKm = k_ExWKm,
            .ChannelScale = 1.0,
            .TraitLog2Span = 2.0,
            .RheologyN = 1.0,
            .CollisionStallKm = 0.0,
            .ArcDepositRate = 0.0,
            .ArcReturnRatio = 1.0,
            .ArcV2 = false,
            .SlabDepthKm = 105.0,
            .SlabDipDeg = 35.0,
            .ArcBandWidthKm = 45.0,
            .TerraneCount = 6,
            .FlexureTeKm = 0.0,
            .FlexureGain = 1.0,
            .LipScale = 1.0,
            .DynamicTopoScale = 1.0,
            .HotspotScale = 1.0,
            .EruptionOceanShare = 0.6,
            .EruptionLandScale = 1.0,
            .ErosionDKm2PerMy = 0.0,
            .DenudeTauMy = 0.0,
            .DenudeMarginShare = 0.7,
            .DenudeTrenchShare = 0.2,
            .DenudeShelfKm = 0.15,
            .DenudeFloorKm = 0.2,
            .DenudeBasinShare = 0.0,
            .BasinFillFraction = 0.5,
            .EdotTauMy = k_TauEMy,
            .BicgRestartIters = k_BicgRestartIters,
            .CratonInteriorKm = 36.0,
            .TraitField = TraitFieldSpec{ .Kind = TraitFieldKind::Voronoi, .CratonFreq = 2.0, .BeltFreq = 4.0, .BeltWidth = 0.10, .SwissShare = 0.25, .VoronoiCount = 28, .VoronoiBeltKm = 700.0, .VoronoiBeltShare = 0.7, .VoronoiBeltSpread = 1.0 },
            .DriveShape = DriveShapeSpec{ .SegmentDeg = 15.0, .Bend = 0.15, .StrengthJitter = 0.45, .TimeJitter = 0.35 },
            .HeatRift = HeatRiftSpec{ .Enabled = true, .Legacy = false, .TauMy = 80.0, .Threshold = 0.72, .SpeedKmPerMy = 35.0, .RadiusKm = 260.0, .RampMy = 40.0, .LifeMy = 160.0, .CooldownMy = 80.0, .Reserve = 96 },
            .SeaLevel = SeaLevelKind::Basin,
            .GalAssemble = GalAssembleKind::Direct,
            .FineSmoother = FineSmootherKind::Assembled,
            .RiftOnsetStrain = k_DamageSoftScale,
            .SheetScale = 1u,
            .Palette = AtlasPaletteKind::Earth,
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
        constexpr std::array<NamedValue<SolverKind>, 2> k_SolverChoices
        {
            NamedValue<SolverKind>{ "pt", SolverKind::PseudoTransient },
            NamedValue<SolverKind>{ "mg", SolverKind::Multigrid },
        };
        constexpr std::array<NamedValue<TraitFieldKind>, 4> k_TraitFieldChoices
        {
            NamedValue<TraitFieldKind>{ "fbm", TraitFieldKind::Fbm },
            NamedValue<TraitFieldKind>{ "cratons", TraitFieldKind::Cratons },
            NamedValue<TraitFieldKind>{ "swiss", TraitFieldKind::Swiss },
            NamedValue<TraitFieldKind>{ "voronoi", TraitFieldKind::Voronoi },
        };
        constexpr std::array<NamedValue<bool>, 2> k_RiftModeChoices
        {
            NamedValue<bool>{ "scheduled", false },
            NamedValue<bool>{ "heat", true },
        };
        constexpr std::array<NamedValue<SeaLevelKind>, 3> k_SeaLevelChoices
        {
            NamedValue<SeaLevelKind>{ "basin", SeaLevelKind::Basin },
            NamedValue<SeaLevelKind>{ "volume", SeaLevelKind::Volume },
            NamedValue<SeaLevelKind>{ "fixed", SeaLevelKind::Fixed },
        };
        constexpr std::array<NamedValue<FineSmootherKind>, 2> k_FineSmootherChoices
        {
            NamedValue<FineSmootherKind>{ "assembled", FineSmootherKind::Assembled },
            NamedValue<FineSmootherKind>{ "matrix-free", FineSmootherKind::MatrixFree },
        };
        constexpr std::array<NamedValue<GalAssembleKind>, 2> k_GalAssembleChoices
        {
            NamedValue<GalAssembleKind>{ "direct", GalAssembleKind::Direct },
            NamedValue<GalAssembleKind>{ "probe", GalAssembleKind::Probe },
        };
        constexpr std::array<NamedValue<AtlasPaletteKind>, 2> k_PaletteChoices
        {
            NamedValue<AtlasPaletteKind>{ "earth", AtlasPaletteKind::Earth },
            NamedValue<AtlasPaletteKind>{ "steppes", AtlasPaletteKind::Steppes },
        };
        constexpr std::array<NamedValue<rhi::ValidationLayers>, 2> k_ValidationChoices
        {
            NamedValue<rhi::ValidationLayers>{ "none", rhi::ValidationLayers::None },
            NamedValue<rhi::ValidationLayers>{ "full", rhi::ValidationLayers::Full },
        };

        std::optional<std::array<double, 2>> dumpRawWindow;
        std::optional<std::array<int32_t, 2>> loomBarrierRange;

        FlagSet sceneFlags("Scene & Output");
        sceneFlags
            .Choice("scene", out_options.Scene, std::span<const NamedValue<SphereSceneKind>>{ k_SceneChoices }, "Simulation scene preset.")
            .Value("order", out_options.Order, ValueRange<uint32_t>{ 1u, 9u }, "N", "HEALPix grid order.")
            .Value("planet", out_options.PlanetFile, "file", "Planet descriptor (JSON). Other options win over it.")
            .Value("out-dir", out_options.OutDir, "dir", "Output capture directory.")
            .Value("span-my", out_options.SpanMyOverride, "My", "Simulation span override in My.")
            .Value("capture-every-my", out_options.CaptureEveryMy, "My", "Capture cadence in My.")
            .Value("seed", out_options.Seed, "N", "Random seed for noise_earth.")
            .Value("land-fraction", out_options.LandFraction, "F", "Initial continental fraction.")
            .Value("sheet-scale", out_options.SheetScale, ValueRange<uint32_t>{ 1u, 4u }, "N", "Sheet PNG resolution multiplier.")
            .Choice("palette", out_options.Palette, std::span<const NamedValue<AtlasPaletteKind>>{ k_PaletteChoices }, "Atlas elevation color palette.")
            .Switch("dump-raw", out_options.DumpRawFrames, "Write raw float32 frame stacks and raw_frames.json.")
            .List("dump-raw-window", dumpRawWindow, "from,to", "Write raw frames only in [from, to] My.")
            .Value("dump-solve-step", out_options.DumpSolveStep, "N", "Dump velocity solve buffers at step N.")
            .Value("dump-groups", out_options.DumpGroupsDir, "dir", "Dump Loom pass group buffers to dir.")
            .Value("dump-groups-step", out_options.DumpGroupsStep, "N", "Step index for --dump-groups.")
            .Choice("validation", out_options.Validation, std::span<const NamedValue<rhi::ValidationLayers>>{ k_ValidationChoices }, "Vulkan validation layer level.");

        FlagSet tectonicFlags("Tectonics & Drive");
        tectonicFlags
            .Choice("sea-level", out_options.SeaLevel, std::span<const NamedValue<SeaLevelKind>>{ k_SeaLevelChoices }, "Capture-time sea level law.")
            .Value("basal-drag", out_options.BasalDragPaSPerM, "Pa*s/m", "Effective basal drag coefficient.")
            .Value("argand", out_options.Argand, ValueRange<double>{ k_MinArgand, 20.0 }, "Ar",
                   "Sheet Argand number at Earth's gravity. The planet scales it, so the rock stays the same.")
            .Value("ex-w", out_options.ExWKm, ValueRange<double>{ 0.0, 1.0e6 }, "km", "Excess-thickness weakening scale.")
            .Value("channel-scale", out_options.ChannelScale, ValueRange<double>{ 0.0, 10.0 }, "S", "Lower-crustal channel flow scale.")
            .Value("trait-span", out_options.TraitLog2Span, ValueRange<double>{ 0.0, 4.0 }, "log2", "Log2 stiffness contrast span.")
            .Value("rheology-n", out_options.RheologyN, ValueRange<double>{ 1.0, 10.0 }, "n", "Power-law viscosity exponent.")
            .Value("collision-stall-km", out_options.CollisionStallKm, ValueRange<double>{ 0.0, 1.0e6 }, "km", "Downwelling stall thickness.")
            .Value("arc-rate", out_options.ArcDepositRate, ValueRange<double>{ 0.0, 5.0 }, "R", "Subduction arc crust deposit rate.")
            .Value("arc-return", out_options.ArcReturnRatio, ValueRange<double>{ 0.0, 3.0 }, "R", "Arc-to-subduction return ratio.")
            .Toggle("arc-v2", out_options.ArcV2, "Enable slab-geometry volcanic arc band (depth / tan(dip)).")
            .Value("slab-depth-km", out_options.SlabDepthKm, ValueRange<double>{ 30.0, 300.0 }, "km", "Subducting slab dehydration depth beneath volcanic arcs.")
            .Value("slab-dip-deg", out_options.SlabDipDeg, ValueRange<double>{ 10.0, 75.0 }, "deg", "Subducting slab dip angle in degrees.")
            .Value("arc-band-width-km", out_options.ArcBandWidthKm, ValueRange<double>{ 10.0, 150.0 }, "km", "Gaussian half-width of the volcanic arc band.")
            .Value("terrane-count", out_options.TerraneCount, ValueRange<int32_t>{ 0, 16 }, "N", "Initial accreting micro-terranes.")
            .Value("flexure-te", out_options.FlexureTeKm, ValueRange<double>{ 0.0, 120.0 }, "km", "Elastic thickness Te for flexure.")
            .Value("flexure-gain", out_options.FlexureGain, ValueRange<double>{ 0.0, 5.0 }, "G", "Flexure amplitude gain.")
            .Value("lip-scale", out_options.LipScale, ValueRange<double>{ 0.0, 5.0 }, "S", "Flood basalt (LIP) volume scale.")
            .Value("dynamic-topo-scale", out_options.DynamicTopoScale, ValueRange<double>{ 0.0, 5.0 }, "S", "Dynamic topography amplitude scale.")
            .Value("hotspot-scale", out_options.HotspotScale, ValueRange<double>{ 0.0, 5.0 }, "S", "Hotspot deposit rate scale.")
            .Value("eruption-ocean-share", out_options.EruptionOceanShare, ValueRange<double>{ 0.0, 1.0 }, "F", "Share of large hotspot pulses on thin crust.")
            .Value("eruption-land-scale", out_options.EruptionLandScale, ValueRange<double>{ 0.0, 2.0 }, "S", "Size of large hotspot pulses on land.")
            .Value("craton-interior-km", out_options.CratonInteriorKm, ValueRange<double>{ 20.0, 50.0 }, "km", "Initial craton interior thickness.")
            .Choice("trait-field", out_options.TraitField.Kind, std::span<const NamedValue<TraitFieldKind>>{ k_TraitFieldChoices }, "Initial continental stiffness field.")
            .Value("craton-freq", out_options.TraitField.CratonFreq, ValueRange<double>{ 0.5, 16.0 }, "F", "Craton noise base frequency.")
            .Value("belt-freq", out_options.TraitField.BeltFreq, ValueRange<double>{ 0.5, 32.0 }, "F", "Weak belt noise frequency.")
            .Value("belt-width", out_options.TraitField.BeltWidth, ValueRange<double>{ 0.0, 0.5 }, "W", "Craton weak belt half-width.")
            .Value("swiss-share", out_options.TraitField.SwissShare, ValueRange<double>{ 0.02, 0.8 }, "F", "Weak land share for swiss field.")
            .Value("voronoi-cratons", out_options.TraitField.VoronoiCount, ValueRange<int32_t>{ 4, 400 }, "N", "Voronoi craton seed count.")
            .Value("voronoi-belt-km", out_options.TraitField.VoronoiBeltKm, ValueRange<double>{ 25.0, 1000.0 }, "km", "Voronoi belt half-width in km.")
            .Value("voronoi-belt-share", out_options.TraitField.VoronoiBeltShare, ValueRange<double>{ 0.0, 1.0 }, "F", "Share of Voronoi edges with a belt.")
            .Value("voronoi-belt-spread", out_options.TraitField.VoronoiBeltSpread, ValueRange<double>{ 0.0, 3.0 }, "S", "Log2 spread of Voronoi belt widths.")
            .Value("drive-segment-deg", out_options.DriveShape.SegmentDeg, ValueRange<double>{ 0.0, 90.0 }, "deg", "Drive arc segment length (0 = straight).")
            .Value("drive-bend", out_options.DriveShape.Bend, ValueRange<double>{ 0.0, 0.5 }, "F", "Drive arc bend fraction.")
            .Value("drive-strength-jitter", out_options.DriveShape.StrengthJitter, ValueRange<double>{ 0.0, 0.9 }, "F", "Per-segment drive strength jitter.")
            .Value("drive-time-jitter", out_options.DriveShape.TimeJitter, ValueRange<double>{ 0.0, 1.0 }, "F", "Per-segment drive timing jitter.")
            .Toggle("traits", out_options.TraitsEnabled, "Enable crustal stiffness trait field.")
            .Toggle("thinc", out_options.ThincEnabled, "Enable THINC shoreline sharpening.")
            .Toggle("markers", out_options.MarkersEnabled, "Enable tiled Marker-in-Cell provenance.");

        FlagSet riftFlags("Heat Rifts");
        riftFlags
            .Choice("rift-mode", out_options.HeatRift.Enabled, std::span<const NamedValue<bool>>{ k_RiftModeChoices }, "Breakup rift placement mode.")
            .Toggle("legacy-rifts", out_options.HeatRift.Legacy, "Use legacy heat-rift walk, uniform swell, and dt.")
            .Value("heat-tau-my", out_options.HeatRift.TauMy, ValueRange<double>{ 5.0, 1000.0 }, "My", "Mantle insulation heat time constant.")
            .Value("heat-threshold", out_options.HeatRift.Threshold, ValueRange<double>{ 0.1, 1.0 }, "H", "Heat threshold for rift nucleation.")
            .Value("rift-speed", out_options.HeatRift.SpeedKmPerMy, ValueRange<double>{ 1.0, 80.0 }, "km/My", "Peak heat-rift upwelling speed.")
            .Value("rift-radius-km", out_options.HeatRift.RadiusKm, ValueRange<double>{ 80.0, 800.0 }, "km", "Heat-rift source radius.")
            .Value("rift-cooldown-my", out_options.HeatRift.CooldownMy, ValueRange<double>{ 0.0, 1000.0 }, "My", "Minimum time between heat rifts.")
            .Value("rift-ramp-my", out_options.HeatRift.RampMy, ValueRange<double>{ 1.0, 200.0 }, "My", "Heat-rift ramp-in duration.")
            .Value("rift-onset", out_options.RiftOnsetStrain, "D", "Damage strain onset for rift weakening.");

        FlagSet denudeFlags("Denudation & Basins");
        denudeFlags
            .Value("erosion-d", out_options.ErosionDKm2PerMy, ValueRange<double>{ 0.0, 5000.0 }, "km2/My", "Hillslope diffusion coefficient.")
            .Value("denude-tau-my", out_options.DenudeTauMy, ValueRange<double>{ 0.0, 100000.0 }, "My", "Denudation relaxation time (0 = off).")
            .Value("denude-margin", out_options.DenudeMarginShare, ValueRange<double>{ 0.0, 1.0 }, "F", "Denuded share deposited on margins.")
            .Value("denude-trench", out_options.DenudeTrenchShare, ValueRange<double>{ 0.0, 1.0 }, "F", "Denuded share lost to trenches.")
            .Value("denude-shelf-km", out_options.DenudeShelfKm, ValueRange<double>{ 0.0, 3.0 }, "km", "Margin deposit target depth below sea.")
            .Value("denude-floor-km", out_options.DenudeFloorKm, ValueRange<double>{ 0.0, 2.0 }, "km", "Denudation relaxation floor above sea.")
            .Value("denude-basin", out_options.DenudeBasinShare, ValueRange<double>{ 0.0, 1.0 }, "F", "Denuded share routed to closed basins.")
            .Value("basin-fill", out_options.BasinFillFraction, ValueRange<double>{ 0.0, 1.0 }, "F", "Target fill fraction of basin depth.");

        FlagSet solverFlags("Solver");
        solverFlags
            .Choice("solver", out_options.Solver, std::span<const NamedValue<SolverKind>>{ k_SolverChoices }, "Velocity solver backend.")
            .Value("pt-tol", out_options.PtTol, "tol", "Relative residual tolerance.")
            .Value("pt-damp", out_options.PtDamp, "damp", "Pseudo-transient damping factor.")
            .Value("pt-cfl", out_options.PtCfl, "cfl", "Pseudo-transient CFL factor.")
            .Value("pt-max-iters", out_options.PtMaxIters, "N", "Maximum pseudo-transient iterations.")
            .Value("mg-max-iters", out_options.MgMaxIters, "N", "Maximum BiCGStab iterations.")
            .Value("mg-setup-every", out_options.MgSetupEvery, ValueRange<int32_t>{ 1, 1'000'000 }, "N", "Steps between multigrid setups.")
            .Value("edot-tau-my", out_options.EdotTauMy, ValueRange<double>{ 0.05, 50.0 }, "My", "Strain-rate viscosity relaxation time.")
            .Value("bicg-restart", out_options.BicgRestartIters, ValueRange<int32_t>{ 1, 1000 }, "N", "BiCGStab residual restart period.")
            .Choice("l0-smoother", out_options.FineSmoother, std::span<const NamedValue<FineSmootherKind>>{ k_FineSmootherChoices }, "Level-0 V-cycle smoother mode.")
            .Choice("gal-assemble", out_options.GalAssemble, std::span<const NamedValue<GalAssembleKind>>{ k_GalAssembleChoices }, "Level-0 Galerkin assembly mode.");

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

        const std::array<const FlagSet*, 6> layers
        {
            &sceneFlags,
            &tectonicFlags,
            &riftFlags,
            &denudeFlags,
            &solverFlags,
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
            out_options.FlexureTeKm = out_options.World.ElasticThicknessKm;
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
