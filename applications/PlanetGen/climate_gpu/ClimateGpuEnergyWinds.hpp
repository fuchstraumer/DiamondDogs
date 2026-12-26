#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_ENERGY_WINDS_HPP
#define DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_ENERGY_WINDS_HPP

#include "ClimateGpuTypes.hpp"
#include "LoomKeys.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace loom
{
class GraphBuilder;
class SequenceBuilder;
}

namespace planet::climate
{
struct ClimateMask;
struct GenotypeParams;
struct InsolationHarmonics;
struct SphereMeshFV;
}

namespace planet::climate::gpu
{
inline constexpr int32_t k_EwMonthCount = 12;
inline constexpr int32_t k_EwLonBinCount = 72;
inline constexpr int32_t k_EwWindScalarsCount = 4;

inline constexpr uint32_t k_EwFlagPinFirstCell = 1u;
inline constexpr uint32_t k_EwFlagTidalLock = 2u;
inline constexpr uint32_t k_EwFlagHasOcean = 4u;
inline constexpr uint32_t k_EwFlagHasWinds = 8u;
inline constexpr uint32_t k_EwFlagIceStartCold = 16u;
inline constexpr uint32_t k_EwFlagBroadcastAnnual = 32u;

// Static input buffer keys (imported and uploaded once per planet).
inline constexpr loom::ResourceKey<loom::Buffer> EwUniformsKey{ "Climate.EnergyWinds.Uniforms" };
inline constexpr loom::ResourceKey<loom::Buffer> EwCellDirSinLatKey{ "Climate.EnergyWinds.CellDirSinLat" };
inline constexpr loom::ResourceKey<loom::Buffer> EwCellBasisEastKey{ "Climate.EnergyWinds.CellBasisEast" };
inline constexpr loom::ResourceKey<loom::Buffer> EwCellBasisNorthKey{ "Climate.EnergyWinds.CellBasisNorth" };
inline constexpr loom::ResourceKey<loom::Buffer> EwCellRingIdxKey{ "Climate.EnergyWinds.CellRingIdx" };
inline constexpr loom::ResourceKey<loom::Buffer> EwCellMaskFlagsKey{ "Climate.EnergyWinds.CellMaskFlags" };
inline constexpr loom::ResourceKey<loom::Buffer> EwSurfacePropsKey{ "Climate.EnergyWinds.SurfaceProps" };
inline constexpr loom::ResourceKey<loom::Buffer> EwEdgeNbrKey{ "Climate.EnergyWinds.EdgeNbr" };
inline constexpr loom::ResourceKey<loom::Buffer> EwEdgeLenMKey{ "Climate.EnergyWinds.EdgeLenM" };
inline constexpr loom::ResourceKey<loom::Buffer> EwEdgeDistMKey{ "Climate.EnergyWinds.EdgeDistM" };
inline constexpr loom::ResourceKey<loom::Buffer> EwEdgeGeomKey{ "Climate.EnergyWinds.EdgeGeom" };
inline constexpr loom::ResourceKey<loom::Buffer> EwEdgeNormXKey{ "Climate.EnergyWinds.EdgeNormX" };
inline constexpr loom::ResourceKey<loom::Buffer> EwEdgeNormYKey{ "Climate.EnergyWinds.EdgeNormY" };
inline constexpr loom::ResourceKey<loom::Buffer> EwEdgeNormZKey{ "Climate.EnergyWinds.EdgeNormZ" };
inline constexpr loom::ResourceKey<loom::Buffer> EwLapNbr03Key{ "Climate.EnergyWinds.LapNbr03" };
inline constexpr loom::ResourceKey<loom::Buffer> EwLapNbr47Key{ "Climate.EnergyWinds.LapNbr47" };
inline constexpr loom::ResourceKey<loom::Buffer> EwLapGeom03Key{ "Climate.EnergyWinds.LapGeom03" };
inline constexpr loom::ResourceKey<loom::Buffer> EwLapGeom47Key{ "Climate.EnergyWinds.LapGeom47" };
inline constexpr loom::ResourceKey<loom::Buffer> EwRingW0Key{ "Climate.Thermal.RingW0" };
inline constexpr loom::ResourceKey<loom::Buffer> EwRingW1ReKey{ "Climate.Thermal.RingW1Re" };
inline constexpr loom::ResourceKey<loom::Buffer> EwRingW1ImKey{ "Climate.Thermal.RingW1Im" };
inline constexpr loom::ResourceKey<loom::Buffer> EwRingW2ReKey{ "Climate.Thermal.RingW2Re" };
inline constexpr loom::ResourceKey<loom::Buffer> EwRingW2ImKey{ "Climate.Thermal.RingW2Im" };
inline constexpr loom::ResourceKey<loom::Buffer> EwTidalQKey{ "Climate.Thermal.TidalQ" };
inline constexpr loom::ResourceKey<loom::Buffer> EwRingStartKey{ "Climate.Winds.RingStart" };
inline constexpr loom::ResourceKey<loom::Buffer> EwRingCellsKey{ "Climate.Winds.RingCells" };
inline constexpr loom::ResourceKey<loom::Buffer> EwRingSinLatKey{ "Climate.Winds.RingSinLat" };
inline constexpr loom::ResourceKey<loom::Buffer> EwLonBinStartKey{ "Climate.Winds.LonBinStart" };
inline constexpr loom::ResourceKey<loom::Buffer> EwLonBinCellsKey{ "Climate.Winds.LonBinCells" };
inline constexpr loom::ResourceKey<loom::Buffer> EwCellLonFracLatKey{ "Climate.Winds.CellLonFracLat" };

// Imported GPU-only readback target keys (written by GPU, read back once at end of M2 or Picard check).
inline constexpr loom::ResourceKey<loom::Buffer> EwT0Key{ "Climate.Thermal.T0" };
inline constexpr loom::ResourceKey<loom::Buffer> EwWindStressKey{ "Climate.Ocean.WindStress" };
inline constexpr loom::ResourceKey<loom::Buffer> EwAnnualWindKey{ "Climate.Winds.AnnualWind" };
inline constexpr loom::ResourceKey<loom::Buffer> EwAnnualSurfaceTauKey{ "Climate.Winds.AnnualSurfaceTau" };
inline constexpr loom::ResourceKey<loom::Buffer> EwWindScalarsKey{ "Climate.Winds.Scalars" };
inline constexpr loom::ResourceKey<loom::Buffer> EwItczMonthlyKey{ "Climate.Winds.ItczMonthly" };
inline constexpr loom::ResourceKey<loom::Buffer> SeaIceFracKey{ "Climate.Thermal.SeaIceFrac" };
inline constexpr loom::ResourceKey<loom::Buffer> UpwellingMDayKey{ "Climate.Ocean.UpwellingMDay" };
inline constexpr loom::ResourceKey<loom::Buffer> EwOceanDeepTKey{ "Climate.Ocean.DeepTempC" };
inline constexpr loom::ResourceKey<loom::Buffer> EwOceanHeatFluxKey{ "Climate.Ocean.HeatFluxWM2" };
inline constexpr loom::ResourceKey<loom::Buffer> EwOceanStatsKey{ "Climate.Ocean.Stats" };
inline constexpr loom::ResourceKey<loom::Buffer> EwCloudFracKey{ "Climate.Thermal.CloudFracMean" };
inline constexpr loom::ResourceKey<loom::Buffer> EwOlrMeanKey{ "Climate.Thermal.OlrMeanWM2" };
inline constexpr loom::ResourceKey<loom::Buffer> TempMeanCKey{ "Climate.Thermal.TempMeanC" };
inline constexpr loom::ResourceKey<loom::Buffer> TempAmpCKey{ "Climate.Thermal.TempAmpC" };

// Energy balance, ocean, and winds pass group keys.
inline constexpr loom::PassGroupKey ClimateEwInitGroup{ "Climate.EnergyWinds.Group.Init" };
inline constexpr loom::PassGroupKey ClimateInsolationGroup{ "Climate.Thermal.Group.Insolation" };
inline constexpr loom::PassGroupKey ClimateOceanSlabGroup{ "Climate.Ocean.Group.SlabStep" };
inline constexpr loom::PassGroupKey ClimateEbmPrepGroup{ "Climate.Thermal.Group.EbmPrep" };
inline constexpr loom::PassGroupKey ClimateEbmAssembleScalarGroup{ "Climate.Thermal.Group.EbmAssembleScalar" };
inline constexpr loom::PassGroupKey ClimateEbmStoreT0Group{ "Climate.Thermal.Group.EbmStoreT0" };
inline constexpr loom::PassGroupKey ClimateEbmAssembleBlock2Group{ "Climate.Thermal.Group.EbmAssembleBlock2" };
inline constexpr loom::PassGroupKey ClimateEbmStoreT1Group{ "Climate.Thermal.Group.EbmStoreT1" };
inline constexpr loom::PassGroupKey ClimateEbmStoreT2Group{ "Climate.Thermal.Group.EbmStoreT2" };
inline constexpr loom::PassGroupKey ClimateMonthlyTempGroup{ "Climate.Thermal.Group.MonthlyTemp" };
inline constexpr loom::PassGroupKey ClimateAlbedoUpdateGroup{ "Climate.Thermal.Group.AlbedoUpdate" };
inline constexpr loom::PassGroupKey ClimateMatsunoGillAssembleGroup{ "Climate.Winds.Group.MatsunoGillAssemble" };
inline constexpr loom::PassGroupKey ClimateWindsMonthPrepGroup{ "Climate.Winds.Group.MonthPrep" };
inline constexpr loom::PassGroupKey ClimateWindsMonthPostGroup{ "Climate.Winds.Group.MonthPost" };
inline constexpr loom::PassGroupKey ClimateAnnualRingMeanGroup{ "Climate.Winds.Group.AnnualRingMean" };

// Exact std140 layout matching ClimateEnergyWindsUniforms in ClimateOceanEbm.slang.
struct ClimateEnergyWindsUniforms
{
    uint32_t CellCount;
    uint32_t RingCount;
    uint32_t PartialCount;
    uint32_t MonthIndex;

    uint32_t Flags;
    uint32_t BandCount;
    float SeaIceFreezeC;
    float OceanInitMode;

    float RadiusM;
    float CellAreaM2;
    float DxM;
    float RotationRateRadS;

    float SurfacePressurePa;
    float GreenhouseA;
    float OlrB;
    float RelHumidity;

    float BaseDiffusivity;
    float DryDiffusivityForMoist;
    float OceanMixedLayerM;
    float LandHeatCapJPerM2K;

    float ShallowLakeM;
    float DiffusivityScale;
    float DiffusivityCap;
    float OceanDeepLayerM;

    float HadleyWidthDeg;
    float ItczSigmaBins;
    float Harmonic;
    float AlbedoRelax;

    uint32_t UseMoistD;
    int32_t ItczRadius;
    float LandAlbedo;
    float IceAlbedo;

    float OmegaOrbRadS;
    float GravityMS2;
    float RhoAirKgM3;
    float SpecificHeatCp;

    float WaterAirMolarRatio;
    float LapseRateKPerKm;
    float ReferenceTempK;
    float ThermalLowPaPerK;

    float ObliquityDeg;
    float ScaleHeightM;
    float DryLapseRateKPerKm;
    float EadyThermalWindCoeff;

    float GasConstantRd;
    float MgC2TauRad;
    float MgAlphaOcean;
    float MgAlphaLand;

    float ClearSkyOceanAlbedo;
    float ClearSkyLandAlbedo;
    float ClearSkyBlueIceAlbedo;
    float ClearSkySnowAlbedo;

    float RadLnTauCo2Base;
    float RadLnTauH2oRh;
    float RadInvCntDenom;
    float RadGreyFloorEpsSigma;

    float RadExtraLwWM2;
    float RadAerosolSwTrans;
    float RadMarineSulfateDelta;
    float RadCloudLwMaxWM2;

    float RadSlowDeck;
    float RadInvMaxTidalQ;
    float RadInvMidPressurePa;
    float RadDryGammaLr;

    float RadLvOverRd;
    float RadLv2OverCpRv;
    float RadInvAreaM2;
    float HadleyWindScale;
};

struct ClimateEnergyWindsRingWeights
{
    int32_t RingCount;
    std::vector<float> W0;
    std::vector<float> W1Re;
    std::vector<float> W1Im;
    std::vector<float> W2Re;
    std::vector<float> W2Im;
};

struct ClimateEnergyWindsStaticInputs
{
    std::vector<float> CellDirSinLat;
    std::vector<float> CellBasisEast;
    std::vector<float> CellBasisNorth;
    std::vector<uint32_t> CellRingIdx;
    std::vector<uint32_t> CellMaskFlags;
    std::vector<uint32_t> EdgeNbr;
    std::vector<float> EdgeLenM;
    std::vector<float> EdgeDistM;
    std::vector<float> EdgeGeom;
    std::vector<float> EdgeNormX;
    std::vector<float> EdgeNormY;
    std::vector<float> EdgeNormZ;
    std::vector<uint32_t> LapNbr03;
    std::vector<uint32_t> LapNbr47;
    std::vector<float> LapGeom03;
    std::vector<float> LapGeom47;
    std::vector<uint32_t> RingStart;
    std::vector<uint32_t> RingCells;
    std::vector<float> RingSinLat;
    std::vector<uint32_t> LonBinStart;
    std::vector<uint32_t> LonBinCells;
    std::vector<float> CellLonFracLat;
};

struct ClimateEnergyWindsConfig
{
    int32_t CellCount;
    int32_t RingCount;
    int32_t PartialCount;
    int32_t LonBinCount;
};

/** Precomputes the 12 x 5 per-ring insolation projection weight table once on CPU (< 0.1 ms). */
[[nodiscard]] bool BuildClimateRingWeights(const InsolationHarmonics& harmonics,
                                           ClimateEnergyWindsRingWeights& out_weights);

/** Packs static mesh, mask, and ring/lon-bin CSR tables for GPU upload. */
void PackClimateEnergyWindsStaticInputs(const SphereMeshFV& mesh,
                                        const ClimateMask& mask,
                                        ClimateEnergyWindsStaticInputs& out_inputs);

/** Packs per-cell (clear-sky land albedo, canopy snow-mask) pairs for GPU radiation and albedo passes. */
void PackClimateSurfaceProps(const ClimateMask& mask,
                             const GenotypeParams& params,
                             std::vector<float>& out_surface_props_f2);

/** Populates ClimateEnergyWindsUniforms from planet genotype parameters and mesh metadata. */
[[nodiscard]] ClimateEnergyWindsUniforms MakeClimateEnergyWindsUniforms(const SphereMeshFV& mesh,
                                                                        const GenotypeParams& params);

/** Declares all energy, ocean, and winds GPU buffers on `graph` (excludes MonthlyTemp/Wind shared with Moisture). */
void DeclareClimateEnergyWindsBuffers(loom::GraphBuilder& graph, const ClimateEnergyWindsConfig& config);

/** Emits pre-solve energy, ocean, and winds pass groups (init/insolation/prep/assemble) into `seq`. */
void EmitClimateEnergyWindsPreSolveGroups(loom::GraphBuilder& graph,
                                          loom::SequenceBuilder& seq,
                                          const ClimateEnergyWindsConfig& config,
                                          const ClimateGpuGraphLayout& layout);

/** Emits post-solve energy, ocean, and winds pass groups (store/combine/ocean-vel/monthly/albedo/winds) into `seq`. */
void EmitClimateEnergyWindsPostSolveGroups(loom::GraphBuilder& graph,
                                           loom::SequenceBuilder& seq,
                                           const ClimateEnergyWindsConfig& config);
}

#endif // !DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_ENERGY_WINDS_HPP
