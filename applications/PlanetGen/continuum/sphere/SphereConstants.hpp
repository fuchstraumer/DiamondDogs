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
    using ReduceFinishParams = shaders::ContinuumSphere::ReduceNormFinishCS::Params<shaders::CookProfile::Spirv>;
    using AdvectApplyPushParams = shaders::ContinuumSphere::AdvectApplyCS::Params<shaders::CookProfile::Spirv>;
    using MantleDrivePushParams = shaders::ContinuumSphere::MantleDriveCS::Params<shaders::CookProfile::Spirv>;
    using MantleDepositPushParams = shaders::ContinuumSphere::MantleDepositCS::Params<shaders::CookProfile::Spirv>;
    using MarkerTileSortPushParams = shaders::ContinuumSphere::MarkerTileSortAndP2GCS::Params<shaders::CookProfile::Spirv>;
    using RenderSheetPushParams = shaders::ContinuumSphere::RenderSheetCS::Params<shaders::CookProfile::Spirv>;
    using GalJacobiFineParams = shaders::ContinuumSphere::GalJacobiFineCS::Params<shaders::CookProfile::Spirv>;
    using GalSweepParams = shaders::ContinuumSphere::GalSweepCS::Params<shaders::CookProfile::Spirv>;
    using GalProbeSetParams = shaders::ContinuumSphere::GalProbeSetCS::Params<shaders::CookProfile::Spirv>;
    using GalProbeScatterParams = shaders::ContinuumSphere::GalProbeScatterCS::Params<shaders::CookProfile::Spirv>;
    using DotFinishParams = shaders::ContinuumSphere::DotFinishCS::Params<shaders::CookProfile::Spirv>;
    using BicgScalarsParams = shaders::ContinuumSphere::BicgScalarsCS::Params<shaders::CookProfile::Spirv>;
    using ArcBudgetFinishParams = shaders::ContinuumSphere::ArcBudgetFinishCS::Params<shaders::CookProfile::Spirv>;
    using ForearcSinkFinishParams = shaders::ContinuumSphere::ForearcSinkFinishCS::Params<shaders::CookProfile::Spirv>;
    using DenudeSinkFinishParams = shaders::ContinuumSphere::DenudeSinkFinishCS::Params<shaders::CookProfile::Spirv>;

    constexpr uint64_t k_TimeoutNs = 30'000'000'000ull;
    constexpr int32_t k_FrameSlots = 2;
    constexpr int32_t k_PtBatchSize = 32;
    constexpr int32_t k_ReduceThreads = 256;
    constexpr uint32_t k_EdgeSignMask = 0x80000000u;
    // The shader's k_SmallEps: the floor on an edge's centre distance in the Laplacian weights (CellNbrW)
    constexpr float k_MeshSmallEps = 1e-9f;

    // Sparse 8x8 tiled Marker-in-Cell constants (must match Sphere/Markers/Common.slang)
    constexpr int32_t k_MarkerTileShift = 6;
    constexpr int32_t k_MarkerTileCells = 64;
    constexpr int32_t k_MarkerTileCapacity = 512;
    constexpr int32_t k_MarkerRecordBytes = 32;
    constexpr int32_t k_MarkerFamilyCount = 10;
    constexpr int32_t k_MarkerAllocHeaderInts = 4;

    constexpr uint32_t k_SheetWidth = 2304u;
    constexpr uint32_t k_SheetHeight = 768u;

    // Physical constants (Earth baseline, units: km, My, km/My, 1/My)
    constexpr double k_PlanetRadiusKm = 6371.0;
    constexpr double k_GravityMPerS2 = 9.81;
    constexpr double k_RhoCrustKgPerM3 = 2800.0;
    constexpr double k_RhoMantleKgPerM3 = 3300.0;
    constexpr double k_EffectiveBasalDragPaSPerM = 5.0e15;
    constexpr double k_SecondsPerMy = 3.15576e13;

    constexpr double k_T0Km = 36.0;
    constexpr double k_EpsKm = 0.5;
    // Stretching factor at which the whole crust is brittle (3 to 5; Perez-Gussinye and Reston 2001).
    constexpr double k_RuptureStretchFactor = 4.0;

    // noise_earth seeding (shape inputs; the README explains them). Frequencies are per unit sphere radius.
    constexpr double k_NoiseLandFraction = 0.30;
    constexpr double k_NoiseCoastRampKm = 260.0;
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
    constexpr double k_NoiseProvinceFreq = 4.0;
    constexpr int32_t k_NoiseProvinceOctaves = 3;
    constexpr double k_ExWKm = 10.0;
    constexpr double k_Argand = 3.0;
    constexpr double k_LithosphereKm = 100.0;
    constexpr double k_ArgandU0 = 50.0;
    constexpr double k_LminKm = 28.867513459481287;
    constexpr double k_EdotYPerMy = 0.04;
    // M1 margin law: advected strain-weakening damage with lithospheric thermal healing memory.
    // tau_heal = 62.8 My from McKenzie (1978, EPSL 40): a^2 / (pi^2 * kappa) for a = 125 km, kappa = 8e-7 m^2/s.
    // 30x weakening over D in [D_w, 3 D_w] (fault-scale values: Huismans & Beaumont 2003, 2011; Brune et al. 2014).
    // k_DamageSoftScale is the default D_w (--rift-onset), a tuning parameter: README, "Rift damage".
    constexpr double k_DamageHealTauMy = 62.8;
    constexpr double k_DamageSoftScale = 0.15;
    constexpr double k_DamageMaxSoftFactor = 30.0;
    constexpr double k_AFloor = 1e-6 / 0.06;
    constexpr double k_TauEMy = 0.45 / std::numbers::ln2;
    constexpr double k_LwKm = 200.0;
    constexpr double k_ThincBeta = 1.5;
    constexpr double k_ThincSeaKm = 28.0;
    constexpr double k_ChannelHMaxKm = 15.0;
    constexpr double k_ChannelMuPaS = 1e19;
    constexpr double k_ChannelOnsetKm = 35.0;
    constexpr double k_ChannelRecvLoKm = 28.0;
    constexpr double k_ChannelRecvHiKm = 30.0;
    // Subaerial denudation (continuum README, "Denudation"): weight 1 at 1 km freeboard, capped at 4 (4 km and up),
    // freeboard measured from the initial sea level.
    constexpr double k_ErosionHRefKm = 1.0;
    constexpr double k_ErosionWMax = 4.0;
    constexpr double k_ErosionSeaKm = -0.5;
    // --sea-level=basin: crust at or below this thickness counts as ocean basin (Ocean.slang's margin).
    constexpr double k_SeaBasinThickKm = 20.0;
    // Depressions shallower than this are not recorded (km); it hides flat-cell noise in the capture-time solve
    constexpr double k_DepressionMinDepthKm = 0.02;
    // Basin fill target of a cell outside every depression (km): far below any surface, so it gives no room
    constexpr float k_NoBasinTargetKm = -1.0e9f;
    // Physical distances for km-based subduction rules in Ocean.slang (min 1 cell)
    constexpr double k_ForearcWidthKm = 60.0;
    constexpr double k_ArcReachKm = 160.0;
    constexpr double k_ElevPerT = 1.0 - (k_RhoCrustKgPerM3 / k_RhoMantleKgPerM3);
    constexpr double k_OceanFloorKm = -4.0;
    constexpr double k_FlexureYoungsModulusPa = 7.0e10;
    constexpr double k_FlexurePoisson = 0.25;
    constexpr double k_DriveSpeedKmPerMy = 50.0;
    constexpr double k_CourantNumber = 0.35;

    // Mantle sources (continuum/README.md, "Mantle sources"). The GPU record is k_MantleSourceStride float4s. Arcs are
    // sampled at most k_MantleArcSpacingPerRadius source radii apart, so that the line reads as continuous.
    constexpr uint32_t k_MantleSourceStride = 6u;
    constexpr double k_MantleArcSpacingPerRadius = 0.5;
    constexpr int32_t k_MantleProfileSamples = 4096;
    constexpr double k_YearsPerMy = 1.0e6;

    // noise_earth mantle schedule: supercontinent cycles after Zhong et al. (2007, EPSL 261), each new gathering point
    // 90 degrees from the last (orthoversion, Mitchell et al. 2012, Nature 482). Scene inputs that the README explains;
    // speeds are peak drive speeds. A cycle lasts 400 to 600 My (Nance et al. 2014).
    constexpr double k_CycleAssemblyMy = 200.0;
    constexpr double k_CycleBreakupMy = 150.0;
    constexpr double k_CycleFadeMy = 50.0;
    constexpr double k_CycleSwitchRampMy = 1.0;
    constexpr double k_CycleSutureArcDeg = 50.0;
    constexpr double k_CycleSutureRadiusKm = 1000.0;
    constexpr double k_CycleSutureKmPerMy = 40.0;
    constexpr double k_CycleSutureSwirlKmPerMy = 10.0;
    constexpr double k_CycleFarUpwellingRadiusKm = 3000.0;
    constexpr double k_CycleFarUpwellingKmPerMy = 25.0;
    constexpr double k_CycleRiftArcDeg = 60.0;
    constexpr double k_CycleBreakupRadiusKm = 800.0;
    constexpr double k_CycleBreakupKmPerMy = 35.0;
    constexpr double k_CycleRingRadiusKm = 800.0;
    constexpr double k_CycleRingKmPerMy = 30.0;
    constexpr int32_t k_CycleRingArcs = 4;
    // Breakup flood basalt: CAMP, about 3e6 km^3 in 1 to 2 My (Marzoli et al. 1999)
    constexpr double k_CycleLipRadiusKm = 600.0;
    constexpr double k_CycleLipKm3PerYr = 1.5;
    constexpr double k_CycleLipDurationMy = 2.0;
    // Upgrade 5.1 tectonicV2 flood basalt traps (Deccan / Siberian Traps / Columbia River scale, incl. mafic underplate)
    constexpr double k_CycleLipV2BreakupRadiusKm = 520.0;
    constexpr double k_CycleLipV2BreakupThickKm = 7.5;
    constexpr double k_CycleLipV2TrapRadiusKm = 430.0;
    constexpr double k_CycleLipV2TrapThickKm = 6.2;
    constexpr double k_CycleLipV2DurationMy = 1.5;
    constexpr double k_CycleLipV2RampMy = 0.5;
    constexpr double k_CycleLipV2Trait = 0.85;
    // Hotspots: Hawaii supplies about 0.2 km^3/yr today (Robinson and Eakins 2006); global intraplate flux ~1.1 km^3/yr (Clift & Vannucchi 2009)
    constexpr int32_t k_CycleHotspotCount = 3;
    constexpr double k_CycleHotspotRadiusKm = 150.0;
    constexpr double k_CycleHotspotKm3PerYr = 0.1;
    constexpr int32_t k_CycleHotspotV2Count = 7;
    constexpr double k_CycleHotspotV2RadiusKm = 95.0;
    constexpr double k_CycleHotspotV2Km3PerYr = 0.07;

    // Multigrid-preconditioned BiCGStab (continuum/README.md, "Velocity solve"). The numbers are numerical, tested in
    // scripts/continuum/mg_sphere_proto.py: the coarsest sweep count does not change the iteration count (4 to 60).
    // The coarsest level is order 1 (48 cells), solved directly by GalDirectCS
    constexpr uint32_t k_MgCoarsestOrder = 1u;
    constexpr int32_t k_GalDirectCells = 48;
    constexpr uint32_t k_MgPreSweeps = 2u;
    constexpr uint32_t k_MgPostSweeps = 2u;
    // Block Jacobi damping on the Galerkin levels: 0.85 diverges on noise_earth seed 6 at order 6; 0.5 and 0.7 converge
    // alike (README "Galerkin multigrid")
    constexpr float k_GalJacobiOmega = 1.0f;
    constexpr uint32_t k_GalMaxColours = 64u;
    constexpr int32_t k_GalDirectThreads = 256;
    // Lanes per row in GalResidualCS (the shader's k_GalRowLanes): its dispatch is cells x this
    constexpr int32_t k_GalRowLanes = 8;
    constexpr int32_t k_BicgRestartIters = 20;
    // --dump-groups: BiCGStab iterations dumped at step 0, after the init dump
    constexpr int32_t k_DumpGroupIters = 3;
    // The multigrid setup (probes, R A P, coarsest inverse) runs every this many steps (--mg-setup-every). It must be 1:
    // a one-step-old preconditioner diverges at once (README, "Velocity solve")
    constexpr int32_t k_MgSetupEverySteps = 1;
    // --dump-groups: the V-cycle level whose steps get debug copies (the first divergence, 2026-12-07)
    constexpr int32_t k_DebugCopyLevel = 2;
    constexpr std::array<float, 4> k_MgProlongWeights{ 9.0f / 16.0f, 3.0f / 16.0f, 3.0f / 16.0f, 1.0f / 16.0f };
    constexpr int32_t k_BicgScalarCount = 16;
    constexpr uint32_t k_SlotRhoNew = 3u;
    constexpr uint32_t k_SlotR0V = 4u;
    constexpr uint32_t k_SlotTS = 5u;
    constexpr uint32_t k_SlotTT = 6u;
    constexpr uint32_t k_SlotRR = 7u;
    constexpr uint32_t k_SlotFF = 8u;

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
    constexpr loom::ResourceKey<loom::Buffer> LipKey{ "Sphere.Lip" };
    constexpr loom::ResourceKey<loom::Buffer> BasinFillKey{ "Sphere.BasinFill" };
    constexpr loom::ResourceKey<loom::Buffer> LipDepositKey{ "Sphere.LipDeposit" };
    constexpr loom::ResourceKey<loom::Buffer> SeaStateKey{ "Sphere.SeaState" };
    constexpr loom::ResourceKey<loom::Buffer> BasinTargetKey{ "Sphere.BasinTarget" };
    constexpr loom::ResourceKey<loom::Buffer> EdotKey{ "Sphere.Edot" };
    constexpr loom::ResourceKey<loom::Buffer> OceanStateKey{ "Sphere.OceanState" };
    constexpr loom::ResourceKey<loom::Buffer> OceanElevKey{ "Sphere.OceanElev" };
    constexpr loom::ResourceKey<loom::Buffer> FlexureOffsetKey{ "Sphere.FlexureOffset" };
    constexpr loom::ResourceKey<loom::Buffer> DynamicTopoKey{ "Sphere.DynamicTopo" };
    constexpr loom::ResourceKey<loom::Buffer> HotspotDepositKey{ "Sphere.HotspotDeposit" };
    constexpr loom::ResourceKey<loom::Buffer> DriveAKey{ "Sphere.DriveA" };
    constexpr loom::ResourceKey<loom::Buffer> DriveBKey{ "Sphere.DriveB" };
    constexpr loom::ResourceKey<loom::Buffer> DriveKey{ "Sphere.Drive" };
    constexpr loom::ResourceKey<loom::Buffer> MantleSourcesKey{ "Sphere.MantleSources" };
    constexpr loom::ResourceKey<loom::Buffer> VelKey{ "Sphere.Vel" };
    constexpr loom::ResourceKey<loom::Buffer> PtDvKey{ "Sphere.PtDv" };
    constexpr loom::ResourceKey<loom::Buffer> NormResultKey{ "Sphere.NormResult" };

    constexpr loom::ResourceKey<loom::Buffer> CellCoeffKey{ "Sphere.CellCoeff" };
    constexpr loom::ResourceKey<loom::Buffer> CellForceKey{ "Sphere.CellForce" };
    constexpr loom::ResourceKey<loom::Buffer> CellGradKey{ "Sphere.CellGrad" };
    constexpr loom::ResourceKey<loom::Buffer> GalColourKey{ "Sphere.GalColour" };
    constexpr loom::ResourceKey<loom::Buffer> GalProbeXKey{ "Sphere.GalProbeX" };
    constexpr loom::ResourceKey<loom::Buffer> GalProbeYKey{ "Sphere.GalProbeY" };
    constexpr loom::ResourceKey<loom::Buffer> EdgeTractionKey{ "Sphere.EdgeTraction" };
    constexpr loom::ResourceKey<loom::Buffer> PartialNormKey{ "Sphere.PartialNorm" };
    // ping-pong: members "Sphere.Smooth.0" and ".1"
    constexpr loom::ResourceKey<loom::Buffer> SmoothKey{ "Sphere.Smooth" };
    constexpr loom::ResourceKey<loom::Buffer> AdvectGradKey{ "Sphere.AdvectGrad" };
    constexpr loom::ResourceKey<loom::Buffer> AdvectRangeKey{ "Sphere.AdvectRange" };
    constexpr loom::ResourceKey<loom::Buffer> EdgeFluxKey{ "Sphere.EdgeFlux" };
    constexpr loom::ResourceKey<loom::Buffer> ScaleKey{ "Sphere.Scale" };
    constexpr loom::ResourceKey<loom::Buffer> ThicknessStage1Key{ "Sphere.ThicknessStage1" };
    constexpr loom::ResourceKey<loom::Buffer> VolcStage1Key{ "Sphere.VolcStage1" };
    constexpr loom::ResourceKey<loom::Buffer> TraitStage1Key{ "Sphere.TraitStage1" };
    constexpr loom::ResourceKey<loom::Buffer> DamageStage1Key{ "Sphere.DamageStage1" };
    constexpr loom::ResourceKey<loom::Buffer> LipStage1Key{ "Sphere.LipStage1" };
    constexpr loom::ResourceKey<loom::Buffer> BasinFillStage1Key{ "Sphere.BasinFillStage1" };
    constexpr loom::ResourceKey<loom::Buffer> ThicknessScratchKey{ "Sphere.ThicknessScratch" };
    constexpr loom::ResourceKey<loom::Buffer> VolcScratchKey{ "Sphere.VolcScratch" };
    constexpr loom::ResourceKey<loom::Buffer> TraitScratchKey{ "Sphere.TraitScratch" };
    constexpr loom::ResourceKey<loom::Buffer> DamageScratchKey{ "Sphere.DamageScratch" };
    constexpr loom::ResourceKey<loom::Buffer> LipScratchKey{ "Sphere.LipScratch" };
    constexpr loom::ResourceKey<loom::Buffer> BasinFillScratchKey{ "Sphere.BasinFillScratch" };
    constexpr loom::ResourceKey<loom::Buffer> OceanStateScratchKey{ "Sphere.OceanStateScratch" };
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
    constexpr loom::ResourceKey<loom::Buffer> ResurfaceAgeKey{ "Sphere.ResurfaceAge" };
    constexpr loom::ResourceKey<loom::Buffer> FoldFieldKey{ "Sphere.FoldField" };
    constexpr loom::ResourceKey<loom::Buffer> MarkerHistoryKey{ "Sphere.MarkerHistory" };

    constexpr loom::ResourceKey<loom::Image> SheetImageKey{ "Sphere.SheetImage" };

    constexpr loom::ResourceKey<loom::Buffer> BicgScalarsKey{ "Sphere.BicgScalars" };
    constexpr loom::ResourceKey<loom::Buffer> BiRKey{ "Sphere.BiR" };
    constexpr loom::ResourceKey<loom::Buffer> BiR0Key{ "Sphere.BiR0" };
    constexpr loom::ResourceKey<loom::Buffer> BiPKey{ "Sphere.BiP" };
    constexpr loom::ResourceKey<loom::Buffer> BiVKey{ "Sphere.BiV" };
    constexpr loom::ResourceKey<loom::Buffer> BiSKey{ "Sphere.BiS" };
    constexpr loom::ResourceKey<loom::Buffer> BiTKey{ "Sphere.BiT" };
    constexpr loom::ResourceKey<loom::Buffer> BiPhKey{ "Sphere.BiPh" };
    constexpr loom::ResourceKey<loom::Buffer> BiShKey{ "Sphere.BiSh" };

    constexpr loom::SequenceKey MainSequence{ "Sphere.Main" };
    constexpr loom::PassGroupKey PrepGroup{ "Sphere.Group.Prep" };
    constexpr loom::PassGroupKey PtBatchGroup{ "Sphere.Group.PtBatch" };
    constexpr loom::PassGroupKey VelAndEdotGroup{ "Sphere.Group.VelAndEdot" };
    constexpr loom::PassGroupKey TransportGroup{ "Sphere.Group.Transport" };
    constexpr loom::PassGroupKey MarkerInitGroup{ "Sphere.Group.MarkerInit" };
    constexpr loom::PassGroupKey MarkerStepGroup{ "Sphere.Group.MarkerStep" };
    constexpr loom::PassGroupKey FlexureGroup{ "Sphere.Group.Flexure" };
    constexpr loom::PassGroupKey RenderSheetGroup{ "Sphere.Group.RenderSheet" };
    constexpr loom::PassGroupKey MgSetupGroup{ "Sphere.Group.MgSetup" };
    constexpr loom::PassGroupKey BicgInitGroup{ "Sphere.Group.BicgInit" };
    constexpr loom::PassGroupKey BicgIterGroup{ "Sphere.Group.BicgIter" };
    constexpr loom::PassGroupKey SolveFinalGroup{ "Sphere.Group.SolveFinal" };

    constexpr loom::ParamsKey<MantleDrivePushParams> MantleDrivePushKey{ "Sphere.MantleDrivePush" };
    constexpr loom::ParamsKey<MantleDepositPushParams> MantleDepositPushKey{ "Sphere.MantleDepositPush" };
    constexpr loom::ParamsKey<MarkerTileSortPushParams> MarkerTileSortPushKey{ "Sphere.MarkerTileSortPush" };
    constexpr loom::ParamsKey<RenderSheetPushParams> RenderSheetPushKey{ "Sphere.RenderSheetPush" };
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_CONSTANTS_HPP
