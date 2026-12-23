#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_M2_HPP
#define DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_M2_HPP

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
// Locked M2 -> M3 Shared GPU Buffer Contract (month-major m * CellCount + cell).
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyTempCKey{ "Climate.M2.MonthlyTempC" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyWindEastKey{ "Climate.M2.MonthlyWindEast" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyWindNorthKey{ "Climate.M2.MonthlyWindNorth" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlySeaIceKey{ "Climate.M2.MonthlySeaIce" };
inline constexpr loom::ResourceKey<loom::Buffer> SeaIceFracKey{ "Climate.M2.SeaIceFrac" };
inline constexpr loom::ResourceKey<loom::Buffer> UpwellingMDayKey{ "Climate.M2.UpwellingMDay" };
inline constexpr loom::ResourceKey<loom::Buffer> StommelPsiKey{ "Climate.M2.StommelPsi" };
inline constexpr loom::ResourceKey<loom::Buffer> TempMeanCKey{ "Climate.M2.TempMeanC" };
inline constexpr loom::ResourceKey<loom::Buffer> TempAmpCKey{ "Climate.M2.TempAmpC" };

// M2 pass group keys.
inline constexpr loom::PassGroupKey ClimateM2InsolationGroup{ "Climate.M2.Group.Insolation" };
inline constexpr loom::PassGroupKey ClimateM2StommelPrepGroup{ "Climate.M2.Group.StommelPrep" };
inline constexpr loom::PassGroupKey ClimateM2StommelAssembleGroup{ "Climate.M2.Group.StommelAssemble" };
inline constexpr loom::PassGroupKey ClimateM2OceanVelGroup{ "Climate.M2.Group.OceanVel" };
inline constexpr loom::PassGroupKey ClimateM2EbmPrepGroup{ "Climate.M2.Group.EbmPrep" };
inline constexpr loom::PassGroupKey ClimateM2EbmAssembleScalarGroup{ "Climate.M2.Group.EbmAssembleScalar" };
inline constexpr loom::PassGroupKey ClimateM2EbmAssembleBlock2Group{ "Climate.M2.Group.EbmAssembleBlock2" };
inline constexpr loom::PassGroupKey ClimateM2MonthlyTempGroup{ "Climate.M2.Group.MonthlyTemp" };
inline constexpr loom::PassGroupKey ClimateM2AlbedoUpdateGroup{ "Climate.M2.Group.AlbedoUpdate" };
inline constexpr loom::PassGroupKey ClimateM2WindsMonthGroup{ "Climate.M2.Group.WindsMonth" };

// Exact std140 layout matching ClimateM2Uniforms in ClimateM2Passes.slang.
struct ClimateM2Uniforms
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

struct ClimateM2RingWeights
{
    int32_t RingCount;
    std::vector<float> W0;
    std::vector<float> W1Re;
    std::vector<float> W1Im;
    std::vector<float> W2Re;
    std::vector<float> W2Im;
};

struct ClimateM2Config
{
    int32_t CellCount;
    int32_t RingCount;
    int32_t PartialCount;
    int32_t LonBinCount;
};

/** Precomputes the 12 x 5 per-ring insolation projection weight table once on CPU (< 0.1 ms). */
[[nodiscard]] bool BuildClimateM2RingWeights(const InsolationHarmonics& harmonics,
                                             ClimateM2RingWeights& out_weights);

/** Populates ClimateM2Uniforms from planet genotype parameters and mesh metadata. */
[[nodiscard]] ClimateM2Uniforms MakeClimateM2Uniforms(const SphereMeshFV& mesh,
                                                      const GenotypeParams& params,
                                                      int32_t island_count,
                                                      double friction_r);

/** Declares all M2 GPU buffers (including the locked M2 -> M3 contract buffers) on `graph`. */
void DeclareClimateM2Buffers(loom::GraphBuilder& graph, const ClimateM2Config& config);

/** Emits all M2 compute pass groups into `seq` targeting Level-0 buffers in `layout`. */
void BuildClimateM2PassGroups(loom::GraphBuilder& graph,
                              loom::SequenceBuilder& seq,
                              const ClimateM2Config& config,
                              const ClimateGpuGraphLayout& layout);
}

#endif // !DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_M2_HPP
