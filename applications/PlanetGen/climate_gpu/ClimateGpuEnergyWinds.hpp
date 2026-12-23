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
struct GenotypeParams;
struct InsolationHarmonics;
struct SphereMeshFV;
}

namespace planet::climate::gpu
{
// Shared Thermal/Winds/Ocean -> Moisture GPU Buffer Contract (month-major m * CellCount + cell).
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyTempCKey{ "Climate.Thermal.MonthlyTempC" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyWindEastKey{ "Climate.Winds.MonthlyWindEast" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyWindNorthKey{ "Climate.Winds.MonthlyWindNorth" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlySeaIceKey{ "Climate.Thermal.MonthlySeaIce" };
inline constexpr loom::ResourceKey<loom::Buffer> SeaIceFracKey{ "Climate.Thermal.SeaIceFrac" };
inline constexpr loom::ResourceKey<loom::Buffer> UpwellingMDayKey{ "Climate.Ocean.UpwellingMDay" };
inline constexpr loom::ResourceKey<loom::Buffer> StommelPsiKey{ "Climate.Ocean.StommelPsi" };
inline constexpr loom::ResourceKey<loom::Buffer> TempMeanCKey{ "Climate.Thermal.TempMeanC" };
inline constexpr loom::ResourceKey<loom::Buffer> TempAmpCKey{ "Climate.Thermal.TempAmpC" };

// Energy balance, ocean, and winds pass group keys.
inline constexpr loom::PassGroupKey ClimateInsolationGroup{ "Climate.Thermal.Group.Insolation" };
inline constexpr loom::PassGroupKey ClimateStommelPrepGroup{ "Climate.Ocean.Group.StommelPrep" };
inline constexpr loom::PassGroupKey ClimateStommelAssembleGroup{ "Climate.Ocean.Group.StommelAssemble" };
inline constexpr loom::PassGroupKey ClimateOceanVelGroup{ "Climate.Ocean.Group.OceanVel" };
inline constexpr loom::PassGroupKey ClimateEbmPrepGroup{ "Climate.Thermal.Group.EbmPrep" };
inline constexpr loom::PassGroupKey ClimateEbmAssembleScalarGroup{ "Climate.Thermal.Group.EbmAssembleScalar" };
inline constexpr loom::PassGroupKey ClimateEbmAssembleBlock2Group{ "Climate.Thermal.Group.EbmAssembleBlock2" };
inline constexpr loom::PassGroupKey ClimateMonthlyTempGroup{ "Climate.Thermal.Group.MonthlyTemp" };
inline constexpr loom::PassGroupKey ClimateAlbedoUpdateGroup{ "Climate.Thermal.Group.AlbedoUpdate" };
inline constexpr loom::PassGroupKey ClimateWindsMonthGroup{ "Climate.Winds.Group.Month" };

// Exact std140 layout matching ClimateEnergyWindsUniforms in ClimateOceanEbm.slang.
struct ClimateEnergyWindsUniforms
{
    uint32_t CellCount;
    uint32_t RingCount;
    uint32_t PartialCount;
    uint32_t MonthIndex;

    uint32_t Flags;
    uint32_t BandCount;
    uint32_t IslandCount;
    uint32_t ActiveIslandId;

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
    float FrictionR;

    float HadleyWidthDeg;
    float ItczSigmaBins;
    float Harmonic;
    float AlbedoRelax;

    uint32_t UseMoistD;
    int32_t ItczRadius;
    float Pad0;
    float Pad1;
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

/** Populates ClimateEnergyWindsUniforms from planet genotype parameters and mesh metadata. */
[[nodiscard]] ClimateEnergyWindsUniforms MakeClimateEnergyWindsUniforms(const SphereMeshFV& mesh,
                                                                       const GenotypeParams& params,
                                                                       int32_t island_count,
                                                                       double friction_r);

/** Declares all energy, ocean, and winds GPU buffers (including the shared contract buffers) on `graph`. */
void DeclareClimateEnergyWindsBuffers(loom::GraphBuilder& graph, const ClimateEnergyWindsConfig& config);

/** Emits all energy, ocean, and winds compute pass groups into `seq` targeting Level-0 buffers in `layout`. */
void BuildClimateEnergyWindsPassGroups(loom::GraphBuilder& graph,
                                       loom::SequenceBuilder& seq,
                                       const ClimateEnergyWindsConfig& config,
                                       const ClimateGpuGraphLayout& layout);
}

#endif // !DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_ENERGY_WINDS_HPP
