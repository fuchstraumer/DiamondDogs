#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_PATCH_TYPES_HPP
#define DIAMOND_DOGS_PLANET_GEN_PATCH_TYPES_HPP
#include "TerraneWeld.hpp"
#include "geo/Strata.hpp"
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace planet::patch
{
    enum class PatchError : uint8_t
    {
        Invalid = 0,
        Success = 1,
        IoError,
        InvalidMetadata,
        InvalidFrame,
        InvalidDimensions,
        MissingField,
        InvalidArguments,
    };

    template<typename T>
    using PatchResult = std::expected<T, PatchError>;

    [[nodiscard]] std::string_view ToString(PatchError error) noexcept;

    struct ContinuumFrameData
    {
        uint32_t Order{ 0u };
        int32_t CellCount{ 0 };
        int32_t FrameIndex{ 0 };
        double TimeMy{ 0.0 };
        double DtMy{ 1.0 };
        double SeaLevelKm{ 0.0 };
        double CellKm{ 0.0 };

        // Per-cell L0 fields (length = CellCount, nested HEALPix order)
        std::vector<float> ElevationAboveSeaKm;
        std::vector<float> UpliftMmYr;
        std::vector<float> ThicknessKm;
        std::vector<float> KMult;
        std::vector<uint8_t> ConnectedOcean;

        // Optional per-cell fields (empty when absent in capture)
        std::vector<float> FoldShortening;
        // 3 floats per cell (x, y, z unit tangent strike)
        std::vector<float> FoldStrikeXyz;
        // RockFamilyCount floats per cell
        int32_t RockFamilyCount{ 0 };
        std::vector<std::string> RockFamilyNames;
        std::vector<float> RockFamilyWeights;
        std::vector<float> EdotPerMy;
        std::vector<float> VolcKm;
        std::vector<float> VolcGrowthKmMy;
        std::vector<float> LipKm;
        std::vector<float> BasinFillKm;
        std::vector<float> ExhumationKm;
        std::vector<float> TerraneId;
        // How far a cell lies below the lowest way to the ocean
        std::vector<float> DepressionDepthKm;
    };

    struct PatchGridSpec
    {
        double CenterLatDeg{ 0.0 };
        double CenterLonDeg{ 0.0 };
        double SizeKm{ 640.0 };
        int32_t InnerPx{ 512 };
        int32_t MarginPx{ 128 };
        double InflowContext{ 2.5 };
        bool UseL0ConnectedOcean{ true };
        bool KeepEnclosedOcean{ false };
        bool EmitStrata{ true };
        // smaller pieces of a terrane join their neighbour (0 = off)
        double MinTerraneKm2{ 6500.0 };
    };

    struct ConnectedOceanStats
    {
        int32_t TotalBelowSeaCells{ 0 };
        int32_t ConnectedOceanCells{ 0 };
        int32_t EnclosedBasinCells{ 0 };
    };

    struct PatchStrataModel
    {
        bool Valid{ false };
        int32_t DominantFamily{ 2 };
        geo::StrataParams Params{};
        geo::StrataStack Stack{};
        std::vector<std::string> LayerNames;
        std::string BasementName;
    };

    struct PatchGrid2D
    {
        int32_t Width{ 0 };
        int32_t Height{ 0 };
        int32_t MarginPx{ 0 };
        double DxM{ 1000.0 };
        double OriginXM{ 0.0 };
        double OriginYM{ 0.0 };
        double CenterLatDeg{ 0.0 };
        double CenterLonDeg{ 0.0 };
        double TimeMy{ 0.0 };
        double WindX{ 1.0 };
        double WindY{ 0.0 };
        double SeaLevelTempC{ 15.0 };

        // Core 2D fields (row-major, row 0 = north, col 0 = west, length = Width * Height)
        std::vector<float> StartM;
        std::vector<float> UMPerYr;
        std::vector<float> KMult;
        std::vector<float> Ocean;
        std::vector<float> EdgeInflowM2;
        std::vector<float> Precip;
        std::vector<float> LatDeg;
        std::vector<float> LonDeg;

        // L0-derived structure & lithology fields
        std::vector<float> FoldShortening;
        std::vector<float> FoldCoherence;
        std::vector<float> FoldStrikeEast;
        std::vector<float> FoldStrikeNorth;
        std::vector<float> BandStrength;
        std::vector<float> FoldWavelengthKm;
        std::vector<float> EdotPerMy;
        std::vector<float> ExhumationKm;
        std::vector<float> BasinFillKm;
        std::vector<float> VolcKm;
        std::vector<float> VolcGrowthKmMy;
        std::vector<float> LipKm;
        std::vector<float> TerraneId;

        // Sampled rock family weights (Width * Height * RockFamilyCount)
        int32_t RockFamilyCount{ 0 };
        std::vector<std::string> RockFamilyNames;
        std::vector<float> RockFamilyWeights;

        ConnectedOceanStats L0OceanStats{};
        TerraneWeldStats TerraneStats{};
        int32_t RimPixels{ 0 };
        ConnectedOceanStats PatchOceanStats{};
        PatchStrataModel Strata{};
    };
}

#endif // !DIAMOND_DOGS_PLANET_GEN_PATCH_TYPES_HPP
