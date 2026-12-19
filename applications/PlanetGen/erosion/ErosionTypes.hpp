#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_TYPES_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_TYPES_HPP
#include "LoomKeys.hpp"
#include "geo/Strata.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace planet::erosion
{
    constexpr uint32_t k_FlagUseStrata = 1u;
    constexpr uint32_t k_FlagExactArea = 2u;
    constexpr float k_LandSentinel = -1.0e30f;
    constexpr uint64_t k_TimeoutNs = 10'000'000'000ull;

    enum class AreaMode : uint8_t
    {
        Invalid = 0,
        Jacobi = 1,
        Exact = 2,
    };

    // Exact std140 layout matching ErosionUniforms in Erosion/Bindings.slang.
    struct UniformsHost
    {
        uint32_t Width;
        uint32_t Height;
        uint32_t CellCount;
        uint32_t Flags;

        float DxM;
        float InvDxM;
        float CellAreaM2;
        float DtYr;

        float BaseK;
        float StreamM;
        float StreamN;
        float BaseDiffusivity;

        float DefaultTalusTan;
        float DefaultScreeTan;
        float TalusRelax;
        float DepositionG;

        float FillEpsM;
        float SeaLevelOffsetM;
        float UpliftScale;
        float PrecipScale;

        float OriginXM;
        float OriginYM;
        uint32_t FillLdsIters;
        uint32_t AreaLdsIters;

        float MfdExponent;
        uint32_t StreamLdsIters;
        float DiffuseDtYr;
        float MaxDevM;

        float CoastalStrength;
        float WindX;
        float WindY;
        float CoastalPad;

        float SeaSwingM;
        float SeaPeriodYr;
        float StepDtYr;
        float SwingPad;

        float GlacialStrength;
        float SeaLevelTempC;
        float GlacialPad0;
        float GlacialPad1;
    };

    static_assert(sizeof(UniformsHost) == 160u);

    struct RunOptions
    {
        std::filesystem::path PatchDir;
        std::filesystem::path OutputDir;
        std::optional<std::filesystem::path> StrataModelPath;
        int32_t Steps;
        double DtYr;
        AreaMode AreaSolver;
        int32_t FillPasses;
        int32_t FillLdsIters;
        int32_t AreaPasses;
        int32_t AreaLdsIters;
        int32_t StreamPasses;
        int32_t StreamLdsIters;
        double MfdExponent;
        double PerturbM;
        double BaseK;
        double StreamM;
        double StreamN;
        double BaseDiffusivity;
        double DefaultTalusDeg;
        double DefaultScreeDeg;
        double TalusRelax;
        double DepositionG;
        double FillEpsM;
        double SeaLevelOffsetM;
        double SeaSwingM;
        double SeaPeriodYr;
        double ShelfFillM;
        double CoastalStrength;
        double WindX;
        double WindY;
        bool HasWindOverride;
        double GlacialStrength;
        double SeaLevelTempC;
        bool HasTempOverride;
        double UpliftScale;
        double PrecipScale;
        double MaxDevM;
        int32_t CascadeLevels;
        double RoiCenterX;
        double RoiCenterY;
        double FinePerturbM;
        double FineUOctave;
        bool ValidationFull;
    };

    struct PatchData
    {
        int32_t Width;
        int32_t Height;
        double DxM;
        double OriginXM;
        double OriginYM;
        double WindX;
        double WindY;
        double SeaLevelTempC;
        std::vector<float> StartH;
        std::vector<float> InitialSediment;
        std::vector<float> InitialWear;
        std::vector<float> CoarseRefH;
        std::vector<float> SeafloorH;
        std::vector<float> UpliftRate;
        std::vector<float> KMult;
        std::vector<float> Precip;
        std::vector<float> OceanBase;
        std::vector<float> EdgeInflow;
        std::vector<float> FoldStrikeEast;
        std::vector<float> FoldStrikeNorth;
        std::vector<float> BandStrength;
        std::vector<float> FoldWavelengthKm;
        std::vector<float> OctaveWave;
        bool HasStrata;
        geo::StrataGpuModel StrataGpu;
    };

    struct GraphConfig
    {
        int32_t Width;
        int32_t Height;
        int32_t CellCount;
        AreaMode AreaSolver;
        int32_t FillPasses;
        int32_t AreaPasses;
        int32_t StreamPasses;
        int32_t DiffuseSubsteps;
        int32_t CoastalPasses;
        int32_t GlacialPasses;
    };

    namespace Keys
    {
        constexpr loom::ResourceKey<loom::Buffer> Uniforms{ "Erosion.Uniforms" };
        constexpr loom::ResourceKey<loom::Buffer> StrataModel{ "Erosion.StrataModel" };
        constexpr loom::ResourceKey<loom::Buffer> UpliftRate{ "Erosion.UpliftRate" };
        constexpr loom::ResourceKey<loom::Buffer> KMult{ "Erosion.KMult" };
        constexpr loom::ResourceKey<loom::Buffer> Precip{ "Erosion.Precip" };
        constexpr loom::ResourceKey<loom::Buffer> OceanBase{ "Erosion.OceanBase" };
        constexpr loom::ResourceKey<loom::Buffer> EdgeInflow{ "Erosion.EdgeInflow" };
        constexpr loom::ResourceKey<loom::Buffer> CoarseRefH{ "Erosion.CoarseRefH" };

        constexpr loom::ResourceKey<loom::Buffer> BedrockH{ "Erosion.BedrockH" };
        constexpr loom::ResourceKey<loom::Buffer> BedrockB{ "Erosion.BedrockB" };
        constexpr loom::ResourceKey<loom::Buffer> SedimentH{ "Erosion.SedimentH" };
        constexpr loom::ResourceKey<loom::Buffer> SedimentB{ "Erosion.SedimentB" };
        constexpr loom::ResourceKey<loom::Buffer> IceH{ "Erosion.IceH" };
        constexpr loom::ResourceKey<loom::Buffer> IceB{ "Erosion.IceB" };
        constexpr loom::ResourceKey<loom::Buffer> WearH{ "Erosion.WearH" };
        constexpr loom::ResourceKey<loom::Buffer> SedProvenance{ "Erosion.SedProvenance" };
        constexpr loom::ResourceKey<loom::Buffer> TransportDist{ "Erosion.TransportDist" };

        constexpr loom::ResourceKey<loom::Buffer> WaterH{ "Erosion.WaterH" };
        constexpr loom::ResourceKey<loom::Buffer> WaterB{ "Erosion.WaterB" };
        constexpr loom::ResourceKey<loom::Buffer> DrainArea{ "Erosion.DrainArea" };
        constexpr loom::ResourceKey<loom::Buffer> DrainAreaB{ "Erosion.DrainAreaB" };
        constexpr loom::ResourceKey<loom::Buffer> Ready{ "Erosion.Ready" };

        constexpr loom::ResourceKey<loom::Buffer> TotalH{ "Erosion.TotalH" };
        constexpr loom::ResourceKey<loom::Buffer> Receiver{ "Erosion.Receiver" };
        constexpr loom::ResourceKey<loom::Buffer> MfdWeights{ "Erosion.MfdWeights" };
        constexpr loom::ResourceKey<loom::Buffer> StreamH{ "Erosion.StreamH" };
        constexpr loom::ResourceKey<loom::Buffer> RockProps{ "Erosion.RockProps" };
        constexpr loom::ResourceKey<loom::Buffer> RockLayer{ "Erosion.RockLayer" };
        constexpr loom::ResourceKey<loom::Buffer> StepState{ "Erosion.StepState" };

        constexpr loom::SequenceKey MainSequence{ "Erosion.MainSequence" };
        constexpr loom::PassGroupKey StepGroup{ "Erosion.StepGroup" };
    }
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_TYPES_HPP
