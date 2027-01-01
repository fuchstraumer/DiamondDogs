#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_CONSTANTS_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_CONSTANTS_HPP

#include "LoomKeys.hpp"
#include "RhiFlags.hpp"
#include "ShaderLibrary.host.hpp"
#include <array>
#include <cstdint>
#include <numbers>

namespace continuum::sphere
{
    namespace shaders = planet_continuum_shaders;
    using UniformsHost = shaders::SphereUniforms<shaders::CookProfile::Spirv, ::lodestone::LayoutRule::Std140>;
    using AdvectApplyPushParams = shaders::ContinuumSphere::AdvectApplyCS::Params<shaders::CookProfile::Spirv>;
    using MantleAwakeParams = shaders::ContinuumSphere::MantleAwakeCS::Params<shaders::CookProfile::Spirv>;
    using MantleDrivePushParams = shaders::ContinuumSphere::MantleDriveCS::Params<shaders::CookProfile::Spirv>;
    using MantleDepositPushParams = shaders::ContinuumSphere::MantleDepositCS::Params<shaders::CookProfile::Spirv>;
    using MarkerTileSortPushParams = shaders::ContinuumSphere::MarkerTileSortAndP2GCS::Params<shaders::CookProfile::Spirv>;
    using RenderSheetPushParams = shaders::ContinuumSphere::RenderSheetCS::Params<shaders::CookProfile::Spirv>;
    using ChannelStepParams = shaders::ContinuumSphere::ChannelStepCS::Params<shaders::CookProfile::Spirv>;
    using GmresStartFinishParams = shaders::ContinuumSphere::GmresStartFinishCS::Params<shaders::CookProfile::Spirv>;
    using GmresSumParams = shaders::ContinuumSphere::GmresSumCS::Params<shaders::CookProfile::Spirv>;
    using GalFirstSweepParams = shaders::ContinuumSphere::GalFirstSweepCS::Params<shaders::CookProfile::Spirv>;
    using GalBottomParams = shaders::ContinuumSphere::GalBottomCS::Params<shaders::CookProfile::Spirv>;
    using GalSweepParams = shaders::ContinuumSphere::GalSweepCS::Params<shaders::CookProfile::Spirv>;
    using GalProbeSetParams = shaders::ContinuumSphere::GalProbeSetCS::Params<shaders::CookProfile::Spirv>;
    using GalProbeScatterParams = shaders::ContinuumSphere::GalProbeScatterCS::Params<shaders::CookProfile::Spirv>;
    using ArcBudgetFinishParams = shaders::ContinuumSphere::ArcBudgetFinishCS::Params<shaders::CookProfile::Spirv>;
    using ForearcSinkFinishParams = shaders::ContinuumSphere::ForearcSinkFinishCS::Params<shaders::CookProfile::Spirv>;
    using DenudeSinkFinishParams = shaders::ContinuumSphere::DenudeSinkFinishCS::Params<shaders::CookProfile::Spirv>;

    constexpr uint64_t k_TimeoutNs = 30'000'000'000ull;
    constexpr int32_t k_FrameSlots = 2;
    constexpr int32_t k_ReduceThreads = 256;
    constexpr uint32_t k_EdgeSignMask = 0x80000000u;
    // The shader's k_SmallEps: the floor on an edge's centre distance in the Laplacian weights (CellNbrW)
    constexpr float k_MeshSmallEps = 1e-9f;

    // Sparse 8x8 tiled Marker-in-Cell constants (must match Sphere/Markers/Common.slang)
    constexpr int32_t k_MarkerTileShift = 6;
    // A craton starts as several terranes of about this width (continuum README, "Passive Markers, Terranes,
    // and Desert Clock")
    constexpr double k_TerraneWidthKm = 1600.0;
    // Terranes that are born during the run have this id or a higher one (Markers/Common.slang has the same number)
    constexpr uint32_t k_FirstEventTerrane = 8192u;
    constexpr int32_t k_MarkerTileCells = 64;
    constexpr int32_t k_MarkerTileCapacity = 512;
    constexpr int32_t k_MarkerRecordBytes = 48;
    constexpr int32_t k_MarkerFamilyCount = 10;
    constexpr int32_t k_MarkerAllocHeaderInts = 4;

    constexpr uint32_t k_SheetWidth = 2304u;
    constexpr uint32_t k_SheetHeight = 768u;

    // Units: km, My, km/My, 1/My. RunOptions::World has the radius, gravity and densities of the planet. This radius is
    // only the reference for values that were fitted on Earth.
    constexpr double k_EarthRadiusKm = 6371.0;
    constexpr double k_EffectiveBasalDragPaSPerM = 5.0e15;
    constexpr double k_SecondsPerMy = 3.15576e13;

    constexpr double k_T0Km = 36.0;
    constexpr double k_EpsKm = 0.5;
    // Stretching factor at which the whole crust is brittle (3 to 5; Perez-Gussinye and Reston 2001).
    constexpr double k_RuptureStretchFactor = 4.0;

    // noise_earth seeding (shape inputs; the README explains them). Frequencies are per unit sphere radius.
    // how often the widths of the weak belts change along them
    constexpr double k_NoiseBeltFreq = 4.0;
    // noise cells of the belt gaps in the width of a craton
    constexpr double k_BeltGapsPerCraton = 3.0;
    // share of the noise range over which a belt goes from soft to welded
    constexpr double k_BeltGapRamp = 0.1;
    constexpr double k_NoiseCoastRampKm = 160.0;
    constexpr double k_NoiseGain = 0.5;
    constexpr double k_NoiseLacunarity = 2.07;
    constexpr double k_NoiseWarpFreq = 2.2;
    constexpr double k_NoiseWarpAmp = 0.48;
    constexpr int32_t k_NoiseWarpOctaves = 3;
    constexpr double k_NoiseMacroFreq = 1.7;
    constexpr int32_t k_NoiseMacroOctaves = 4;
    constexpr double k_NoiseDetailFreq = 4.5;
    constexpr int32_t k_NoiseDetailOctaves = 3;
    constexpr double k_NoiseMacroWeight = 0.72;
    constexpr double k_MinArgand = 0.2;
    constexpr double k_LithosphereKm = 100.0;
    // dislocation creep
    constexpr double k_RheologyN = 3.0;
    constexpr double k_ArgandU0 = 50.0;
    constexpr double k_LminKm = 28.867513459481287;
    constexpr double k_EdotYPerMy = 0.04;
    // M1 margin law: advected strain-weakening damage with lithospheric thermal healing memory.
    // tau_heal = 62.8 My from McKenzie (1978, EPSL 40): a^2 / (pi^2 * kappa) for a = 125 km, kappa = 8e-7 m^2/s.
    // 30x weakening over D in [D_w, 3 D_w] (fault-scale values: Huismans & Beaumont 2003, 2011; Brune et al. 2014).
    // k_DamageSoftScale is the default D_w (--rift-onset), a tuning parameter: README, "Thin-Viscous-Sheet
    // Rheology and Basal Drag".
    constexpr double k_DamageHealTauMy = 62.8;
    constexpr double k_DamageSoftScale = 0.15;
    constexpr double k_DamageMaxSoftFactor = 30.0;
    // of rock, the value behind k_DamageHealTauMy
    constexpr double k_ThermalDiffusivityM2PerS = 8e-7;
    constexpr double k_AFloor = 1e-6 / 0.06;
    constexpr double k_TauEMy = 0.45 / std::numbers::ln2;
    // Smoothing of the strain rate that softens rock (power law), wide enough for two cells at order 8
    constexpr double k_StrainBlurKm = 70.0;
    constexpr double k_ThincBeta = 1.5;
    constexpr double k_ThincSeaKm = 28.0;
    constexpr double k_ChannelHMaxKm = 15.0;
    constexpr double k_ChannelMuPaS = 1e19;
    constexpr double k_ChannelOnsetKm = 35.0;
    constexpr double k_ChannelRecvLoKm = 28.0;
    constexpr double k_ChannelRecvHiKm = 30.0;
    // Rock of the crust: granite 2700, basalt and gabbro 3000 kg/m^3, so average crust (2800) is one third basaltic.
    constexpr double k_MeanMaficShare = 1.0 / 3.0;
    constexpr double k_BasaltOverGraniteKgPerM3 = 300.0;
    constexpr double k_ProvinceBlendKm = 150.0;
    // Radioactive heat: granite about 1.25, basalt 0.2 microwatt/m^3. A third of the heat flow of the planet comes from below the crust.
    constexpr double k_GraniteOverBasaltHeatWPerM3 = 1.05e-6;
    constexpr double k_HeatShareFromBelow = 1.0 / 3.0;
    // Basalt (3000 kg/m^3) turns into eclogite (3500) at this pressure, about 51 km deep on Earth.
    constexpr double k_EclogitePressurePa = 1.4e9;
    constexpr double k_EclogiteOverBasaltKgPerM3 = 500.0;
    constexpr double k_RootFallMy = 10.0;
    constexpr double k_MantleExpansionPerK = 3.0e-5;
    constexpr double k_MantleOverSeaFloorK = 1300.0;
    // Ringwoodite breaks down here, and the lower mantle below it is far stiffer.
    constexpr double k_UpperMantleBottomPa = 23.4e9;
    // How fast land wears (continuum README, "Surface Processes, Denudation, and Sea Level"), read from our
    // own erosion with the linear river law and K 1.4e-5, on land worn for 14 to 22 My: rock per My for each
    // unit of height step to the neighbours, on cells of k_WearCellKm. Larger cells hide more of the relief.
    constexpr double k_WearPerMy = 0.85;
    constexpr double k_WearCellKm = 25.0;
    constexpr double k_WearCellPower = -0.5;
    // River wear: rock worn per My and per km of local relief in quiet river basins on Earth (Ahnert 1970; from
    // memory), and the steepness at which a river cuts 1 km per My (the river law of our erosion, power 2).
    constexpr double k_WearPerReliefMy = 0.15;
    constexpr double k_RiverSteepnessKm = 0.25;
    // Valley of a river that drains k_ValleyAreaKm2; the width goes with the root of the area. A guess.
    constexpr double k_ValleyWidthKm = 1.0;
    constexpr double k_ValleyAreaKm2 = 1.0e5;
    // A cell hides its own low and high places, and its markers say how much of it is low. To a river, the way to a
    // cell is up to this share steeper or flatter than its mean height says. Without it, valleys on an even slope run
    // straight along the grid.
    constexpr double k_RiverWander = 0.6;
    // Rock breaks above 10 km and flows below 20 km on Earth, where it gets warmer with depth at the heat flow of the second number. The marker cold_strain uses the middle.
    constexpr double k_ColdRockKm = 15.0;
    constexpr double k_ColdRockHeatFlowWPerM2 = 0.09;
    // Wear of the land (continuum README, "Surface Processes, Denudation, and Sea Level"): where the worn
    // rock goes. The parts must make 1, or worn rock leaves the crust without a place to go.
    constexpr double k_DenudeMarginShare = 0.5;
    constexpr double k_DenudeTrenchShare = 0.3;
    constexpr double k_DenudeBasinShare = 0.2;
    // Mud spreads this far over the sea floor from a mouth (one standard deviation): large fans are 1000 km and more across
    constexpr double k_MudFanKm = 300.0;
    // A sea floor with less than this share of the planet, and land all round it, is a closed sea
    constexpr double k_ClosedSeaShare = 0.005;
    // Mean friction of a plate that sinks with sediment on it: 7 to 15 MPa (Lamb 2006)
    constexpr double k_TrenchFrictionPa = 15.0e6;
    static_assert(k_DenudeMarginShare + k_DenudeTrenchShare + k_DenudeBasinShare == 1.0);
    // Deposits on the margin stop this far below the sea, and the wear stops this far above it (against speckled coasts)
    constexpr double k_DenudeShelfKm = 0.15;
    constexpr double k_DenudeFloorKm = 0.2;
    // The share of the planet under the sea where the wear laws were measured: Earth.
    constexpr double k_RainSeaShare = 0.71;
    // Waves (continuum README, "Waves"). Hard rock cliffs go back 29 mm a year today (Premaillon et al. 2018); over millions of years, less.
    constexpr double k_WaveRetreatKmPerMy = 10.0;
    constexpr double k_WaveBaseKm = k_DenudeShelfKm;
    // The sea is open where it is deeper than this. Shallower, the ground takes the strength of the waves.
    constexpr double k_WaveDeepKm = 0.2;
    constexpr double k_WaveShelterKm = 40.0;
    // A closed basin fills up to this share of its depth
    // A basin can fill half of the depth that it has left in this time
    constexpr double k_BasinHalfFillMy = 5.0;
    // Time between two updates of the sea level, the lakes, the bending of the plate and the rifts
    // The crust moves under the basin map between two updates: at 1 My the fill made knobs on the wrong cells
    constexpr double k_SurfaceUpdateMy = 0.2;
    // As much crust comes back at the arcs as sinks at the forearcs
    constexpr double k_ArcReturnRatio = 1.0;
    // Mantle heat under a continent approaches its limit with this time constant
    constexpr double k_MantleHeatTauMy = 80.0;
    // Crust at or below this thickness counts as ocean basin (Ocean.slang's margin).
    constexpr double k_SeaBasinThickKm = 20.0;
    // Depressions shallower than this are not recorded (km); it hides flat-cell noise in the capture-time solve
    constexpr double k_DepressionMinDepthKm = 0.02;
    // Basin fill target of a cell outside every depression (km): far below any surface, so it gives no room
    constexpr float k_NoBasinTargetKm = -1.0e9f;
    // Physical distances for km-based subduction rules in Ocean.slang (min 1 cell)
    constexpr double k_ForearcWidthKm = 60.0;
    constexpr double k_OceanFloorKm = -4.0;
    // The sea floor sinks with the root of its age (Parsons and Sclater 1977). ArcDepositCS has the same law
    constexpr double k_RidgeElevationKm = -2.5;
    constexpr double k_SeaFloorSinkKmPerRootMy = 0.35;
    constexpr double k_InitialSeaFloorAgeMy = 60.0;
    constexpr double k_FlexureYoungsModulusPa = 7.0e10;
    constexpr double k_FlexurePoisson = 0.25;
    constexpr double k_DriveSpeedKmPerMy = 50.0;
    constexpr double k_CourantNumber = 0.35;

    // Mantle sources (continuum/README.md, "Initial Continents, Trait Field, and Mantle Drive"). The GPU
    // record is k_MantleSourceStride float4s. Arcs are sampled at most k_MantleArcSpacingPerRadius source
    // radii apart, so that the line reads as continuous.
    constexpr uint32_t k_MantleSourceStride = 8u;
    // As in Mantle.slang, which lists the sources in groupshared memory
    constexpr size_t k_MaxMantleSources = 8192u;
    // Room for the sample points of the sources that are awake at once, per source. An arc of a rift has up to about 100.
    constexpr int64_t k_MantleSamplesPerSource = 256;
    constexpr double k_MantleArcSpacingPerRadius = 0.5;
    constexpr int32_t k_MantleProfileSamples = 4096;
    constexpr double k_YearsPerMy = 1.0e6;
    constexpr int32_t k_HeatRiftReserve = 96;
    constexpr double k_HeatRiftLifeMy = 160.0;

    // Ramp of a mantle source that switches on or off without a fade
    constexpr double k_SourceSwitchRampMy = 1.0;
    // Flood basalt traps (Deccan / Siberian Traps / Columbia River scale, incl. mafic underplate)
    constexpr double k_LipTrapRadiusKm = 430.0;
    constexpr double k_LipTrapThickKm = 6.2;
    constexpr double k_LipTrapDurationMy = 1.5;
    constexpr double k_LipTrapRampMy = 0.5;
    constexpr double k_LipTrapTrait = 0.85;
    // Hotspots: Hawaii supplies about 0.2 km^3/yr today (Robinson and Eakins 2006); global intraplate flux ~1.1 km^3/yr (Clift & Vannucchi 2009)
    constexpr int32_t k_HotspotCount = 7;
    constexpr double k_HotspotRadiusKm = 95.0;
    constexpr double k_HotspotKm3PerYr = 0.07;
    constexpr double k_HotspotPulseMinMy = 22.0;
    constexpr double k_HotspotPulseSpreadMy = 10.0;
    // Mean of the pulses over time, times the area of an island against a round pile of the same radius (Mantle.slang)
    constexpr double k_HotspotPulseMean = 1.158 * 0.80;
    // Volcanoes in groups (continuum README, "Volcanoes"; HISTORY, C-ARC-01). Distances and spreads fit the volcanoes of
    // the Aleutians and north-east Japan.
    constexpr double k_VolcanoSizeSpread = 0.6;
    constexpr double k_ArcVolcanoApartKm = 40.0;
    constexpr double k_ArcVolcanoBehindKm = 20.0;
    constexpr double k_ArcVolcanoReachKm = 130.0;
    constexpr double k_ArcVolcanoRadiusKm = 11.0;
    // A volcano keeps its place as long as the arc is there, as in north-east Japan. It ends this long after the arc left it.
    constexpr double k_ArcVolcanoRestMy = 3.0;
    constexpr double k_ArcVolcanoMostBehindKm = 60.0;
    // share of the lava that the volcanoes get; the rest is a sheet behind a sharp front
    constexpr double k_ArcVolcanoShare = 0.85;
    constexpr double k_ArcFrontBeforePeakKm = 15.0;
    constexpr double k_ArcFrontFadeKm = 14.0;
    constexpr double k_ArcTailKm = 50.0;
    constexpr double k_LeastArcKmPerMy = 0.03;
    // Common.slang, ArcGrowthKmPerMy
    constexpr double k_ArcCapKmPerMy = 0.35;
    // Arcs rest and flare up (--arc-pauses). Distance along the coast between changes of the sign of the waves, a guess
    constexpr double k_ArcPauseKm = 2000.0;
    // A third of an arc flares up and the rest sleeps, as at the arcs of the Americas. The waves stand over this many standard
    // deviations there, and the change is twice the edge wide.
    constexpr double k_ArcFlareOver = 0.43;
    constexpr double k_ArcPauseEdge = 0.5;
    // A plume makes a new volcano when the crust has carried the last one this far, at hotspot frequency 1. In nature the
    // distance goes with the stiffness of the plate (ten Brink 1991), and is smaller; closer than this, order 8 makes walls.
    constexpr double k_HotspotApartKm = 140.0;
    constexpr double k_HotspotApartSpread = 0.4;
    // The lava of a volcano falls off with its distance from the plume.
    constexpr double k_HotspotFeedKm = 60.0;
    constexpr double k_HotspotRowKm = 25.0;
    // from the vent to the foot of a mean shield volcano, on the sea floor
    constexpr double k_HotspotShieldFootKm = 120.0;
    // A mean volcano gets this share of the height that its rock can carry. Small ones stay under water.
    constexpr double k_HotspotMeanHeight = 1.0;
    constexpr double k_HotspotLeastHeight = 0.3;
    constexpr double k_HotspotMostHeight = 1.15;
    // A cone ends at this many radii. Its radius is at least this many cells. In the open sea a stiff pile in one cell
    // breaks the velocity solve, so hotspots need a full cell.
    constexpr double k_ConeFoot = 3.0;
    constexpr double k_LeastArcConeCells = 0.45;
    constexpr double k_LeastHotspotConeCells = 1.0;
    // Load that a pile of lava can stand; at 1.5 times this load it grows no more.
    constexpr double k_LavaStrengthPa = 1.1e8;

    // SphereMeshData::CornerCells and CellCorners (Corner.slang)
    constexpr uint32_t k_NoCell = 0xFFFFFFFFu;
    constexpr uint32_t k_CornerSlotShift = 30u;
    constexpr uint32_t k_CornerIndexMask = 0x3FFFFFFFu;

    // Multigrid-preconditioned GMRES (continuum/README.md, "Velocity Solver"). The numbers are numerical,
    // tested in scripts/continuum/mg_sphere_proto.py: the coarsest sweep count does not change the iteration
    // count (4 to 60). The coarsest level is order 1 (48 cells), solved directly by GalDirectCS
    constexpr uint32_t k_MgCoarsestOrder = 1u;
    constexpr int32_t k_GalDirectCells = 48;
    constexpr uint32_t k_MgPreSweeps = 2u;
    constexpr uint32_t k_MgPostSweeps = 2u;
    // Block Jacobi damping on the Galerkin levels: 0.85 diverges on noise_earth seed 6 at order 6; 0.5 and 0.7 converge
    // alike (continuum HISTORY.md, C-MG-03)
    // Strengths of the two smoother sweeps of a pair (a two-step Chebyshev smoother). The l1 smoother keeps every error
    // factor in 0 to 1. The pair damps the part from about 0.3 to 1, which the coarse grid cannot see.
    constexpr std::array<float, 2> k_GalSweepOmegas{ 1.1f, 2.4f };
    constexpr uint32_t k_GalMaxColours = 64u;
    constexpr int32_t k_GalDirectThreads = 256;
    constexpr int32_t k_GalBottomThreads = 1024;
    // Lanes per row in GalResidualCS (the shader's k_GalRowLanes): its dispatch is cells x this
    constexpr int32_t k_GalRowLanes = 8;
    constexpr float k_SolveTolerance = 1e-3f;
    // Directions before a restart (the shader's k_GmresSize). One step is one V-cycle.
    constexpr int32_t k_GmresSize = 16;
    // A safety stop, in steps
    constexpr int32_t k_GmresMaxSteps = 400;
    constexpr int32_t k_GmresSumVectors = 5;
    constexpr int32_t k_GmresScalarCount = 384;
    // The part of GmresScalars that the host reads (the shader's slots)
    constexpr int32_t k_GmresStateCount = 16;
    constexpr size_t k_GmresSlotStep = 0u;
    constexpr size_t k_GmresSlotDone = 1u;
    constexpr size_t k_GmresSlotEstimate = 2u;
    constexpr size_t k_GmresSlotResidualSq = 3u;
    constexpr size_t k_GmresSlotForceSq = 4u;
    constexpr size_t k_GmresSlotRounding = 7u;
    constexpr size_t k_GmresSlotPower = 8u;
    constexpr uint32_t k_GmresSlotFirst = 16u;
    constexpr uint32_t k_GmresSlotSecond = 36u;
    // --dump-groups: GMRES steps dumped at step 0, after the init dump
    constexpr int32_t k_DumpGroupIters = 3;
    // --dump-groups: the V-cycle level whose steps get debug copies (the first divergence, 2026-12-07)
    constexpr int32_t k_DebugCopyLevel = 2;
    constexpr std::array<float, 4> k_MgProlongWeights{ 9.0f / 16.0f, 3.0f / 16.0f, 3.0f / 16.0f, 1.0f / 16.0f };

    // Graph resource keys
    constexpr loom::ResourceKey<loom::Buffer> ParamsKey{ "Sphere.Params" };
    constexpr loom::ResourceKey<loom::Buffer> CellPosKey{ "Sphere.CellPos" };
    constexpr loom::ResourceKey<loom::Buffer> CellEdgesKey{ "Sphere.CellEdges" };
    constexpr loom::ResourceKey<loom::Buffer> EdgeCellsKey{ "Sphere.EdgeCells" };
    constexpr loom::ResourceKey<loom::Buffer> EdgeNormalLenKey{ "Sphere.EdgeNormalLen" };
    constexpr loom::ResourceKey<loom::Buffer> EdgeMidDistKey{ "Sphere.EdgeMidDist" };
    constexpr loom::ResourceKey<loom::Buffer> CellNbrsKey{ "Sphere.CellNbrs" };
    constexpr loom::ResourceKey<loom::Buffer> CellNbrWKey{ "Sphere.CellNbrW" };
    constexpr loom::ResourceKey<loom::Buffer> CellLandKey{ "Sphere.CellLand" };

    constexpr loom::ResourceKey<loom::Buffer> ThicknessKey{ "Sphere.Thickness" };
    constexpr loom::ResourceKey<loom::Buffer> VolcKey{ "Sphere.Volc" };
    constexpr loom::ResourceKey<loom::Buffer> TraitKey{ "Sphere.Trait" };
    constexpr loom::ResourceKey<loom::Buffer> DamageKey{ "Sphere.Damage" };
    constexpr loom::ResourceKey<loom::Buffer> CrustHeatKey{ "Sphere.CrustHeat" };
    constexpr loom::ResourceKey<loom::Buffer> MaficKey{ "Sphere.Mafic" };
    constexpr loom::ResourceKey<loom::Buffer> LipKey{ "Sphere.Lip" };
    constexpr loom::ResourceKey<loom::Buffer> BasinFillKey{ "Sphere.BasinFill" };
    constexpr loom::ResourceKey<loom::Buffer> LipDepositKey{ "Sphere.LipDeposit" };
    constexpr loom::ResourceKey<loom::Buffer> SeaStateKey{ "Sphere.SeaState" };
    constexpr loom::ResourceKey<loom::Buffer> BasinTargetKey{ "Sphere.BasinTarget" };
    constexpr loom::ResourceKey<loom::Buffer> RiverWearKey{ "Sphere.RiverWear" };
    constexpr loom::ResourceKey<loom::Buffer> VolcanoLavaKey{ "Sphere.VolcanoLava" };
    constexpr loom::ResourceKey<loom::Buffer> PlateTurnKey{ "Sphere.PlateTurn" };
    constexpr loom::ResourceKey<loom::Buffer> WaveWearKey{ "Sphere.WaveWear" };
    constexpr loom::ResourceKey<loom::Buffer> MudShareKey{ "Sphere.MudShare" };
    constexpr loom::ResourceKey<loom::Buffer> SeaMudSourceKey{ "Sphere.SeaMudSource" };
    constexpr loom::ResourceKey<loom::Buffer> SeaMudKey{ "Sphere.SeaMud" };
    constexpr loom::ResourceKey<loom::Buffer> RainKey{ "Sphere.Rain" };
    constexpr loom::ResourceKey<loom::Buffer> TerraneSeedKey{ "Sphere.TerraneSeed" };
    constexpr loom::ResourceKey<loom::Buffer> ConnectedOceanKey{ "Sphere.ConnectedOcean" };
    constexpr loom::ResourceKey<loom::Buffer> EdotKey{ "Sphere.Edot" };
    constexpr loom::ResourceKey<loom::Buffer> OceanStateKey{ "Sphere.OceanState" };
    constexpr loom::ResourceKey<loom::Buffer> SlabKey{ "Sphere.Slab" };
    constexpr loom::ResourceKey<loom::Buffer> OceanElevKey{ "Sphere.OceanElev" };
    constexpr loom::ResourceKey<loom::Buffer> FlexureOffsetKey{ "Sphere.FlexureOffset" };
    constexpr loom::ResourceKey<loom::Buffer> DynamicTopoKey{ "Sphere.DynamicTopo" };
    constexpr loom::ResourceKey<loom::Buffer> HotspotDepositKey{ "Sphere.HotspotDeposit" };
    constexpr loom::ResourceKey<loom::Buffer> WearStepKey{ "Sphere.WearStep" };
    constexpr loom::ResourceKey<loom::Buffer> DriveAKey{ "Sphere.DriveA" };
    constexpr loom::ResourceKey<loom::Buffer> DriveBKey{ "Sphere.DriveB" };
    constexpr loom::ResourceKey<loom::Buffer> DriveKey{ "Sphere.Drive" };
    constexpr loom::ResourceKey<loom::Buffer> FloorFlowKey{ "Sphere.FloorFlow" };
    constexpr loom::ResourceKey<loom::Buffer> MantleSourcesKey{ "Sphere.MantleSources" };
    constexpr loom::ResourceKey<loom::Buffer> MantleAwakeKey{ "Sphere.MantleAwake" };
    constexpr loom::ResourceKey<loom::Buffer> MantleSamplesKey{ "Sphere.MantleSamples" };
    constexpr loom::ResourceKey<loom::Buffer> VelKey{ "Sphere.Vel" };

    constexpr loom::ResourceKey<loom::Buffer> CellCoeffKey{ "Sphere.CellCoeff" };
    constexpr loom::ResourceKey<loom::Buffer> CellForceKey{ "Sphere.CellForce" };
    constexpr loom::ResourceKey<loom::Buffer> CellGradKey{ "Sphere.CellGrad" };
    constexpr loom::ResourceKey<loom::Buffer> GalColourKey{ "Sphere.GalColour" };
    constexpr loom::ResourceKey<loom::Buffer> GalProbeXKey{ "Sphere.GalProbeX" };
    constexpr loom::ResourceKey<loom::Buffer> GalProbeYKey{ "Sphere.GalProbeY" };
    constexpr loom::ResourceKey<loom::Buffer> CornerForceKey{ "Sphere.CornerForce" };
    constexpr loom::ResourceKey<loom::Buffer> CornerCellsKey{ "Sphere.CornerCells" };
    constexpr loom::ResourceKey<loom::Buffer> CellCornersKey{ "Sphere.CellCorners" };
    constexpr loom::ResourceKey<loom::Buffer> CornerPowerKey{ "Sphere.CornerPower" };
    // ping-pong: members "Sphere.Smooth.0" and ".1"
    constexpr loom::ResourceKey<loom::Buffer> SmoothKey{ "Sphere.Smooth" };
    constexpr loom::ResourceKey<loom::Buffer> AdvectGradKey{ "Sphere.AdvectGrad" };
    constexpr loom::ResourceKey<loom::Buffer> AdvectRangeKey{ "Sphere.AdvectRange" };
    constexpr loom::ResourceKey<loom::Buffer> EdgeFluxKey{ "Sphere.EdgeFlux" };
    constexpr loom::ResourceKey<loom::Buffer> ChannelMovedKey{ "Sphere.ChannelMoved" };
    constexpr loom::ResourceKey<loom::Buffer> ScaleKey{ "Sphere.Scale" };
    constexpr loom::ResourceKey<loom::Buffer> ThicknessStage1Key{ "Sphere.ThicknessStage1" };
    constexpr loom::ResourceKey<loom::Buffer> VolcStage1Key{ "Sphere.VolcStage1" };
    constexpr loom::ResourceKey<loom::Buffer> TraitStage1Key{ "Sphere.TraitStage1" };
    constexpr loom::ResourceKey<loom::Buffer> DamageStage1Key{ "Sphere.DamageStage1" };
    constexpr loom::ResourceKey<loom::Buffer> CrustHeatStage1Key{ "Sphere.CrustHeatStage1" };
    constexpr loom::ResourceKey<loom::Buffer> MaficStage1Key{ "Sphere.MaficStage1" };
    constexpr loom::ResourceKey<loom::Buffer> LipStage1Key{ "Sphere.LipStage1" };
    constexpr loom::ResourceKey<loom::Buffer> BasinFillStage1Key{ "Sphere.BasinFillStage1" };
    constexpr loom::ResourceKey<loom::Buffer> ThicknessScratchKey{ "Sphere.ThicknessScratch" };
    constexpr loom::ResourceKey<loom::Buffer> VolcScratchKey{ "Sphere.VolcScratch" };
    constexpr loom::ResourceKey<loom::Buffer> TraitScratchKey{ "Sphere.TraitScratch" };
    constexpr loom::ResourceKey<loom::Buffer> DamageScratchKey{ "Sphere.DamageScratch" };
    constexpr loom::ResourceKey<loom::Buffer> CrustHeatScratchKey{ "Sphere.CrustHeatScratch" };
    constexpr loom::ResourceKey<loom::Buffer> MaficScratchKey{ "Sphere.MaficScratch" };
    constexpr loom::ResourceKey<loom::Buffer> LipScratchKey{ "Sphere.LipScratch" };
    constexpr loom::ResourceKey<loom::Buffer> BasinFillScratchKey{ "Sphere.BasinFillScratch" };
    constexpr loom::ResourceKey<loom::Buffer> OceanStateScratchKey{ "Sphere.OceanStateScratch" };
    constexpr loom::ResourceKey<loom::Buffer> SlabNextKey{ "Sphere.SlabNext" };
    constexpr loom::ResourceKey<loom::Buffer> SeaMudNextKey{ "Sphere.SeaMudNext" };
    // the forearc dilation's two outputs; OceanStateScratch keeps OceanStepCS's undilated margin flag
    constexpr loom::ResourceKey<loom::Buffer> OceanStateDilateAKey{ "Sphere.OceanStateDilateA" };
    constexpr loom::ResourceKey<loom::Buffer> OceanStateDilateBKey{ "Sphere.OceanStateDilateB" };
    constexpr loom::ResourceKey<loom::Buffer> ArcAKey{ "Sphere.ArcA" };
    constexpr loom::ResourceKey<loom::Buffer> ArcBKey{ "Sphere.ArcB" };
    constexpr loom::ResourceKey<loom::Buffer> ArcPartialKey{ "Sphere.ArcPartial" };
    constexpr loom::ResourceKey<loom::Buffer> ArcBudgetKey{ "Sphere.ArcBudget" };
    // ping-pong: members "Sphere.FlexState.0" and ".1"
    constexpr loom::ResourceKey<loom::Buffer> FlexStateKey{ "Sphere.FlexState" };
    constexpr loom::ResourceKey<loom::Buffer> FlexBaseKey{ "Sphere.FlexBase" };

    constexpr loom::ResourceKey<loom::Buffer> MarkerPoolKey{ "Sphere.MarkerPool" };
    constexpr loom::ResourceKey<loom::Buffer> MarkerPageTableKey{ "Sphere.MarkerPageTable" };
    constexpr loom::ResourceKey<loom::Buffer> MarkerTileCountKey{ "Sphere.MarkerTileCount" };
    constexpr loom::ResourceKey<loom::Buffer> MarkerAllocatorKey{ "Sphere.MarkerAllocator" };
    constexpr loom::ResourceKey<loom::Buffer> MarkerMigrateBufKey{ "Sphere.MarkerMigrateBuf" };
    constexpr loom::ResourceKey<loom::Buffer> MarkerMigrateCellKey{ "Sphere.MarkerMigrateCell" };
    constexpr loom::ResourceKey<loom::Buffer> MarkerTileNeedKey{ "Sphere.MarkerTileNeed" };
    constexpr loom::ResourceKey<loom::Buffer> MarkerTraitRawKey{ "Sphere.MarkerTraitRaw" };
    constexpr loom::ResourceKey<loom::Buffer> RockFamilyKey{ "Sphere.RockFamily" };
    constexpr loom::ResourceKey<loom::Buffer> FoldFieldKey{ "Sphere.FoldField" };
    constexpr loom::ResourceKey<loom::Buffer> MarkerHistoryKey{ "Sphere.MarkerHistory" };
    constexpr loom::ResourceKey<loom::Buffer> VolcHistoryKey{ "Sphere.VolcHistory" };
    constexpr loom::ResourceKey<loom::Buffer> TectHistoryKey{ "Sphere.TectHistory" };
    constexpr loom::ResourceKey<loom::Buffer> RockTimesKey{ "Sphere.RockTimes" };

    constexpr loom::ResourceKey<loom::Image> SheetImageKey{ "Sphere.SheetImage" };

    constexpr loom::ResourceKey<loom::Buffer> GmresScalarsKey{ "Sphere.GmresScalars" };
    constexpr loom::ResourceKey<loom::Buffer> GmresVKey{ "Sphere.GmresV" };
    constexpr loom::ResourceKey<loom::Buffer> GmresZKey{ "Sphere.GmresZ" };
    constexpr loom::ResourceKey<loom::Buffer> GmresWKey{ "Sphere.GmresW" };
    constexpr loom::ResourceKey<loom::Buffer> GmresStep3Key{ "Sphere.GmresStep3" };
    constexpr loom::ResourceKey<loom::Buffer> GmresPartialsKey{ "Sphere.GmresPartials" };

    constexpr loom::SequenceKey MainSequence{ "Sphere.Main" };
    constexpr loom::PassGroupKey PrepGroup{ "Sphere.Group.Prep" };
    constexpr loom::PassGroupKey VelAndEdotGroup{ "Sphere.Group.VelAndEdot" };
    constexpr loom::PassGroupKey TransportGroup{ "Sphere.Group.Transport" };
    constexpr loom::PassGroupKey MarkerInitGroup{ "Sphere.Group.MarkerInit" };
    constexpr loom::PassGroupKey MarkerStepGroup{ "Sphere.Group.MarkerStep" };
    constexpr loom::PassGroupKey FlexureGroup{ "Sphere.Group.Flexure" };
    constexpr loom::PassGroupKey RenderSheetGroup{ "Sphere.Group.RenderSheet" };
    constexpr loom::PassGroupKey MgSetupGroup{ "Sphere.Group.MgSetup" };
    constexpr loom::PassGroupKey GmresStartGroup{ "Sphere.Group.GmresStart" };
    constexpr loom::PassGroupKey GmresStepGroup{ "Sphere.Group.GmresStep" };
    constexpr loom::PassGroupKey GmresEndGroup{ "Sphere.Group.GmresEnd" };

    // Static pass keys (level- and index-variant passes use loom::PassKey::FromName at graph build time).
    constexpr loom::PassKey MantleAwakePassKey{ "Sphere.MantleListAwake" };
    constexpr loom::PassKey MantleDrivePassKey{ "Sphere.MantleDrive" };
    constexpr loom::PassKey PrepCellsPassKey{ "Sphere.PrepCells" };
    constexpr loom::PassKey PrepCellLandPassKey{ "Sphere.PrepCellLand" };
    constexpr loom::PassKey PrepForcePassKey{ "Sphere.PrepForce" };

    constexpr loom::PassKey MgSetupProbePassKey{ "Sphere.MgSetupProbe" };
    constexpr loom::PassKey MgSetupAssembleL0PassKey{ "Sphere.MgSetupAssembleL0" };
    constexpr loom::PassKey MgSetupInvertPassKey{ "Sphere.MgSetupInvert" };

    constexpr loom::PassKey PostSolveStrainPassKey{ "Sphere.PostSolveStrain" };
    constexpr loom::PassKey SmoothEdotPassKey{ "Sphere.SmoothEdot" };
    constexpr loom::PassKey UpdateEdotPassKey{ "Sphere.UpdateEdot" };

    constexpr loom::PassKey AdvectGradS1PassKey{ "Sphere.AdvectGrad_S1" };
    constexpr loom::PassKey AdvectFluxS1PassKey{ "Sphere.AdvectFlux_S1" };
    constexpr loom::PassKey AdvectPosS1PassKey{ "Sphere.AdvectPos_S1" };
    constexpr loom::PassKey AdvectApplyS1PassKey{ "Sphere.AdvectApply_S1" };
    constexpr loom::PassKey AdvectGradS2PassKey{ "Sphere.AdvectGrad_S2" };
    constexpr loom::PassKey AdvectFluxS2PassKey{ "Sphere.AdvectFlux_S2" };
    constexpr loom::PassKey AdvectPosS2PassKey{ "Sphere.AdvectPos_S2" };
    constexpr loom::PassKey AdvectApplyS2PassKey{ "Sphere.AdvectApply_S2" };
    constexpr loom::PassKey ChannelPassKey{ "Sphere.Channel" };
    constexpr loom::PassKey CopyStatePassKey{ "Sphere.CopyState" };
    constexpr loom::PassKey MantleDepositPassKey{ "Sphere.MantleDeposit" };
    constexpr loom::PassKey OceanStepPassKey{ "Sphere.OceanStep" };
    constexpr loom::PassKey SlabStepPassKey{ "Sphere.SlabStep" };
    constexpr loom::PassKey SlabCommitPassKey{ "Sphere.SlabCommit" };
    constexpr loom::PassKey SeaMudStepPassKey{ "Sphere.SeaMudStep" };
    constexpr loom::PassKey SeaMudCommitPassKey{ "Sphere.SeaMudCommit" };
    constexpr loom::PassKey ForearcDilatePassKey{ "Sphere.ForearcDilate" };
    constexpr loom::PassKey ArcDepositPassKey{ "Sphere.ArcDeposit" };
    constexpr loom::PassKey ArcBudgetFinishPassKey{ "Sphere.ArcBudgetFinish" };
    constexpr loom::PassKey ForearcSinkPassKey{ "Sphere.ForearcSink" };
    constexpr loom::PassKey ForearcSinkFinishPassKey{ "Sphere.ForearcSinkFinish" };
    constexpr loom::PassKey WearStepPassKey{ "Sphere.FindWear" };
    constexpr loom::PassKey DenudeSinkPassKey{ "Sphere.DenudeSink" };
    constexpr loom::PassKey DenudeSinkFinishPassKey{ "Sphere.DenudeSinkFinish" };
    constexpr loom::PassKey DenudeDepositPassKey{ "Sphere.DenudeDeposit" };

    constexpr loom::PassKey MarkerInitPoolPassKey{ "Sphere.MarkerInitPool" };
    constexpr loom::PassKey MarkerSeedTilesPassKey{ "Sphere.MarkerSeedTiles" };
    constexpr loom::PassKey MarkerInitSmoothTraitPassKey{ "Sphere.MarkerInitSmoothTrait" };
    constexpr loom::PassKey MarkerClearFramePassKey{ "Sphere.MarkerClearFrame" };
    constexpr loom::PassKey MarkerAdvectPassKey{ "Sphere.MarkerAdvect" };
    constexpr loom::PassKey MarkerAllocTilesPassKey{ "Sphere.MarkerAllocTiles" };
    constexpr loom::PassKey MarkerMigratePassKey{ "Sphere.MarkerMigrate" };
    constexpr loom::PassKey MarkerTileSortAndP2GPassKey{ "Sphere.MarkerTileSortAndP2G" };
    constexpr loom::PassKey MarkerSmoothTraitPassKey{ "Sphere.MarkerSmoothTrait" };
    constexpr loom::PassKey MarkerReleaseEmptyPassKey{ "Sphere.MarkerReleaseEmpty" };

    constexpr loom::PassKey FlexureInitPassKey{ "Sphere.FlexureInit" };
    constexpr loom::PassKey FlexureStepPassKey{ "Sphere.FlexureStep" };
    constexpr loom::PassKey FlexureCommitPassKey{ "Sphere.FlexureCommit" };

    constexpr loom::PassKey RenderSheetPassKey{ "Sphere.RenderSheet" };

    constexpr loom::ParamsKey<MantleAwakeParams> MantleAwakeParamsKey{ "Sphere.MantleAwakeParams" };
    constexpr loom::ParamsKey<MantleDrivePushParams> MantleDrivePushKey{ "Sphere.MantleDrivePush" };
    constexpr loom::ParamsKey<MantleDepositPushParams> MantleDepositPushKey{ "Sphere.MantleDepositPush" };
    constexpr loom::ParamsKey<MarkerTileSortPushParams> MarkerTileSortPushKey{ "Sphere.MarkerTileSortPush" };
    constexpr loom::ParamsKey<RenderSheetPushParams> RenderSheetPushKey{ "Sphere.RenderSheetPush" };
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_CONSTANTS_HPP
