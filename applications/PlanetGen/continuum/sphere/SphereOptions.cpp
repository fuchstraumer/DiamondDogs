#include "SphereOptions.hpp"
#include "RhiFlags.hpp"
#include "SphereConstants.hpp"
#include "SphereTypes.hpp"
#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

namespace continuum::sphere
{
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
            .HeatRift = HeatRiftSpec{ .Enabled = true, .TauMy = 80.0, .Threshold = 0.72, .SpeedKmPerMy = 35.0, .RadiusKm = 260.0, .RampMy = 40.0, .LifeMy = 160.0, .CooldownMy = 80.0, .Reserve = 96 },
            .CycleStyle = CycleStyleKind::Legacy,
            .SeaLevel = SeaLevelKind::Basin,
            .GalAssemble = GalAssembleKind::Direct,
            .FineSmoother = FineSmootherKind::Assembled,
            .RiftOnsetStrain = k_DamageSoftScale,
            .SheetScale = 1u,
            .Palette = AtlasPaletteKind::Earth,
            .Seed = 1u,
            .LandFraction = 0.55,
            .CommandLine = {},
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

    bool ParseOptions(std::span<char* const> arguments, RunOptions& out_options)
    {
        out_options.CommandLine.clear();

        for (size_t idx = 0u; idx < arguments.size(); ++idx)
        {
            if (idx > 0u)
            {
                out_options.CommandLine.push_back(' ');
            }

            const std::string_view token{ arguments[idx] };

            if (token.find(' ') != std::string_view::npos)
            {
                out_options.CommandLine.push_back('"');
                out_options.CommandLine.append(token);
                out_options.CommandLine.push_back('"');
            }
            else
            {
                out_options.CommandLine.append(token);
            }
        }

        for (size_t idx = 1u; idx < arguments.size(); ++idx)
        {
            const std::string_view arg{ arguments[idx] };

            if (arg.starts_with("--scene="))
            {
                const std::string_view val = arg.substr(8u);

                if (val == "spin_pole")
                {
                    out_options.Scene = SphereSceneKind::SpinPole;
                }
                else if (val == "g2_earth")
                {
                    out_options.Scene = SphereSceneKind::G2Earth;
                }
                else if (val == "noise_earth")
                {
                    out_options.Scene = SphereSceneKind::NoiseEarth;
                }
                else
                {
                    std::cerr << std::format("Unknown --scene={}\n", val);
                    return false;
                }
            }
            else if (arg.starts_with("--order="))
            {
                uint32_t parsed = 0u;
                const std::string_view val = arg.substr(8u);
                const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), parsed);

                if (ec != std::errc{} || ptr != val.data() + val.size() || parsed < 1u || parsed > 9u)
                {
                    std::cerr << std::format("Invalid --order={} (expected 1..9)\n", val);
                    return false;
                }

                out_options.Order = parsed;
            }
            else if (arg.starts_with("--out-dir="))
            {
                out_options.OutDir = std::filesystem::path(arg.substr(10u));
            }
            else if (arg.starts_with("--pt-tol="))
            {
                out_options.PtTol = std::stof(std::string(arg.substr(9u)));
            }
            else if (arg.starts_with("--pt-damp="))
            {
                out_options.PtDamp = std::stof(std::string(arg.substr(10u)));
            }
            else if (arg.starts_with("--pt-cfl="))
            {
                out_options.PtCfl = std::stof(std::string(arg.substr(9u)));
            }
            else if (arg == "--solver=pt")
            {
                out_options.Solver = SolverKind::PseudoTransient;
            }
            else if (arg == "--solver=mg")
            {
                out_options.Solver = SolverKind::Multigrid;
            }
            else if (arg.starts_with("--mg-max-iters="))
            {
                out_options.MgMaxIters = std::stoi(std::string(arg.substr(15u)));
            }
            else if (arg.starts_with("--mg-setup-every="))
            {
                out_options.MgSetupEvery = std::max(1, std::stoi(std::string(arg.substr(17u))));
            }
            else if (arg.starts_with("--pt-max-iters="))
            {
                out_options.PtMaxIters = std::stoi(std::string(arg.substr(15u)));
            }
            else if (arg.starts_with("--span-my="))
            {
                out_options.SpanMyOverride = std::stod(std::string(arg.substr(10u)));
            }
            else if (arg.starts_with("--capture-every-my="))
            {
                out_options.CaptureEveryMy = std::stod(std::string(arg.substr(19u)));
            }
            else if (arg.starts_with("--basal-drag="))
            {
                out_options.BasalDragPaSPerM = std::stod(std::string(arg.substr(13u)));
            }
            else if (arg.starts_with("--argand="))
            {
                out_options.Argand = std::clamp(std::stod(std::string(arg.substr(9u))), 0.2, 20.0);
            }
            else if (arg.starts_with("--ex-w="))
            {
                out_options.ExWKm = std::max(std::stod(std::string(arg.substr(7u))), 0.0);
            }
            else if (arg.starts_with("--channel-scale="))
            {
                out_options.ChannelScale = std::clamp(std::stod(std::string(arg.substr(16u))), 0.0, 10.0);
            }
            else if (arg.starts_with("--trait-span="))
            {
                out_options.TraitLog2Span = std::clamp(std::stod(std::string(arg.substr(13u))), 0.0, 4.0);
            }
            else if (arg.starts_with("--rheology-n="))
            {
                out_options.RheologyN = std::clamp(std::stod(std::string(arg.substr(13u))), 1.0, 10.0);
            }
            else if (arg.starts_with("--collision-stall-km="))
            {
                out_options.CollisionStallKm = std::max(std::stod(std::string(arg.substr(21u))), 0.0);
            }
            else if (arg.starts_with("--arc-rate="))
            {
                out_options.ArcDepositRate = std::clamp(std::stod(std::string(arg.substr(11u))), 0.0, 5.0);
            }
            else if (arg.starts_with("--arc-return="))
            {
                out_options.ArcReturnRatio = std::clamp(std::stod(std::string(arg.substr(13u))), 0.0, 3.0);
            }
            else if (arg.starts_with("--terrane-count="))
            {
                out_options.TerraneCount = std::clamp(std::stoi(std::string(arg.substr(16u))), 0, 16);
            }
            else if (arg.starts_with("--flexure-te="))
            {
                out_options.FlexureTeKm = std::clamp(std::stod(std::string(arg.substr(13u))), 0.0, 120.0);
            }
            else if (arg.starts_with("--flexure-gain="))
            {
                out_options.FlexureGain = std::clamp(std::stod(std::string(arg.substr(15u))), 0.0, 5.0);
            }
            else if (arg.starts_with("--lip-scale="))
            {
                out_options.LipScale = std::clamp(std::stod(std::string(arg.substr(12u))), 0.0, 5.0);
            }
            else if (arg.starts_with("--dynamic-topo-scale="))
            {
                out_options.DynamicTopoScale = std::clamp(std::stod(std::string(arg.substr(21u))), 0.0, 5.0);
            }
            else if (arg.starts_with("--hotspot-scale="))
            {
                out_options.HotspotScale = std::clamp(std::stod(std::string(arg.substr(16u))), 0.0, 5.0);
            }
            else if (arg.starts_with("--edot-tau-my="))
            {
                out_options.EdotTauMy = std::clamp(std::stod(std::string(arg.substr(14u))), 0.05, 50.0);
            }
            else if (arg.starts_with("--bicg-restart="))
            {
                out_options.BicgRestartIters = std::clamp(std::stoi(std::string(arg.substr(15u))), 1, 1000);
            }
            else if (arg.starts_with("--erosion-d="))
            {
                out_options.ErosionDKm2PerMy = std::clamp(std::stod(std::string(arg.substr(12u))), 0.0, 5000.0);
            }
            else if (arg.starts_with("--denude-tau-my="))
            {
                out_options.DenudeTauMy = std::clamp(std::stod(std::string(arg.substr(16u))), 0.0, 100000.0);
            }
            else if (arg.starts_with("--denude-margin="))
            {
                out_options.DenudeMarginShare = std::clamp(std::stod(std::string(arg.substr(16u))), 0.0, 1.0);
            }
            else if (arg.starts_with("--denude-trench="))
            {
                out_options.DenudeTrenchShare = std::clamp(std::stod(std::string(arg.substr(16u))), 0.0, 1.0);
            }
            else if (arg.starts_with("--trait-field="))
            {
                const std::string_view val = arg.substr(14u);

                if (val == "fbm")
                {
                    out_options.TraitField.Kind = TraitFieldKind::Fbm;
                }
                else if (val == "cratons")
                {
                    out_options.TraitField.Kind = TraitFieldKind::Cratons;
                }
                else if (val == "swiss")
                {
                    out_options.TraitField.Kind = TraitFieldKind::Swiss;
                }
                else if (val == "voronoi")
                {
                    out_options.TraitField.Kind = TraitFieldKind::Voronoi;
                }
                else
                {
                    std::cerr << std::format("Unknown --trait-field={} (expected fbm, cratons, swiss or voronoi)\n", val);
                    return false;
                }
            }
            else if (arg.starts_with("--craton-freq="))
            {
                out_options.TraitField.CratonFreq = std::clamp(std::stod(std::string(arg.substr(14u))), 0.5, 16.0);
            }
            else if (arg.starts_with("--belt-freq="))
            {
                out_options.TraitField.BeltFreq = std::clamp(std::stod(std::string(arg.substr(12u))), 0.5, 32.0);
            }
            else if (arg.starts_with("--denude-basin="))
            {
                out_options.DenudeBasinShare = std::clamp(std::stod(std::string(arg.substr(15u))), 0.0, 1.0);
            }
            else if (arg.starts_with("--basin-fill="))
            {
                out_options.BasinFillFraction = std::clamp(std::stod(std::string(arg.substr(13u))), 0.0, 1.0);
            }
            else if (arg.starts_with("--denude-floor-km="))
            {
                out_options.DenudeFloorKm = std::clamp(std::stod(std::string(arg.substr(18u))), 0.0, 2.0);
            }
            else if (arg.starts_with("--denude-shelf-km="))
            {
                out_options.DenudeShelfKm = std::clamp(std::stod(std::string(arg.substr(18u))), 0.0, 3.0);
            }
            else if (arg.starts_with("--drive-segment-deg="))
            {
                out_options.DriveShape.SegmentDeg = std::clamp(std::stod(std::string(arg.substr(20u))), 0.0, 90.0);
            }
            else if (arg.starts_with("--drive-bend="))
            {
                out_options.DriveShape.Bend = std::clamp(std::stod(std::string(arg.substr(13u))), 0.0, 0.5);
            }
            else if (arg.starts_with("--drive-strength-jitter="))
            {
                out_options.DriveShape.StrengthJitter = std::clamp(std::stod(std::string(arg.substr(24u))), 0.0, 0.9);
            }
            else if (arg.starts_with("--drive-time-jitter="))
            {
                out_options.DriveShape.TimeJitter = std::clamp(std::stod(std::string(arg.substr(20u))), 0.0, 1.0);
            }
            else if (arg.starts_with("--voronoi-cratons="))
            {
                out_options.TraitField.VoronoiCount = std::clamp(std::stoi(std::string(arg.substr(18u))), 4, 400);
            }
            else if (arg.starts_with("--voronoi-belt-share="))
            {
                out_options.TraitField.VoronoiBeltShare = std::clamp(std::stod(std::string(arg.substr(21u))), 0.0, 1.0);
            }
            else if (arg.starts_with("--voronoi-belt-spread="))
            {
                out_options.TraitField.VoronoiBeltSpread = std::clamp(std::stod(std::string(arg.substr(22u))), 0.0, 3.0);
            }
            else if (arg.starts_with("--voronoi-belt-km="))
            {
                out_options.TraitField.VoronoiBeltKm = std::clamp(std::stod(std::string(arg.substr(18u))), 25.0, 1000.0);
            }
            else if (arg.starts_with("--eruption-ocean-share="))
            {
                out_options.EruptionOceanShare = std::clamp(std::stod(std::string(arg.substr(23u))), 0.0, 1.0);
            }
            else if (arg.starts_with("--eruption-land-scale="))
            {
                out_options.EruptionLandScale = std::clamp(std::stod(std::string(arg.substr(22u))), 0.0, 2.0);
            }
            else if (arg.starts_with("--rift-mode="))
            {
                const std::string_view val = arg.substr(12u);

                if (val == "scheduled")
                {
                    out_options.HeatRift.Enabled = false;
                }
                else if (val == "heat")
                {
                    out_options.HeatRift.Enabled = true;
                }
                else
                {
                    std::cerr << std::format("Unknown --rift-mode={} (expected scheduled or heat)\n", val);
                    return false;
                }
            }
            else if (arg.starts_with("--heat-tau-my="))
            {
                out_options.HeatRift.TauMy = std::clamp(std::stod(std::string(arg.substr(14u))), 5.0, 1000.0);
            }
            else if (arg.starts_with("--heat-threshold="))
            {
                out_options.HeatRift.Threshold = std::clamp(std::stod(std::string(arg.substr(17u))), 0.1, 1.0);
            }
            else if (arg.starts_with("--rift-speed="))
            {
                out_options.HeatRift.SpeedKmPerMy = std::clamp(std::stod(std::string(arg.substr(13u))), 1.0, 80.0);
            }
            else if (arg.starts_with("--rift-radius-km="))
            {
                out_options.HeatRift.RadiusKm = std::clamp(std::stod(std::string(arg.substr(17u))), 80.0, 800.0);
            }
            else if (arg.starts_with("--rift-cooldown-my="))
            {
                out_options.HeatRift.CooldownMy = std::clamp(std::stod(std::string(arg.substr(19u))), 0.0, 1000.0);
            }
            else if (arg.starts_with("--rift-ramp-my="))
            {
                out_options.HeatRift.RampMy = std::clamp(std::stod(std::string(arg.substr(15u))), 1.0, 200.0);
            }
            else if (arg.starts_with("--swiss-share="))
            {
                out_options.TraitField.SwissShare = std::clamp(std::stod(std::string(arg.substr(14u))), 0.02, 0.8);
            }
            else if (arg.starts_with("--belt-width="))
            {
                out_options.TraitField.BeltWidth = std::clamp(std::stod(std::string(arg.substr(13u))), 0.0, 0.5);
            }
            else if (arg.starts_with("--craton-interior-km="))
            {
                out_options.CratonInteriorKm = std::clamp(std::stod(std::string(arg.substr(21u))), 20.0, 50.0);
            }
            else if (arg == "--tectonic-v2")
            {
                out_options.CycleStyle = CycleStyleKind::Dispersed;
            }
            else if (arg.starts_with("--cycle-style="))
            {
                const std::string_view val = arg.substr(14u);

                if (val == "legacy")
                {
                    out_options.CycleStyle = CycleStyleKind::Legacy;
                }
                else if (val == "dispersed")
                {
                    out_options.CycleStyle = CycleStyleKind::Dispersed;
                }
                else if (val == "ribbon")
                {
                    out_options.CycleStyle = CycleStyleKind::Ribbon;
                }
                else if (val == "cells")
                {
                    out_options.CycleStyle = CycleStyleKind::Cells;
                }
                else
                {
                    std::cerr << std::format("Unknown --cycle-style={} (expected legacy, dispersed, ribbon, or cells)\n", val);
                    return false;
                }
            }
            else if (arg.starts_with("--sea-level="))
            {
                const std::string_view val = arg.substr(12u);

                if (val == "basin")
                {
                    out_options.SeaLevel = SeaLevelKind::Basin;
                }
                else if (val == "volume")
                {
                    out_options.SeaLevel = SeaLevelKind::Volume;
                }
                else if (val == "fixed")
                {
                    out_options.SeaLevel = SeaLevelKind::Fixed;
                }
                else
                {
                    std::cerr << std::format("Unknown --sea-level={} (expected basin, volume, or fixed)\n", val);
                    return false;
                }
            }
            else if (arg.starts_with("--l0-smoother="))
            {
                const std::string_view val = arg.substr(14u);

                if (val == "assembled")
                {
                    out_options.FineSmoother = FineSmootherKind::Assembled;
                }
                else if (val == "matrix-free")
                {
                    out_options.FineSmoother = FineSmootherKind::MatrixFree;
                }
                else
                {
                    std::cerr << std::format("Unknown --l0-smoother={} (expected assembled or matrix-free)\n", val);
                    return false;
                }
            }
            else if (arg.starts_with("--gal-assemble="))
            {
                const std::string_view val = arg.substr(15u);

                if (val == "direct")
                {
                    out_options.GalAssemble = GalAssembleKind::Direct;
                }
                else if (val == "probe")
                {
                    out_options.GalAssemble = GalAssembleKind::Probe;
                }
                else
                {
                    std::cerr << std::format("Unknown --gal-assemble={} (expected direct or probe)\n", val);
                    return false;
                }
            }
            else if (arg.starts_with("--rift-onset="))
            {
                out_options.RiftOnsetStrain = std::stod(std::string(arg.substr(13u)));
            }
            else if (arg.starts_with("--sheet-scale="))
            {
                out_options.SheetScale = static_cast<uint32_t>(std::clamp(std::stoi(std::string(arg.substr(14u))), 1, 4));
            }
            else if (arg.starts_with("--palette="))
            {
                const std::string_view val = arg.substr(10u);

                if (val == "earth")
                {
                    out_options.Palette = AtlasPaletteKind::Earth;
                }
                else if (val == "steppes")
                {
                    out_options.Palette = AtlasPaletteKind::Steppes;
                }
                else
                {
                    std::cerr << std::format("Unknown --palette={} (expected earth or steppes)\n", val);
                    return false;
                }
            }
            else if (arg.starts_with("--seed="))
            {
                out_options.Seed = static_cast<uint32_t>(std::stoul(std::string(arg.substr(7u))));
            }
            else if (arg.starts_with("--land-fraction="))
            {
                out_options.LandFraction = std::stod(std::string(arg.substr(16u)));
            }
            else if (arg == "--no-traits")
            {
                out_options.TraitsEnabled = false;
            }
            else if (arg == "--traits")
            {
                out_options.TraitsEnabled = true;
            }
            else if (arg == "--no-thinc")
            {
                out_options.ThincEnabled = false;
            }
            else if (arg.starts_with("--dump-solve-step="))
            {
                out_options.DumpSolveStep = std::stoi(std::string(arg.substr(18u)));
            }
            else if (arg.starts_with("--dump-raw-window="))
            {
                const std::string window(arg.substr(18u));
                const size_t comma = window.find(',');

                if (comma == std::string::npos)
                {
                    std::cerr << "--dump-raw-window needs <from My>,<to My>\n";
                    return false;
                }

                out_options.DumpRawFrames = true;
                out_options.DumpRawFromMy = std::stod(window.substr(0u, comma));
                out_options.DumpRawToMy = std::stod(window.substr(comma + 1u));
            }
            else if (arg == "--dump-raw")
            {
                out_options.DumpRawFrames = true;
            }
            else if (arg == "--no-markers")
            {
                out_options.MarkersEnabled = false;
            }
            else if (arg == "--markers")
            {
                out_options.MarkersEnabled = true;
            }
            else if (arg == "--loom-full-barriers")
            {
                out_options.LoomFullBarriers = true;
            }
            else if (arg == "--loom-host-fence")
            {
                out_options.LoomHostFence = true;
            }
            else if (arg.starts_with("--loom-barrier-range="))
            {
                const std::string range(arg.substr(21u));
                const size_t comma = range.find(',');

                if (comma == std::string::npos)
                {
                    std::cerr << "--loom-barrier-range needs <first>,<last>\n";
                    return false;
                }

                out_options.LoomFullBarriers = true;
                out_options.LoomBarrierFirst = std::stoi(range.substr(0u, comma));
                out_options.LoomBarrierLast = std::stoi(range.substr(comma + 1u));
            }
            else if (arg.starts_with("--dump-groups-step="))
            {
                out_options.DumpGroupsStep = std::stoi(std::string(arg.substr(19u)));
            }
            else if (arg.starts_with("--dump-groups="))
            {
                out_options.DumpGroupsDir = std::filesystem::path(std::string(arg.substr(14u)));
            }
            else if (arg == "--robust-buffers")
            {
                out_options.RobustBuffers = true;
            }
            else if (arg == "--loom-one-frame-slot")
            {
                out_options.LoomOneFrameSlot = true;
            }
            else if (arg == "--loom-timestamps-off")
            {
                out_options.LoomTimestampsOff = true;
            }
            else if (arg == "--loom-aliasing-off")
            {
                out_options.LoomAliasingOff = true;
            }
            else if (arg == "--loom-list-passes")
            {
                out_options.LoomListPasses = true;
            }
            else if (arg == "--loom-diagnostics")
            {
                out_options.LoomDiagnostics = true;
            }
            else if (arg == "--loom-poison")
            {
                out_options.LoomPoison = true;
            }
            else if (arg.starts_with("--validation="))
            {
                const std::string_view val = arg.substr(13u);

                if (val == "none")
                {
                    out_options.Validation = rhi::ValidationLayers::None;
                }
                else if (val == "full")
                {
                    out_options.Validation = rhi::ValidationLayers::Full;
                }
                else
                {
                    std::cerr << std::format("Unknown --validation={}\n", val);
                    return false;
                }
            }
            else
            {
                std::cerr << std::format("Unknown option {}\n", arg);
                return false;
            }
        }

        return true;
    }

}
