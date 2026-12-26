#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_CLIMATE_TYPES_HPP
#define DIAMOND_DOGS_PLANET_GEN_CLIMATE_TYPES_HPP
#include <array>
#include <cstdint>
#include <expected>
#include <string_view>
#include <vector>

namespace planet::climate
{
enum class ClimateError : uint8_t
{
    Invalid = 0,
    Success = 1,
    InvalidArguments,
    InvalidMesh,
    InvalidDimensions,
    DidNotConverge,
    NonFiniteResult,
    NotImplemented,
};

template<typename T>
using ClimateResult = std::expected<T, ClimateError>;

[[nodiscard]] std::string_view ToString(ClimateError error) noexcept;

enum class FidelityTier : uint8_t
{
    Invalid = 0,
    Fast = 1,
    Standard = 2,
    Deep = 3,
};

[[nodiscard]] std::string_view ToString(FidelityTier tier) noexcept;

enum class SpinMode : uint8_t
{
    Invalid = 0,
    Free = 1,
    LockedToStar = 2,
    LockedToPlanet = 3,
};

[[nodiscard]] std::string_view ToString(SpinMode spin) noexcept;

enum class BiosphereMode : uint8_t
{
    Invalid = 0,
    None = 1,
    Lichen = 2,
    Vascular = 3,
};

[[nodiscard]] std::string_view ToString(BiosphereMode biosphere) noexcept;

struct NonDimNumbers
{
    double ThermalRossbyRt{ 0.0 };
    double SupercriticalitySc{ 0.0 };
    double ShallowWaterG{ 0.0 };
    double WtgLambda{ 0.0 };
    double RossbyWavenumberK{ 0.0 };
    double WaveToRadRatio{ 0.0 };
    double RadToOrbRatio{ 0.0 };
};

struct ConservationLedger
{
    double NetTorque{ 0.0 };
    double HeatImbalanceWM2{ 0.0 };
    double WaterBalanceRelErr{ 0.0 };
    NonDimNumbers NonDim{};
};

struct GenotypeParams
{
    double S0{ 1360.0 };
    double YearDays{ 365.25 };
    double ObliquityDeg{ 23.45 };
    double Eccentricity{ 0.0 };
    double PerihelionDeg{ 0.0 };
    SpinMode Spin{ SpinMode::Free };
    double RotationRateRadS{ 7.292115e-5 };
    double MassEarths{ 1.0 };
    double RadiusKm{ 6371.0 };
    double HeatFlowWPerM2{ 0.09 };
    double SurfacePressurePa{ 101325.0 };
    double MolarMassGPerMol{ 28.97 };
    double GreenhouseA{ 203.3 };
    double OlrB{ 2.09 };
    double CO2Bar{ 4.0e-4 };
    double CH4Bar{ 0.0 };
    double StratosphericAerosolTau{ 0.0 };
    double MarineSulfateAlbedoDelta{ 0.0 };
    double LandAlbedo{ 0.24 };
    bool UseCustomLandAlbedo{ false };
    BiosphereMode Biosphere{ BiosphereMode::Vascular };
    double PlantAlbedo{ 0.16 };
    bool UseCustomPlantAlbedo{ false };
    double StarTemperatureK{ 5770.0 };
    double BaseDiffusivityWPerM2K{ 0.649 };
    double DryDiffusivityForMoistWPerM2K{ 0.24 };
    bool UseMoistD{ true };
    double RelHumidity{ 0.8 };
    bool TidalLock{ false };
    double SubstellarLonDeg{ 0.0 };
    double SubstellarLatDeg{ 0.0 };
    bool IceStartCold{ false };
    double SeaIceFreezeC{ -1.8 };
    double OceanMixedLayerM{ 75.0 };
    double LandHeatCapJPerM2K{ 1.06e7 };
    double ShallowLakeM{ 15.0 };
    double WaterInventoryScale{ 1.0 };
    double CondensationLengthKm{ 25.0 };
    double FalloutLengthKm{ 25.0 };
    double ContinentalityLengthKm{ 800.0 };
    double RainReachScale{ 1.0 };
    double LandRecyclingMax{ 0.65 };
    double RecycleScaleHeightKm{ 4.5 };
    double EddyMoistureDiffusivityM2S{ 8.0e5 };
    double StormTrackScale{ 1.0 };
    double HadleyWindScale{ 1.0 };
    FidelityTier Fidelity{ FidelityTier::Standard };
};

// Finite-volume spherical mesh on nested HEALPix stored in SoA layout.
// All per-cell arrays have length CellCount = 12 * 4^Order (multiple of 8 for Order >= 1).
struct SphereMeshFV
{
    uint32_t Order{ 0u };
    int32_t Nside{ 0 };
    int32_t CellCount{ 0 };
    double RadiusM{ 0.0 };
    double CellAreaM2{ 0.0 };
    double DxM{ 0.0 };
    int32_t RingCount{ 0 };

    std::vector<float> DirX;
    std::vector<float> DirY;
    std::vector<float> DirZ;
    std::vector<float> SinLat;
    std::vector<float> CosLat;
    std::vector<float> EastX;
    std::vector<float> EastY;
    std::vector<float> EastZ;
    std::vector<float> NorthX;
    std::vector<float> NorthY;
    std::vector<float> NorthZ;
    std::vector<int32_t> RingIndex;

    std::vector<float> RingSinLat;
    std::vector<int32_t> RingCellCount;

    std::array<std::vector<int32_t>, 4> EdgeNbr;
    std::array<std::vector<float>, 4> EdgeLenM;
    std::array<std::vector<float>, 4> EdgeDistM;
    std::array<std::vector<float>, 4> EdgeGeom;
    std::array<std::vector<float>, 4> EdgeNormX;
    std::array<std::vector<float>, 4> EdgeNormY;
    std::array<std::vector<float>, 4> EdgeNormZ;

    // Exact cotangent Laplace-Beltrami stencil on the cell-center dual triangle fan (7 or 8 neighbors).
    std::array<std::vector<int32_t>, 8> LapNbr;
    std::array<std::vector<float>, 8> LapGeom;
};

struct InsolationHarmonics
{
    int32_t RingCount{ 0 };
    int32_t SamplesPerYear{ 0 };
    double MeanInsolationQ{ 0.0 };
    double YearSeconds{ 0.0 };
    double OmegaOrbRadS{ 0.0 };

    std::vector<float> S0;
    std::vector<float> S1Re;
    std::vector<float> S1Im;
    std::vector<float> S2Re;
    std::vector<float> S2Im;

    // Row-major [ring * SamplesPerYear + sample], W m^-2.
    std::vector<float> DailyQ;

    // Per-cell insolation for tidal-lock mode, W m^-2. Empty when TidalLock is false.
    std::vector<float> TidalQ;
};

constexpr int32_t k_LfpmMonthCount = 12;

struct SolverParams
{
    double RelativeTolerance{ 1e-7 };
    int32_t MaxIterations{ 100 };
    int32_t CoarsestOrder{ 2 };
    int32_t PreSmoothSweeps{ 2 };
    int32_t PostSmoothSweeps{ 2 };
    int32_t CoarseSweeps{ 20 };
    double JacobiOmega{ 0.8 };
    bool UseWCycle{ false };
    int32_t IntraThreads{ 1 };
    bool VerboseStats{ false };
    bool ReuseHierarchy{ false };
    std::string_view Label{};
};

struct SolveStats
{
    ClimateError Status{ ClimateError::Invalid };
    int32_t Iterations{ 0 };
    double TrueRelResidual{ 0.0 };
    double SolveTimeMs{ 0.0 };
};

struct ClimateMask
{
    std::vector<float> ElevKm;
    std::vector<uint8_t> ConnectedOcean;
    std::vector<uint8_t> FloodedLake;
    // Optional per-cell G-star bare-rock clear-sky albedo (from continuum rock families; empty = uniform crustal default).
    std::vector<float> BareLandAlbedo;
    // Optional per-cell effective ice-free clear-sky land albedo after coupled biosphere feedback (empty = use bare).
    std::vector<float> LandAlbedoOverride;
    // Optional per-cell tall-canopy snow-masking factor in [0, 1] (0 = bare rock/tundra/lichen, 1 = dense forest).
    std::vector<float> CanopySnowMask;
};

struct OceanState
{
    std::vector<float> WindStressEast;
    std::vector<float> WindStressNorth;
    std::vector<float> EkmanEast;
    std::vector<float> EkmanNorth;
    std::vector<float> MassFluxEast;
    std::vector<float> MassFluxNorth;
    std::vector<float> UpwellingMS;
    std::vector<float> DeepTempC;
    std::vector<float> OceanHeatFluxWM2;
    std::vector<float> MeridionalOhtPW;
    double PeakMeridionalOhtPW{ 0.0 };
    double MocOhtPW{ 0.0 };
    double UpwellingMaxMDay{ 0.0 };
    double HeatFluxMeanWM2{ 0.0 };
    double MixedLayerDepthM{ 75.0 };
    double DeepLayerDepthM{ 225.0 };
};

struct WindState
{
    int32_t MonthCount{ 12 };
    double HadleyWidthDeg{ 30.0 };
    double HadleyAscentLatDeg{ 0.0 };
    int32_t BandCount{ 3 };
    std::vector<float> ItczLatDeg;
    std::vector<float> PressurePa;
    std::vector<float> WindEast;
    std::vector<float> WindNorth;
    std::vector<float> AnnualWindEast;
    std::vector<float> AnnualWindNorth;
    std::vector<float> AnnualSurfaceTauEast;
    std::vector<float> AnnualSurfaceTauNorth;
};

// The part of the surface wind that carries heat, see ComputeHeatWind.
struct HeatWind
{
    std::vector<float> East;
    std::vector<float> North;
};

struct ClimateStateM2
{
    uint32_t Order{ 0u };
    int32_t CellCount{ 0 };
    double DxKm{ 0.0 };
    double EffectiveDiffusivityD{ 0.0 };
    double BondAlbedo{ 0.0 };
    // Absorbed minus emitted heat after the last temperature solve. Transport must not add or remove heat.
    // Only the CPU solver sets it.
    double HeatImbalanceWM2{ 0.0 };
    ConservationLedger Ledger{};
    double SolveTimeMs{ 0.0 };
    int32_t PicardIterations{ 0 };

    std::vector<float> T0C;
    std::vector<float> T1Re;
    std::vector<float> T1Im;
    std::vector<float> T2Re;
    std::vector<float> T2Im;

    std::vector<float> TempMeanC;
    std::vector<float> TempSeaLevelC;
    std::vector<float> TempAmpC;
    std::vector<float> TempMonthlyC;
    std::vector<float> SeaIceFrac;
    std::vector<float> AlbedoMonthly;
    std::vector<float> CloudFracMean;
    std::vector<float> OlrMeanWM2;

    OceanState Ocean;
    WindState Winds;
};

struct MoistureState
{
    int32_t MonthCount{ 12 };
    double SolveTimeMs{ 0.0 };
    double WaterBalanceRelErr{ 0.0 };
    double MaxMonthlyWaterBalanceRelErr{ 0.0 };
    double MaxRelResidual{ 0.0 };
    double PrecipMeanMYr{ 0.0 };
    double PrecipBudgetMeanMYr{ 0.0 };
    double PrecipCapMeanMYr{ 0.0 };
    double PrecipLandMeanMYr{ 0.0 };
    double EvapOceanMeanMYr{ 0.0 };
    double WetShareLandMean{ 0.0 };
    std::array<double, 12> MonthlyWaterBalanceRelErr{};
    std::array<double, 12> MonthlyPrecipBudgetMYr{};
    std::array<double, 12> MonthlyPrecipCapMYr{};
    std::array<double, 12> MonthlyEvapScale{};

    // Row-major [month * CellCount + cell].
    std::vector<float> PrecipMonthlyMS;
    std::vector<float> EvapMonthlyMS;
    std::vector<float> VapourFluxMonthlyM2S;
    std::vector<float> CloudFluxMonthlyM2S;
    std::vector<float> StormTrackMonthly;
    std::vector<float> ConvectiveIndexMonthly;
    std::vector<float> CloudLowMonthly;
    std::vector<float> CloudMidMonthly;
    std::vector<float> CloudHighMonthly;

    // Physical annual and monthly exports without percentile clipping.
    std::vector<float> PrecipAnnualMYr;
    std::vector<float> PrecipMonthlyMYr;
    std::vector<float> EvapAnnualMYr;
    std::vector<float> PetAnnualMYr;
    std::vector<float> FloodRainShare;
    std::vector<float> SeasonalityIndex;
    std::vector<float> AridityIndex;
};

struct ClimateStateM3
{
    ClimateStateM2 Base;
    MoistureState Moisture;
};
}

#endif // !DIAMOND_DOGS_PLANET_GEN_CLIMATE_TYPES_HPP
