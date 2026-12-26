#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_MOISTURE_HPP
#define DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_MOISTURE_HPP

#include "ClimateGpuTypes.hpp"
#include "ClimateTypes.hpp"
#include "LoomKeys.hpp"
#include <cstdint>
#include <vector>

namespace loom
{
class GraphBuilder;
class SequenceBuilder;
}

namespace planet::climate::gpu
{
inline constexpr int32_t k_LfpmMonthCount = 12;
inline constexpr int32_t k_LfpmGlobalStatsCount = 16;
inline constexpr uint32_t k_LfpmFlagTidalLock = 1u;
inline constexpr uint32_t k_LfpmFlagBroadcastAnnual = 2u;

inline constexpr loom::PassGroupKey ClimateLfpmGeomGroup{ "Climate.Moisture.Group.Geom" };
inline constexpr loom::PassGroupKey ClimateLfpmMonthAssembleGroup{ "Climate.Moisture.Group.MonthAssemble" };
inline constexpr loom::PassGroupKey ClimateLfpmMonthPostGroup{ "Climate.Moisture.Group.MonthPost" };
inline constexpr loom::PassGroupKey ClimateLfpmAnnualGroup{ "Climate.Moisture.Group.Annual" };

// Moisture static mesh & uniform keys.
inline constexpr loom::ResourceKey<loom::Buffer> LfpmUniformsKey{ "Climate.Moisture.LfpmUniforms" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmDirSinLatKey{ "Climate.Moisture.DirSinLat" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmEastElevKey{ "Climate.Moisture.EastElev" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmNorthMaskKey{ "Climate.Moisture.NorthMask" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmEdgeNbrKey{ "Climate.Moisture.EdgeNbr" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmEdgeLenMKey{ "Climate.Moisture.EdgeLenM" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmEdgeDistMKey{ "Climate.Moisture.EdgeDistM" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmLapNbr03Key{ "Climate.Moisture.LapNbr03" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmLapNbr47Key{ "Climate.Moisture.LapNbr47" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmLapGeom03Key{ "Climate.Moisture.LapGeom03" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmLapGeom47Key{ "Climate.Moisture.LapGeom47" };

// Moisture intermediate & output keys.
inline constexpr loom::ResourceKey<loom::Buffer> LfpmStormGeomKey{ "Climate.Moisture.StormGeom" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmBaroStateKey{ "Climate.Moisture.BaroState" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmCellStateKey{ "Climate.Moisture.CellState" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmRingQMonthlyKey{ "Climate.Moisture.RingQMonthly" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmBudgetPartialKey{ "Climate.Moisture.BudgetPartial" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmBudgetScalarKey{ "Climate.Moisture.BudgetScalar" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyPrecipMSKey{ "Climate.Moisture.MonthlyPrecipMS" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyPrecipMYrKey{ "Climate.Moisture.MonthlyPrecipMYr" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyEvapMSKey{ "Climate.Moisture.MonthlyEvapMS" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyVapourFluxKey{ "Climate.Moisture.MonthlyVapourFlux" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyCloudFluxKey{ "Climate.Moisture.MonthlyCloudFlux" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyStormTrackKey{ "Climate.Moisture.MonthlyStormTrack" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyConvectiveKey{ "Climate.Moisture.MonthlyConvective" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyCloudLowKey{ "Climate.Moisture.MonthlyCloudLow" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyCloudMidKey{ "Climate.Moisture.MonthlyCloudMid" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyCloudHighKey{ "Climate.Moisture.MonthlyCloudHigh" };
inline constexpr loom::ResourceKey<loom::Buffer> PrecipAnnualMYrKey{ "Climate.Moisture.PrecipAnnualMYr" };
inline constexpr loom::ResourceKey<loom::Buffer> EvapAnnualMYrKey{ "Climate.Moisture.EvapAnnualMYr" };
inline constexpr loom::ResourceKey<loom::Buffer> PetAnnualMYrKey{ "Climate.Moisture.PetAnnualMYr" };
inline constexpr loom::ResourceKey<loom::Buffer> FloodRainShareKey{ "Climate.Moisture.FloodRainShare" };
inline constexpr loom::ResourceKey<loom::Buffer> SeasonalityIndexKey{ "Climate.Moisture.SeasonalityIndex" };
inline constexpr loom::ResourceKey<loom::Buffer> AridityIndexKey{ "Climate.Moisture.AridityIndex" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmWbPartialKey{ "Climate.Moisture.WbPartial" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmAnnualPartialKey{ "Climate.Moisture.AnnualPartial" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmGlobalStatsKey{ "Climate.Moisture.GlobalStats" };

// Exact 160-byte std140 layout matching LfpmUniforms in ClimateMoisture.slang.
struct LfpmGpuUniforms
{
    float LengthParams[4];
    float PhysicsParams[4];
    float SurfaceParams[4];
    float PlanetParams[4];
    float DerivedParams[4];
    float EnergyParams[4];
    float JrParams[4];
    float GustBetaParams[4];
    float ArrheniusParams[4];
    uint32_t CellCount;
    uint32_t MonthIndex;
    uint32_t PartialCount;
    uint32_t Flags;
};

struct LfpmStaticMeshInputs
{
    std::vector<float> DirSinLat;
    std::vector<float> EastElev;
    std::vector<float> NorthMask;
    std::vector<uint32_t> EdgeNbr;
    std::vector<float> EdgeLenM;
    std::vector<float> EdgeDistM;
    std::vector<uint32_t> LapNbr03;
    std::vector<uint32_t> LapNbr47;
    std::vector<float> LapGeom03;
    std::vector<float> LapGeom47;
};

/** Builds the 128-byte GPU uniform record for LFPM month `month_index`. */
[[nodiscard]] LfpmGpuUniforms MakeLfpmGpuUniforms(const SphereMeshFV& mesh,
                                                  const GenotypeParams& params,
                                                  int32_t month_index,
                                                  int32_t partial_count) noexcept;

/** Packs SphereMeshFV + ClimateMask into float4/uint4 GPU buffers for moisture assembly. */
void PackLfpmStaticInputsForGpu(const SphereMeshFV& mesh,
                                const ClimateMask& mask,
                                LfpmStaticMeshInputs& out_inputs);

/** Declares moisture buffers on `graph`. */
void DeclareClimateMoistureBuffers(loom::GraphBuilder& graph,
                                   int32_t cell_count,
                                   int32_t partial_count);

/** Emits GPU LFPM pre-solve (Geom, MonthAssemble) pass groups into `seq`. */
void EmitClimateMoisturePreSolveGroups(loom::GraphBuilder& graph,
                                       loom::SequenceBuilder& seq,
                                       int32_t cell_count,
                                       const ClimateBlock2LevelKeys& block2_top);

/** Emits GPU LFPM post-solve (MonthPost, Annual) pass groups into `seq`. */
void EmitClimateMoisturePostSolveGroups(loom::GraphBuilder& graph,
                                        loom::SequenceBuilder& seq,
                                        int32_t cell_count);
}

#endif // !DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_MOISTURE_HPP
