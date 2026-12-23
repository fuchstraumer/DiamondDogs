#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_M3_HPP
#define DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_M3_HPP

#include "ClimateGpuTypes.hpp"
#include "ClimateTypes.hpp"
#include "LoomKeys.hpp"
#include <cstdint>
#include <vector>

namespace loom
{
class GraphBuilder;
}

namespace planet::climate::gpu
{
inline constexpr int32_t k_LfpmMonthCount = 12;
inline constexpr int32_t k_LfpmGlobalStatsCount = 16;
inline constexpr uint32_t k_LfpmFlagTidalLock = 1u;

inline constexpr loom::PassGroupKey ClimateLfpmGeomGroup{ "Climate.M3.Group.Geom" };
inline constexpr loom::PassGroupKey ClimateLfpmMonthAssembleGroup{ "Climate.M3.Group.MonthAssemble" };
inline constexpr loom::PassGroupKey ClimateLfpmMonthPostGroup{ "Climate.M3.Group.MonthPost" };
inline constexpr loom::PassGroupKey ClimateLfpmAnnualGroup{ "Climate.M3.Group.Annual" };

// Locked M2 -> M3 shared buffer keys (month-major m * N + i).
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyTempCKey{ "Climate.M2.MonthlyTempC" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyWindEastKey{ "Climate.M2.MonthlyWindEast" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyWindNorthKey{ "Climate.M2.MonthlyWindNorth" };

// M3 static mesh & uniform keys.
inline constexpr loom::ResourceKey<loom::Buffer> LfpmUniformsKey{ "Climate.M3.LfpmUniforms" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmDirSinLatKey{ "Climate.M3.DirSinLat" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmEastElevKey{ "Climate.M3.EastElev" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmNorthMaskKey{ "Climate.M3.NorthMask" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmEdgeNbrKey{ "Climate.M3.EdgeNbr" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmEdgeLenMKey{ "Climate.M3.EdgeLenM" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmEdgeDistMKey{ "Climate.M3.EdgeDistM" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmLapNbr03Key{ "Climate.M3.LapNbr03" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmLapNbr47Key{ "Climate.M3.LapNbr47" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmLapGeom03Key{ "Climate.M3.LapGeom03" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmLapGeom47Key{ "Climate.M3.LapGeom47" };

// M3 intermediate & output keys.
inline constexpr loom::ResourceKey<loom::Buffer> LfpmStormGeomKey{ "Climate.M3.StormGeom" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmBaroStateKey{ "Climate.M3.BaroState" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmCellStateKey{ "Climate.M3.CellState" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyPrecipMSKey{ "Climate.M3.MonthlyPrecipMS" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyPrecipMYrKey{ "Climate.M3.MonthlyPrecipMYr" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyEvapMSKey{ "Climate.M3.MonthlyEvapMS" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyVapourFluxKey{ "Climate.M3.MonthlyVapourFlux" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyCloudFluxKey{ "Climate.M3.MonthlyCloudFlux" };
inline constexpr loom::ResourceKey<loom::Buffer> PrecipAnnualMYrKey{ "Climate.M3.PrecipAnnualMYr" };
inline constexpr loom::ResourceKey<loom::Buffer> EvapAnnualMYrKey{ "Climate.M3.EvapAnnualMYr" };
inline constexpr loom::ResourceKey<loom::Buffer> PetAnnualMYrKey{ "Climate.M3.PetAnnualMYr" };
inline constexpr loom::ResourceKey<loom::Buffer> FloodRainShareKey{ "Climate.M3.FloodRainShare" };
inline constexpr loom::ResourceKey<loom::Buffer> SeasonalityIndexKey{ "Climate.M3.SeasonalityIndex" };
inline constexpr loom::ResourceKey<loom::Buffer> AridityIndexKey{ "Climate.M3.AridityIndex" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmWbPartialKey{ "Climate.M3.WbPartial" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmAnnualPartialKey{ "Climate.M3.AnnualPartial" };
inline constexpr loom::ResourceKey<loom::Buffer> LfpmGlobalStatsKey{ "Climate.M3.GlobalStats" };

// Exact 80-byte std140 layout matching LfpmUniforms in ClimateM3Passes.slang.
struct LfpmGpuUniforms
{
    float LengthParams[4];
    float PhysicsParams[4];
    float SurfaceParams[4];
    float PlanetParams[4];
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

/** Builds the 80-byte GPU uniform record for LFPM month `month_index`. */
[[nodiscard]] LfpmGpuUniforms MakeLfpmGpuUniforms(const SphereMeshFV& mesh,
                                                  const GenotypeParams& params,
                                                  int32_t month_index,
                                                  int32_t partial_count) noexcept;

/** Packs SphereMeshFV + ClimateMask into float4/uint4 GPU buffers for M3 assembly. */
void PackLfpmStaticInputsForGpu(const SphereMeshFV& mesh,
                                const ClimateMask& mask,
                                LfpmStaticMeshInputs& out_inputs);

/** Declares M3 buffers and emits the 4 GPU LFPM pass groups into `graph`. */
void BuildClimateM3PassGroups(loom::GraphBuilder& graph,
                              int32_t cell_count,
                              int32_t partial_count,
                              const ClimateBlock2LevelKeys& block2_top,
                              const ClimateScalarLevelKeys& scalar_top);
}

#endif // !DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_M3_HPP
