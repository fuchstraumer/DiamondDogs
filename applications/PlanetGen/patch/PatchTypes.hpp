#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_PATCH_TYPES_HPP
#define DIAMOND_DOGS_PLANET_GEN_PATCH_TYPES_HPP
#include "FoldFields.hpp"
#include "PlanetDescriptor.hpp"
#include "TerraneStrata.hpp"
#include "TerraneWeld.hpp"
#include "VolcanoSites.hpp"
#include <cstdint>
#include <expected>
#include <optional>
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
        // Empty when the run did not store its planet. The planet is then Earth.
        std::optional<PlanetDescriptor> Planet;
        double PlanetRadiusKm{ k_EarthRadiusM / 1000.0 };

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
        // the divergence of the crust velocity: below zero the crust is squeezed
        std::vector<float> VelDivPerMy;
        std::vector<float> VolcKm;
        std::vector<float> VolcGrowthKmMy;
        // VolcanoSource of each cell, and the time of its last eruption
        std::vector<float> VolcSource;
        std::vector<float> LastEruptionMy;
        std::vector<float> LipKm;
        std::vector<float> BasinFillKm;
        std::vector<float> ExhumationKm;
        std::vector<float> PeakDamage;
        std::vector<float> TerraneId;
        // by terrane id; empty when the run has no ids
        std::vector<TerranePast> TerranePasts;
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
        // how much softer the crushed rock of a seam between two terranes is (0 = off)
        double SeamSoftness{ 1.0 };
    };

    struct ConnectedOceanStats
    {
        int32_t TotalBelowSeaCells{ 0 };
        int32_t ConnectedOceanCells{ 0 };
        int32_t EnclosedBasinCells{ 0 };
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
        // the planet of the run, for the erosion
        std::optional<PlanetDescriptor> Planet;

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
        // how fast the crust is squeezed together, 0 where it stretches
        std::vector<float> SqueezePerMy;
        std::vector<float> ExhumationKm;
        std::vector<float> BasinFillKm;
        std::vector<float> VolcKm;
        std::vector<float> VolcGrowthKmMy;
        std::vector<float> LipKm;
        std::vector<float> TerraneId;
        // the layered cover on the basement at the start, in metres
        std::vector<float> CoverM;

        // Sampled rock family weights (Width * Height * RockFamilyCount)
        int32_t RockFamilyCount{ 0 };
        std::vector<std::string> RockFamilyNames;
        std::vector<float> RockFamilyWeights;

        ConnectedOceanStats L0OceanStats{};
        TerraneWeldStats TerraneStats{};
        int32_t RimPixels{ 0 };
        ConnectedOceanStats PatchOceanStats{};
        // sorted by terrane id
        std::vector<TerraneStack> Strata;
        FoldFields Folds;
        // those whose lava can reach the patch
        std::vector<PatchEruption> Eruptions;
    };
}

#endif // !DIAMOND_DOGS_PLANET_GEN_PATCH_TYPES_HPP
