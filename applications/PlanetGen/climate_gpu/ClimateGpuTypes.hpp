#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_TYPES_HPP
#define DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_TYPES_HPP

#include "GpuSolverTypes.hpp"
#include "LoomKeys.hpp"
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace planet::climate::gpu
{
inline constexpr uint32_t k_ClimateCoarsestOrder = 1u;
inline constexpr int32_t k_ClimateDirectCells = 48;
inline constexpr int32_t k_ClimateDirectThreads = 256;
inline constexpr int32_t k_ClimateReduceThreads = 256;

inline constexpr uint32_t k_ClimateFlagUseActiveMask = 1u;
inline constexpr uint32_t k_ClimateFlagSharedOffDiagonal = 2u;
inline constexpr uint32_t k_ClimateFlagAluHealpixNbr = 4u;
inline constexpr uint32_t k_ClimateFlagFineAluHealpixNbr = 8u;

inline constexpr std::string_view k_ClimateScalarKeyPrefix = "Climate.S.";
inline constexpr std::string_view k_ClimateBlock2KeyPrefix = "Climate.B.";

inline constexpr loom::SequenceKey ClimateSolverSequence{ "Climate.Solver" };

inline constexpr loom::PassGroupKey ClimateScalarSetupGroup{ "Climate.S.Group.Setup" };
inline constexpr loom::PassGroupKey ClimateScalarBicgInitGroup{ "Climate.S.Group.BicgInit" };
inline constexpr loom::PassGroupKey ClimateScalarBicgIterGroup{ "Climate.S.Group.BicgIter" };
inline constexpr loom::PassGroupKey ClimateScalarRefineInitGroup{ "Climate.S.Group.RefineInit" };
inline constexpr loom::PassGroupKey ClimateScalarRefineAccumGroup{ "Climate.S.Group.RefineAccum" };

inline constexpr loom::PassGroupKey ClimateBlock2SetupGroup{ "Climate.B.Group.Setup" };
inline constexpr loom::PassGroupKey ClimateBlock2BicgInitGroup{ "Climate.B.Group.BicgInit" };
inline constexpr loom::PassGroupKey ClimateBlock2BicgIterGroup{ "Climate.B.Group.BicgIter" };
inline constexpr loom::PassGroupKey ClimateBlock2RefineInitGroup{ "Climate.B.Group.RefineInit" };
inline constexpr loom::PassGroupKey ClimateBlock2RefineAccumGroup{ "Climate.B.Group.RefineAccum" };

// Shared Thermal/Winds -> Moisture buffer keys (month-major m * N + i).
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyTempCKey{ "Climate.Thermal.MonthlyTempC" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyWindEastKey{ "Climate.Winds.MonthlyWindEast" };
inline constexpr loom::ResourceKey<loom::Buffer> MonthlyWindNorthKey{ "Climate.Winds.MonthlyWindNorth" };

// Scalar fine-level BiCGStab & outer Dekker resource keys.
inline constexpr loom::ResourceKey<loom::Buffer> ClimateScalarOuterXKey{ "Climate.S.OuterX" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateScalarOuterBKey{ "Climate.S.OuterB" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateScalarBiXKey{ "Climate.S.BiX" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateScalarBiBKey{ "Climate.S.BiB" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateScalarBiRKey{ "Climate.S.BiR" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateScalarBiR0Key{ "Climate.S.BiR0" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateScalarBiPKey{ "Climate.S.BiP" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateScalarBiVKey{ "Climate.S.BiV" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateScalarBiSKey{ "Climate.S.BiS" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateScalarBiTKey{ "Climate.S.BiT" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateScalarBiPhKey{ "Climate.S.BiPh" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateScalarBiShKey{ "Climate.S.BiSh" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateScalarPartialDotKey{ "Climate.S.PartialDot" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateScalarBicgScalarsKey{ "Climate.S.BicgScalars" };

// 2x2 Block fine-level BiCGStab & outer Dekker resource keys.
inline constexpr loom::ResourceKey<loom::Buffer> ClimateBlock2OuterXKey{ "Climate.B.OuterX" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateBlock2OuterBKey{ "Climate.B.OuterB" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateBlock2BiXKey{ "Climate.B.BiX" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateBlock2BiBKey{ "Climate.B.BiB" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateBlock2BiRKey{ "Climate.B.BiR" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateBlock2BiR0Key{ "Climate.B.BiR0" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateBlock2BiPKey{ "Climate.B.BiP" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateBlock2BiVKey{ "Climate.B.BiV" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateBlock2BiSKey{ "Climate.B.BiS" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateBlock2BiTKey{ "Climate.B.BiT" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateBlock2BiPhKey{ "Climate.B.BiPh" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateBlock2BiShKey{ "Climate.B.BiSh" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateBlock2PartialDotKey{ "Climate.B.PartialDot" };
inline constexpr loom::ResourceKey<loom::Buffer> ClimateBlock2BicgScalarsKey{ "Climate.B.BicgScalars" };

// Exact 32-byte std140 layout matching ClimateSolverUniforms in ClimateBindings.slang.
struct ClimateGpuUniforms
{
    uint32_t CellCount;
    uint32_t CoarseCellCount;
    uint32_t StencilSize;
    uint32_t Flags;
    float CoarseOffScale;
    float JacobiOmega;
    uint32_t PartialCount;
    uint32_t Order;
};

struct ClimateGpuGraphConfig
{
    uint32_t Order;
    int32_t LevelCount;
    std::vector<int32_t> LevelCells;
    int32_t PartialCount;
    int32_t PreSweeps;
    int32_t PostSweeps;
    planet::solver::GpuCycleKind CycleKind;
    int32_t WCycleStartLevel;
    bool EnableScalar;
    bool EnableBlock2;
};

struct ClimateScalarLevelKeys
{
    std::string Prefix;
    loom::ResourceKey<loom::Buffer> SolverUniforms;
    loom::ResourceKey<loom::Buffer> Diag;
    loom::ResourceKey<loom::Buffer> Nbr03;
    loom::ResourceKey<loom::Buffer> Nbr47;
    loom::ResourceKey<loom::Buffer> Off03;
    loom::ResourceKey<loom::Buffer> Off47;
    loom::ResourceKey<loom::Buffer> OffH;
    loom::ResourceKey<loom::Buffer> RowScale;
    loom::ResourceKey<loom::Buffer> ActiveMask;
    loom::ResourceKey<loom::Buffer> MgX;
    loom::ResourceKey<loom::Buffer> MgXScratch;
    loom::ResourceKey<loom::Buffer> MgB;
    loom::ResourceKey<loom::Buffer> DirectInverse;
};

struct ClimateBlock2LevelKeys
{
    std::string Prefix;
    loom::ResourceKey<loom::Buffer> SolverUniforms;
    loom::ResourceKey<loom::Buffer> Diag;
    loom::ResourceKey<loom::Buffer> Nbr03;
    loom::ResourceKey<loom::Buffer> Nbr47;
    loom::ResourceKey<loom::Buffer> Off00_03;
    loom::ResourceKey<loom::Buffer> Off00_47;
    loom::ResourceKey<loom::Buffer> Off11_03;
    loom::ResourceKey<loom::Buffer> Off11_47;
    loom::ResourceKey<loom::Buffer> Off00H;
    loom::ResourceKey<loom::Buffer> Off11H;
    loom::ResourceKey<loom::Buffer> RowScale;
    loom::ResourceKey<loom::Buffer> MgX;
    loom::ResourceKey<loom::Buffer> MgXScratch;
    loom::ResourceKey<loom::Buffer> MgB;
    loom::ResourceKey<loom::Buffer> DirectInverse;
};

struct ClimateGpuGraphLayout
{
    ClimateGpuGraphConfig Config;
    std::vector<ClimateScalarLevelKeys> ScalarLevels;
    std::vector<ClimateBlock2LevelKeys> Block2Levels;
};
}

#endif // !DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_TYPES_HPP
