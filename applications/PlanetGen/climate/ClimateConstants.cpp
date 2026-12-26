#include "ClimateConstants.hpp"
#include "../descriptor/PlanetConstants.hpp"
#include "ClimateMath.hpp"
#include "ClimateTypes.hpp"
#include "d:/DiamondDogs/applications/PlanetGen/descriptor/PlanetDescriptor.hpp"
#include "d:/DiamondDogs/applications/PlanetGen/descriptor/Units.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>

namespace planet::climate
{
namespace
{
    constexpr double k_EarthGmM3S2 = 3.986004418e14;
    constexpr double k_UniversalGasConstant = 8.31446261815324;
    constexpr double k_StefanBoltzmann = 5.670374419e-8;
    constexpr double k_WaterMolarMassGPerMol = 18.01528;
    constexpr double k_DiatomicKappa = 2.0 / 7.0;
    constexpr double k_TriatomicCo2Kappa = 0.225;
    constexpr double k_PascalPerBar = 100000.0;
    constexpr double k_Lv = 2.5e6;
    constexpr double k_Rv = 461.5;
    constexpr double k_KelvinOffset = 273.15;
    constexpr double k_SecondsPerDay = 86400.0;
    constexpr double k_DefaultEarthGreenhouseA = 203.3;
    constexpr double k_NominalDeltaH = 0.20;
    constexpr double k_NominalDeltaV = 0.12;
    constexpr double k_NominalOpticalDepthIr = 1.0;
    constexpr double k_EadyGrowthFactor = 0.3098;
    constexpr double k_EarthOmega = 7.292115e-5;
    constexpr double k_EarthPressurePa = 101325.0;
    constexpr double k_EarthRadiusKm = 6371.0;
    constexpr double k_DegToRad = std::numbers::pi / 180.0;
    constexpr double k_Co2MolarMassGPerMol = 44.01;
    constexpr double k_KjlT0 = 300.0;
    constexpr double k_KjlGammaWv = 18.0;
    constexpr double k_KjlCosTheta = 0.6;
    constexpr double k_KjlRefPressurePa = 100000.0;
    constexpr double k_KjlE0StarPa = 3534.8;
    constexpr double k_KjlKappaCo2 = 500.0;
    constexpr double k_KjlNuCo2 = 667.5;
    constexpr double k_KjlLnuCo2 = 10.2;
    constexpr double k_KjlKappaRot = 165.0;
    constexpr double k_KjlNuRot = 150.0;
    constexpr double k_KjlLnuRot = 55.0;
    constexpr double k_KjlKappaVr = 15.0;
    constexpr double k_KjlNuVr = 1500.0;
    constexpr double k_KjlLnuVr = 38.0;
    constexpr double k_KjlKappaCnt = 3.0e-3;
    constexpr double k_KjlContinuumA = 7.0;
    constexpr double k_KjlTstrat = 200.0;
    constexpr double k_KjlCSurf = 0.8;
    constexpr double k_PlanckC1 = 3.741771852e-8;
    constexpr double k_PlanckC2 = 1.438776877;
    constexpr double k_FloorColdHighK = 250.0;
    constexpr double k_Co2SnowMaskScaleBar = 1.5;
    constexpr double k_HighCo2RefSnow = 0.72;
    constexpr double k_HighCo2RefSnowIce50 = 0.49;
    constexpr double k_HighCo2RefBlueIce = 0.26;
    constexpr double k_HighCo2RefOcean = 0.13;
    constexpr double k_ShieldsGStarLandAlbedo = 0.38829;
    constexpr double k_DefaultCrustLandAlbedo = 0.24;
    constexpr double k_CloudLwMaxWM2 = 48.0;
    constexpr double k_Ch4RefBar = 1.8e-6;
    constexpr double k_Ch4ForcingCoeff = 2.5;
    constexpr double k_AerosolSwDecay = 0.25;
    constexpr double k_AerosolLwMax = 6.0;
    constexpr double k_AerosolLwDecay = 0.5;
    constexpr double k_MgBaroclinicSpeedFactor = 0.35;
    constexpr double k_MinMgSpeedMS = 10.0;
    constexpr double k_MaxMgSpeedMS = 500.0;
    constexpr double k_DragOcean = 1.0e-3;
    constexpr double k_DragLand = 4.0e-3;
    constexpr double k_MinTauDragS = 0.05 * k_SecondsPerDay;
    constexpr double k_MaxTauDragS = 30.0 * k_SecondsPerDay;
    constexpr double k_MinTauRadS = 0.25 * k_SecondsPerDay;
    constexpr double k_MaxTauRadS = 365.0 * k_SecondsPerDay;
    constexpr double k_SunTemperatureK = 5770.0;
    constexpr double k_AlbedoIceSun = 0.58;
    constexpr double k_IceVisibleReflectance = 0.85;
    constexpr double k_IceInfraredReflectance = 0.25;
    constexpr int32_t k_BandCount = 24;
    constexpr int32_t k_DoubleLanes = 4;
    constexpr int32_t k_FloatLanes = 8;

    struct SpectralBand
    {
        float Nu;
        float Dnu;
        float C1Nu3Dnu;
        float C2Nu;
        float LnKappaCo2;
        float LnKappaH2o;
    };

    constexpr std::array<float, k_BandCount + 1> k_BandEdges
    {
        0.0f, 100.0f, 220.0f, 340.0f, 440.0f, 540.0f,
        570.0f, 595.0f, 620.0f, 645.0f, 690.0f, 715.0f, 740.0f, 765.0f, 795.0f,
        880.0f, 970.0f, 1060.0f, 1155.0f, 1250.0f,
        1400.0f, 1580.0f, 1780.0f, 2050.0f, 2500.0f,
    };

    struct ShieldsRow
    {
        double TempK;
        ShieldsClearSkyAlbedos Albedos;
    };

    // Shields et al. (2013) Table 2, clear-sky (Rayleigh ON), 60-degree zenith angle.
    constexpr std::array<ShieldsRow, 4> k_ShieldsTable
    {
        ShieldsRow{ 3400.0, { 0.51963, 0.30542, 0.09361, 0.07390, 0.37974 } },
        ShieldsRow{ 4600.0, { 0.74842, 0.49350, 0.24418, 0.11921, 0.38606 } },
        ShieldsRow{ 5770.0, { 0.79724, 0.54191, 0.29312, 0.14155, 0.38829 } },
        ShieldsRow{ 7200.0, { 0.84988, 0.60744, 0.37330, 0.19349, 0.40438 } },
    };

    SpinMode MapSpinKind(planet::SpinKind spin) noexcept;
    double DeriveMoistLapseRateKPerKm(double gravity,
                                      double rd,
                                      double cp,
                                      double pressure_pa,
                                      double temp_ref_k,
                                      double rel_humidity,
                                      double water_air_ratio) noexcept;
    void PopulateDerivedFields(ClimateConstants& io_cc) noexcept;
    double HorizontalSum(math::DoubleVector value) noexcept;
    const std::array<SpectralBand, k_BandCount>& GetSpectralBands() noexcept;
    double SmoothStep(double edge0, double edge1, double x) noexcept;
    math::FloatVector8 SmoothStepVec8(math::FloatVector8 edge0,
                                      math::FloatVector8 edge1,
                                      math::FloatVector8 x) noexcept;
    double EvaluateKjl23RawScalar(double temp_k, double gamma_lr, const RadiationParams& rad) noexcept;
    double VisibleShare(double star_temperature_k) noexcept;
    double IceReflectance(double star_temperature_k) noexcept;
}

ClimateConstants MakeClimateConstants(const planet::PlanetDescriptor& descriptor) noexcept
{
    const planet::PlanetConstants base = planet::MakePlanetConstants(descriptor);
    return MakeClimateConstants(base);
}

ClimateConstants MakeClimateConstants(const planet::PlanetConstants& base) noexcept
{
    ClimateConstants cc{};
    cc.FluxWPerM2 = std::max(base.SunlightWPerM2, 0.0);
    cc.StarTemperatureK = std::clamp(base.StarTemperatureK, 2000.0, 50000.0);
    cc.YearDays = std::max(base.YearSeconds / k_SecondsPerDay, 1.0e-3);
    cc.Eccentricity = std::clamp(base.Eccentricity, 0.0, 0.95);
    cc.PerihelionDeg = base.PerihelionDeg;
    cc.Spin = MapSpinKind(base.Spin);
    cc.RotationRateRadS = base.SpinRateRadPerS;
    cc.ObliquityDeg = std::clamp(base.ObliquityDeg, 0.0, 90.0);
    cc.MassEarths = std::max(base.MassKg / planet::k_EarthMassKg, 1.0e-5);
    cc.RadiusM = std::max(base.RadiusM, 10000.0);
    cc.HeatFlowWPerM2 = std::max(base.HeatFlowWPerM2, 0.0);
    cc.SurfacePressurePa = std::max(base.SurfacePressurePa, 100.0);
    cc.MolarMassGPerMol = std::clamp(base.AirMolarMassGPerMol, 2.0, 150.0);
    cc.ExtraGreenhouseWPerM2 = base.ExtraGreenhouseWPerM2;
    cc.CO2Bar = std::max(base.CarbonDioxideBar, 0.0);
    cc.CH4Bar = std::max(base.MethaneBar, 0.0);
    cc.StratosphericAerosolTau = std::max(base.StratosphericAerosolTau, 0.0);
    cc.MarineSulfateAlbedoDelta = base.MarineSulfateAlbedoDelta;
    cc.PlantRecycling = std::clamp(base.PlantRecycling, 0.0, 0.95);
    cc.SeaFreezingC = base.SeaFreezingC;
    cc.WarmSeaDepthM = std::max(base.WarmSeaDepthM, 0.0);
    cc.WaterEarthOceans = std::max(base.WaterEarthOceans, 0.0);
    cc.RelHumidity = 0.8;
    cc.Fidelity = FidelityTier::Standard;

    PopulateDerivedFields(cc);
    return cc;
}

ClimateConstants MakeClimateConstants(const GenotypeParams& legacy) noexcept
{
    ClimateConstants cc{};
    cc.FluxWPerM2 = std::max(legacy.S0, 0.0);
    cc.StarTemperatureK = std::clamp(legacy.StarTemperatureK, 2000.0, 50000.0);
    cc.YearDays = std::max(legacy.YearDays, 1.0e-3);
    cc.Eccentricity = std::clamp(legacy.Eccentricity, 0.0, 0.95);
    cc.PerihelionDeg = legacy.PerihelionDeg;

    if (legacy.Spin == SpinMode::LockedToPlanet)
    {
        cc.Spin = SpinMode::LockedToPlanet;
    }
    else if (legacy.Spin == SpinMode::LockedToStar || legacy.TidalLock)
    {
        cc.Spin = SpinMode::LockedToStar;
    }
    else
    {
        cc.Spin = SpinMode::Free;
    }

    cc.RotationRateRadS = legacy.RotationRateRadS;
    cc.ObliquityDeg = std::clamp(legacy.ObliquityDeg, 0.0, 90.0);
    cc.MassEarths = std::max(legacy.MassEarths, 1.0e-5);
    cc.RadiusM = std::max(legacy.RadiusKm, 10.0) * 1000.0;
    cc.HeatFlowWPerM2 = std::max(legacy.HeatFlowWPerM2, 0.0);
    cc.SurfacePressurePa = std::max(legacy.SurfacePressurePa, 100.0);
    cc.MolarMassGPerMol = std::clamp(legacy.MolarMassGPerMol, 2.0, 150.0);
    cc.ExtraGreenhouseWPerM2 = k_DefaultEarthGreenhouseA - legacy.GreenhouseA;
    cc.CO2Bar = std::max(legacy.CO2Bar, 0.0);
    cc.CH4Bar = std::max(legacy.CH4Bar, 0.0);
    cc.StratosphericAerosolTau = std::max(legacy.StratosphericAerosolTau, 0.0);
    cc.MarineSulfateAlbedoDelta = legacy.MarineSulfateAlbedoDelta;
    cc.PlantRecycling = std::clamp(legacy.LandRecyclingMax, 0.0, 0.95);
    cc.SeaFreezingC = legacy.SeaIceFreezeC;
    cc.WarmSeaDepthM = std::max(legacy.OceanMixedLayerM, 0.0);
    cc.WaterEarthOceans = std::max(legacy.WaterInventoryScale, 0.0);
    cc.RelHumidity = std::clamp(legacy.RelHumidity, 0.0, 1.0);
    cc.Fidelity = (legacy.Fidelity == FidelityTier::Invalid) ? FidelityTier::Standard : legacy.Fidelity;

    PopulateDerivedFields(cc);
    return cc;
}

void ApplyDescriptorToGenotypeParams(const planet::PlanetDescriptor& descriptor,
                                     GenotypeParams& io_params) noexcept
{
    const planet::PlanetConstants base = planet::MakePlanetConstants(descriptor);
    const SpinMode spin = MapSpinKind(base.Spin);

    io_params.S0 = base.SunlightWPerM2;
    io_params.StarTemperatureK = base.StarTemperatureK;
    io_params.YearDays = base.YearSeconds / k_SecondsPerDay;
    io_params.Eccentricity = base.Eccentricity;
    io_params.PerihelionDeg = base.PerihelionDeg;
    io_params.Spin = spin;
    io_params.TidalLock = (spin == SpinMode::LockedToStar);
    io_params.RotationRateRadS = base.SpinRateRadPerS;
    io_params.ObliquityDeg = base.ObliquityDeg;
    io_params.MassEarths = base.MassKg / planet::k_EarthMassKg;
    io_params.RadiusKm = base.RadiusKm;
    io_params.HeatFlowWPerM2 = base.HeatFlowWPerM2;
    io_params.SurfacePressurePa = base.SurfacePressurePa;
    io_params.MolarMassGPerMol = base.AirMolarMassGPerMol;
    io_params.GreenhouseA = k_DefaultEarthGreenhouseA - base.ExtraGreenhouseWPerM2;
    io_params.CO2Bar = base.CarbonDioxideBar;
    io_params.CH4Bar = base.MethaneBar;
    io_params.StratosphericAerosolTau = base.StratosphericAerosolTau;
    io_params.MarineSulfateAlbedoDelta = base.MarineSulfateAlbedoDelta;
    io_params.LandRecyclingMax = base.PlantRecycling;
    io_params.RainReachScale = descriptor.Art.RainReachScale;
    io_params.StormTrackScale = descriptor.Art.StormTrackScale;
    io_params.SeaIceFreezeC = base.SeaFreezingC;
    io_params.OceanMixedLayerM = base.WarmSeaDepthM;
    io_params.WaterInventoryScale = base.WaterEarthOceans;
}

ShieldsClearSkyAlbedos InterpolateShieldsClearSkyAlbedos(double star_temperature_k) noexcept
{
    if (star_temperature_k <= k_ShieldsTable.front().TempK)
    {
        return k_ShieldsTable.front().Albedos;
    }

    if (star_temperature_k >= k_ShieldsTable.back().TempK)
    {
        return k_ShieldsTable.back().Albedos;
    }

    for (size_t i = 0u; i + 1u < k_ShieldsTable.size(); ++i)
    {
        const ShieldsRow& lo = k_ShieldsTable[i];
        const ShieldsRow& hi = k_ShieldsTable[i + 1u];

        if (star_temperature_k <= hi.TempK)
        {
            const double t = (star_temperature_k - lo.TempK) / (hi.TempK - lo.TempK);
            const auto lerp = [t](double a, double b) noexcept
            {
                return a + t * (b - a);
            };

            return ShieldsClearSkyAlbedos
            {
                .Snow = lerp(lo.Albedos.Snow, hi.Albedos.Snow),
                .SnowIce50 = lerp(lo.Albedos.SnowIce50, hi.Albedos.SnowIce50),
                .BlueIce = lerp(lo.Albedos.BlueIce, hi.Albedos.BlueIce),
                .Ocean = lerp(lo.Albedos.Ocean, hi.Albedos.Ocean),
                .Land = lerp(lo.Albedos.Land, hi.Albedos.Land),
            };
        }
    }

    return k_ShieldsTable.back().Albedos;
}

NonDimNumbers ComputeNonDimNumbers(const ClimateConstants& constants,
                                   double delta_h,
                                   double delta_v) noexcept
{
    const double omega = std::max(std::abs(constants.RotationRateRadS), 1.0e-12);
    const double a = std::max(constants.RadiusM, 1.0e3);
    const double omegaA = omega * a;
    const double gH = constants.GravityMS2 * constants.ScaleHeightM;
    const double shallowWaterG = gH / (omegaA * omegaA);
    const double safeDeltaH = std::max(std::abs(delta_h), 0.0);
    const double safeDeltaV = std::max(std::abs(delta_v), 1.0e-3);
    const double waveTimeS = a / std::max(constants.GravityWaveSpeedMS, 1.0);

    return NonDimNumbers
    {
        .ThermalRossbyRt = shallowWaterG * safeDeltaH,
        .SupercriticalitySc = safeDeltaH / safeDeltaV,
        .ShallowWaterG = shallowWaterG,
        .WtgLambda = constants.GravityWaveSpeedMS / omegaA,
        .RossbyWavenumberK = std::sqrt(std::sqrt(std::max(gH, 0.0)) / (2.0 * omegaA)),
        .WaveToRadRatio = waveTimeS / std::max(constants.RadiativeTimescaleS, 1.0),
        .RadToOrbRatio = constants.RadiativeTimescaleS / std::max(constants.YearSeconds, 1.0),
    };
}

bool IsLockedToStar(SpinMode spin, bool legacy_tidal_lock) noexcept
{
    if (spin == SpinMode::LockedToPlanet)
    {
        return false;
    }

    return spin == SpinMode::LockedToStar || legacy_tidal_lock;
}

double ComputeGlobalNetTorque(const SphereMeshFV& mesh, std::span<const float> tau_east) noexcept
{
    const size_t n = static_cast<size_t>(mesh.CellCount);

    if (n == 0u || tau_east.size() != n || mesh.CosLat.size() != n)
    {
        return 0.0;
    }

    math::DoubleVector sum = math::DoubleVector::Zero();
    size_t i = 0u;

    for (; i + static_cast<size_t>(k_DoubleLanes) <= n; i += static_cast<size_t>(k_DoubleLanes))
    {
        const math::DoubleVector tau = math::DoubleVector::LoadFloat(tau_east.data() + i);
        const math::DoubleVector cosLat = math::DoubleVector::LoadFloat(mesh.CosLat.data() + i);
        sum = tau.MultiplyAdd(cosLat, sum);
    }

    double total = HorizontalSum(sum);

    for (; i < n; ++i)
    {
        total += static_cast<double>(tau_east[i]) * static_cast<double>(mesh.CosLat[i]);
    }

    return total / static_cast<double>(n);
}

namespace
{
    SpinMode MapSpinKind(planet::SpinKind spin) noexcept
    {
        switch (spin)
        {
        case planet::SpinKind::Free:
            return SpinMode::Free;
        case planet::SpinKind::LockedToStar:
            return SpinMode::LockedToStar;
        case planet::SpinKind::LockedToPlanet:
            return SpinMode::LockedToPlanet;
        case planet::SpinKind::Invalid:
            return SpinMode::Free;
        }

        return SpinMode::Free;
    }

    double DeriveMoistLapseRateKPerKm(double gravity,
                                      double rd,
                                      double cp,
                                      double pressure_pa,
                                      double temp_ref_k,
                                      double rel_humidity,
                                      double water_air_ratio) noexcept
    {
        const double dryLapseKPerKm = 1000.0 * (gravity / cp);
        const double midTempK = std::clamp(0.95 * temp_ref_k, 160.0, 400.0);
        const double midPressurePa = std::max(0.6 * pressure_pa, 100.0);
        const double qSat = SaturationSpecificHumidity(midTempK - k_KelvinOffset,
                                                       midPressurePa,
                                                       water_air_ratio);
        const double qEff = std::clamp(rel_humidity, 0.0, 1.0) * qSat;
        const double num = 1.0 + (k_Lv * qEff) / (rd * midTempK);
        const double den = 1.0 + (k_Lv * k_Lv * qEff) / (cp * k_Rv * midTempK * midTempK);
        const double moistRatio = std::clamp(num / std::max(den, 1.0), 0.35, 1.0);

        return dryLapseKPerKm * moistRatio;
    }

    void PopulateDerivedFields(ClimateConstants& io_cc) noexcept
    {
        io_cc.MeanInsolationQ = 0.25 * io_cc.FluxWPerM2;
        io_cc.EquilibriumTempK = (io_cc.MeanInsolationQ > 0.0)
            ? std::pow(io_cc.MeanInsolationQ / k_StefanBoltzmann, 0.25)
            : 150.0;
        io_cc.ReferenceTempK = std::clamp(io_cc.EquilibriumTempK, 120.0, 1000.0);
        io_cc.GravityMS2 = (k_EarthGmM3S2 * io_cc.MassEarths) / (io_cc.RadiusM * io_cc.RadiusM);
        io_cc.YearSeconds = io_cc.YearDays * k_SecondsPerDay;
        io_cc.MonthSeconds = io_cc.YearSeconds / 12.0;
        io_cc.OmegaOrbRadS = (2.0 * std::numbers::pi) / io_cc.YearSeconds;
        const double co2MassShare = std::clamp((io_cc.CO2Bar * k_PascalPerBar) / std::max(io_cc.SurfacePressurePa, 100.0),
                                               0.0,
                                               1.0);
        const double kappa = (1.0 - co2MassShare) * k_DiatomicKappa + co2MassShare * k_TriatomicCo2Kappa;
        io_cc.GasConstantRd = k_UniversalGasConstant / (io_cc.MolarMassGPerMol * 1.0e-3);
        io_cc.SpecificHeatCp = io_cc.GasConstantRd / kappa;
        io_cc.WaterAirMolarRatio = k_WaterMolarMassGPerMol / io_cc.MolarMassGPerMol;
        io_cc.ColumnAirMassKgM2 = io_cc.SurfacePressurePa / std::max(io_cc.GravityMS2, 1.0e-4);
        io_cc.RhoAirKgM3 = io_cc.SurfacePressurePa / (io_cc.GasConstantRd * io_cc.ReferenceTempK);
        io_cc.ScaleHeightM = (io_cc.GasConstantRd * io_cc.ReferenceTempK)
            / std::max(io_cc.GravityMS2, 1.0e-4);
        io_cc.DryLapseRateKPerKm = 1000.0 * (io_cc.GravityMS2 / io_cc.SpecificHeatCp);
        io_cc.LapseRateKPerKm = DeriveMoistLapseRateKPerKm(io_cc.GravityMS2,
                                                           io_cc.GasConstantRd,
                                                           io_cc.SpecificHeatCp,
                                                           io_cc.SurfacePressurePa,
                                                           io_cc.ReferenceTempK,
                                                           io_cc.RelHumidity,
                                                           io_cc.WaterAirMolarRatio);
        io_cc.GravityWaveSpeedMS = std::sqrt(kappa * io_cc.GasConstantRd * io_cc.ReferenceTempK);

        const double tRef3 = io_cc.ReferenceTempK * io_cc.ReferenceTempK * io_cc.ReferenceTempK;
        io_cc.RadiativeTimescaleS = (k_NominalOpticalDepthIr * io_cc.SpecificHeatCp * io_cc.SurfacePressurePa)
            / std::max(4.0 * io_cc.GravityMS2 * k_StefanBoltzmann * tRef3, 1.0e-12);

        const double dryLapseKPerM = io_cc.DryLapseRateKPerKm * 1.0e-3;
        const double moistLapseKPerM = io_cc.LapseRateKPerKm * 1.0e-3;
        const double stabilityKPerM = std::max(dryLapseKPerM - moistLapseKPerM, 0.15 * dryLapseKPerM);
        const double bruntVaisalaS = std::sqrt((io_cc.GravityMS2 / io_cc.ReferenceTempK) * stabilityKPerM);
        io_cc.EadyThermalWindCoeff = k_EadyGrowthFactor
            * (io_cc.GravityMS2 / std::max(bruntVaisalaS * io_cc.ReferenceTempK, 1.0e-6));

        io_cc.ClearSkyAlbedos = InterpolateShieldsClearSkyAlbedos(io_cc.StarTemperatureK);
        io_cc.NonDim = ComputeNonDimNumbers(io_cc, k_NominalDeltaH, k_NominalDeltaV);
    }

    double HorizontalSum(math::DoubleVector value) noexcept
    {
        std::array<double, k_DoubleLanes> lanes{};
        value.Store(lanes.data());
        return (lanes[0] + lanes[1]) + (lanes[2] + lanes[3]);
    }

    const std::array<SpectralBand, k_BandCount>& GetSpectralBands() noexcept
    {
        static const std::array<SpectralBand, k_BandCount> k_Bands = []() noexcept
        {
            std::array<SpectralBand, k_BandCount> bands{};

            for (int32_t k = 0; k < k_BandCount; ++k)
            {
                const size_t sk = static_cast<size_t>(k);
                const double lo = static_cast<double>(k_BandEdges[sk]);
                const double hi = static_cast<double>(k_BandEdges[sk + 1u]);
                const double nu = 0.5 * (lo + hi);
                const double dnu = hi - lo;
                const double kappaCo2 = k_KjlKappaCo2 * std::exp(-std::abs(nu - k_KjlNuCo2) / k_KjlLnuCo2);
                const double kappaH2o = k_KjlKappaRot * std::exp(-std::abs(nu - k_KjlNuRot) / k_KjlLnuRot)
                    + k_KjlKappaVr * std::exp(-std::abs(nu - k_KjlNuVr) / k_KjlLnuVr);

                bands[sk] = SpectralBand
                {
                    .Nu = static_cast<float>(nu),
                    .Dnu = static_cast<float>(dnu),
                    .C1Nu3Dnu = static_cast<float>(k_PlanckC1 * nu * nu * nu * dnu),
                    .C2Nu = static_cast<float>(k_PlanckC2 * nu),
                    .LnKappaCo2 = static_cast<float>(std::log(std::max(kappaCo2, 1.0e-30))),
                    .LnKappaH2o = static_cast<float>(std::log(std::max(kappaH2o, 1.0e-30))),
                };
            }

            return bands;
        }();

        return k_Bands;
    }

    double SmoothStep(double edge0, double edge1, double x) noexcept
    {
        const double denom = std::max(edge1 - edge0, 1.0e-12);
        const double t = std::clamp((x - edge0) / denom, 0.0, 1.0);
        return t * t * (3.0 - 2.0 * t);
    }

    math::FloatVector8 SmoothStepVec8(math::FloatVector8 edge0,
                                      math::FloatVector8 edge1,
                                      math::FloatVector8 x) noexcept
    {
        const math::FloatVector8 zero = math::FloatVector8::Zero();
        const math::FloatVector8 one = math::FloatVector8::Replicate(1.0f);
        const math::FloatVector8 two = math::FloatVector8::Replicate(2.0f);
        const math::FloatVector8 three = math::FloatVector8::Replicate(3.0f);
        const math::FloatVector8 invDenom = one / (edge1 - edge0).Max(math::FloatVector8::Replicate(1.0e-12f));
        const math::FloatVector8 t = ((x - edge0) * invDenom).Max(zero).Min(one);
        return (t * t) * (three - two * t);
    }

    double EvaluateKjl23RawScalar(double temp_k, double gamma_lr, const RadiationParams& rad) noexcept
    {
        const std::array<SpectralBand, k_BandCount>& bands = GetSpectralBands();
        const double safeGamma = std::max(gamma_lr, 1.0e-4);
        const double tauCo2Base = std::max(rad.TauCo2Scale * rad.Co2MassMixingRatio, 1.0e-30);
        const double lnTauCo2Base = std::log(tauCo2Base);
        const double denomH2o = 1.0 + k_KjlGammaWv * safeGamma;
        const double h2oExp = safeGamma / denomH2o;
        const double tauH2oRh = std::max(rad.TauH2oScale * rad.RelHumidity, 1.0e-30);
        const double lnH2oBase = std::log(denomH2o) - std::log(tauH2oRh);
        const double tsRatio = temp_k / k_KjlT0;
        const double tsH2oFactor = k_KjlT0 * std::pow(tsRatio, 1.0 / denomH2o);
        const double tauH2oTsBase = (tauH2oRh / denomH2o) * std::pow(tsRatio, k_KjlGammaWv);

        const double cntPower = 2.0 * k_KjlGammaWv - k_KjlContinuumA;
        const double cntDenom = std::max(rad.TauCntScale * rad.RelHumidity * rad.RelHumidity, 1.0e-12);
        const double cntArg = (cntPower * safeGamma) / cntDenom;
        const double tCnt = k_KjlT0 * std::pow(cntArg, 1.0 / cntPower);
        const double tauCntSfc = (cntDenom / (cntPower * safeGamma)) * std::pow(tsRatio, cntPower);
        const double tCap = std::min(temp_k, tCnt);

        double olr = 0.0;

        for (int32_t k = 0; k < k_BandCount; ++k)
        {
            const SpectralBand& band = bands[static_cast<size_t>(k)];
            const double lnTauCo2 = std::max(lnTauCo2Base + static_cast<double>(band.LnKappaCo2), 0.0);
            const double tCo2 = temp_k * std::exp(-0.5 * safeGamma * lnTauCo2);
            const double lnRatioH2o = lnH2oBase - static_cast<double>(band.LnKappaH2o);
            const double tH2o = tsH2oFactor * std::exp(h2oExp * lnRatioH2o);
            const double tAtm = std::max(k_KjlTstrat, std::min(tCap, std::min(tCo2, tH2o)));

            const double tauCo2Band = std::exp(std::min(lnTauCo2Base + static_cast<double>(band.LnKappaCo2), 20.0));
            const double tauH2oBand = tauH2oTsBase * std::exp(std::min(static_cast<double>(band.LnKappaH2o), 20.0));
            const double tauTot = std::min(tauCo2Band + tauH2oBand + tauCntSfc, 20.0);
            const double transGas = std::exp(-tauTot);
            const double tTrop = std::max(k_KjlTstrat, 0.85 * temp_k);

            const double xSfc = std::min(static_cast<double>(band.C2Nu) / temp_k, 60.0);
            const double xTrop = std::min(static_cast<double>(band.C2Nu) / tTrop, 60.0);
            const double xAtm = std::min(static_cast<double>(band.C2Nu) / tAtm, 60.0);
            const double fSfc = static_cast<double>(band.C1Nu3Dnu) / std::max(std::exp(xSfc) - 1.0, 1.0e-12);
            const double fTrop = static_cast<double>(band.C1Nu3Dnu) / std::max(std::exp(xTrop) - 1.0, 1.0e-12);
            const double fAtm = static_cast<double>(band.C1Nu3Dnu) / std::max(std::exp(xAtm) - 1.0, 1.0e-12);
            const double fWindow = k_KjlCSurf * fSfc + (1.0 - k_KjlCSurf) * fTrop;
            olr += transGas * fWindow + (1.0 - transGas) * fAtm;
        }

        return olr;
    }

    double VisibleShare(double star_temperature_k) noexcept
    {
        const double x = 14388.0 / std::max(star_temperature_k, 1000.0);
        double sum = 0.0;

        for (int32_t k = 1; k <= 5; ++k)
        {
            const double order = static_cast<double>(k);
            const double polynomial = x * x * x + 3.0 * x * x / order + 6.0 * x / (order * order)
                + 6.0 / (order * order * order);
            sum += std::exp(-order * x) * polynomial / order;
        }

        return sum * 15.0 / (std::numbers::pi * std::numbers::pi * std::numbers::pi * std::numbers::pi);
    }

    double IceReflectance(double star_temperature_k) noexcept
    {
        const double visible = VisibleShare(star_temperature_k);
        return visible * k_IceVisibleReflectance + (1.0 - visible) * k_IceInfraredReflectance;
    }
}

ShieldsClearSkyAlbedos ComputeMaskedShieldsAlbedos(double star_temperature_k,
                                                   double co2_bar,
                                                   bool use_custom_land,
                                                   double custom_land_albedo) noexcept
{
    const ShieldsClearSkyAlbedos base = InterpolateShieldsClearSkyAlbedos(star_temperature_k);
    const double mask = 1.0 - std::exp(-std::max(co2_bar, 0.0) / k_Co2SnowMaskScaleBar);

    ShieldsClearSkyAlbedos out{};
    out.Snow = base.Snow + mask * (k_HighCo2RefSnow - base.Snow);
    out.SnowIce50 = base.SnowIce50 + mask * (k_HighCo2RefSnowIce50 - base.SnowIce50);
    out.BlueIce = base.BlueIce + mask * (k_HighCo2RefBlueIce - base.BlueIce);
    out.Ocean = base.Ocean + mask * (k_HighCo2RefOcean - base.Ocean);
    out.Land = use_custom_land ? std::clamp(custom_land_albedo, 0.05, 0.85) : base.Land;
    return out;
}

double ComputeStarAdaptedPlantAlbedo(double star_temperature_k) noexcept
{
    constexpr std::array<double, 4> k_Temps{ 3400.0, 4600.0, 5770.0, 7200.0 };
    constexpr std::array<double, 4> k_Albedos{ 0.09, 0.12, 0.16, 0.21 };

    if (star_temperature_k <= k_Temps.front())
    {
        return k_Albedos.front();
    }

    if (star_temperature_k >= k_Temps.back())
    {
        return k_Albedos.back();
    }

    for (size_t i = 0u; i + 1u < k_Temps.size(); ++i)
    {
        if (star_temperature_k <= k_Temps[i + 1u])
        {
            const double t = (star_temperature_k - k_Temps[i]) / (k_Temps[i + 1u] - k_Temps[i]);
            return k_Albedos[i] + t * (k_Albedos[i + 1u] - k_Albedos[i]);
        }
    }

    return k_Albedos.back();
}

RadiationParams MakeRadiationParams(const ClimateConstants& pc,
                                    const GenotypeParams& params) noexcept
{
    RadiationParams rad{};
    rad.ClearSkyAlbedos = ComputeMaskedShieldsAlbedos(pc.StarTemperatureK,
                                                      pc.CO2Bar,
                                                      params.UseCustomLandAlbedo,
                                                      params.LandAlbedo);
    rad.StarLandScale = InterpolateShieldsClearSkyAlbedos(pc.StarTemperatureK).Land / k_ShieldsGStarLandAlbedo;

    if (!params.UseCustomLandAlbedo)
    {
        rad.ClearSkyAlbedos.Land = std::clamp(k_DefaultCrustLandAlbedo * rad.StarLandScale, 0.08, 0.85);
    }

    rad.SurfacePressurePa = std::max(pc.SurfacePressurePa, 100.0);
    rad.GravityMS2 = std::max(pc.GravityMS2, 0.1);
    rad.GasConstantRd = std::max(pc.GasConstantRd, 10.0);
    rad.SpecificHeatCp = std::max(pc.SpecificHeatCp, 100.0);
    rad.WaterAirMolarRatio = std::clamp(pc.WaterAirMolarRatio, 0.05, 4.0);
    rad.BulkGammaLr = std::clamp((pc.LapseRateKPerKm * 1.0e-3) * rad.GasConstantRd / rad.GravityMS2,
                                 0.05,
                                 rad.GasConstantRd / rad.SpecificHeatCp);
    rad.RelHumidity = std::clamp(pc.RelHumidity, 0.02, 1.0);

    const double co2Pa = std::max(pc.CO2Bar, 0.0) * k_PascalPerBar;
    const double co2Vmr = std::clamp(co2Pa / rad.SurfacePressurePa, 1.0e-8, 1.0);
    rad.Co2MassMixingRatio = std::clamp(co2Vmr * (k_Co2MolarMassGPerMol / pc.MolarMassGPerMol),
                                        1.0e-8,
                                        1.0);

    const double pBroad = rad.SurfacePressurePa / k_KjlRefPressurePa;
    const double gCos = rad.GravityMS2 * k_KjlCosTheta;
    rad.TauCo2Scale = (rad.SurfacePressurePa / (2.0 * gCos)) * pBroad;
    rad.TauH2oScale = ((k_KjlE0StarPa / gCos) * rad.WaterAirMolarRatio) * pBroad;
    rad.TauCntScale = (k_KjlKappaCnt * k_KjlE0StarPa / gCos) * rad.WaterAirMolarRatio;

    const double olr250 = EvaluateKjl23RawScalar(k_FloorColdHighK, rad.BulkGammaLr, rad);
    const double bb250 = k_StefanBoltzmann * k_FloorColdHighK * k_FloorColdHighK
        * k_FloorColdHighK * k_FloorColdHighK;
    rad.GreyFloorEmissivity = std::clamp(olr250 / std::max(bb250, 1.0), 0.35, 0.98);

    const double ch4Forcing = (pc.CH4Bar > 0.0)
        ? (k_Ch4ForcingCoeff * std::log(1.0 + pc.CH4Bar / k_Ch4RefBar))
        : 0.0;
    const double aeroLwForcing = (pc.StratosphericAerosolTau > 0.0)
        ? (k_AerosolLwMax * (1.0 - std::exp(-k_AerosolLwDecay * pc.StratosphericAerosolTau)))
        : 0.0;
    rad.ExtraLwForcingWM2 = pc.ExtraGreenhouseWPerM2 + ch4Forcing + aeroLwForcing;
    rad.AerosolSwTransmittance = std::exp(-k_AerosolSwDecay * std::max(pc.StratosphericAerosolTau, 0.0));
    rad.MarineSulfateAlbedoDelta = std::clamp(pc.MarineSulfateAlbedoDelta, -0.35, 0.45);
    rad.CloudLwMaxWM2 = k_CloudLwMaxWM2;
    rad.SlowRotatorCloudDeck = SmoothStep(0.70, 1.75, pc.NonDim.RossbyWavenumberK);
    rad.SeaIceFreezeC = pc.SeaFreezingC;
    rad.LandFreezeC = 0.0;
    rad.InvMaxTidalQ = 1.0 / std::max(4.0 * pc.MeanInsolationQ, 1.0);
    rad.ObliquityRad = pc.ObliquityDeg * k_DegToRad;
    rad.LapseRateKPerKm = pc.LapseRateKPerKm;
    rad.ScaleHeightKm = std::max(pc.ScaleHeightM * 1.0e-3, 0.1);
    rad.LockedToStar = (pc.Spin == SpinMode::LockedToStar);

    return rad;
}

void ResolveCellSurfaceProps(const ClimateMask& mask,
                             const RadiationParams& rad,
                             bool use_custom_land,
                             std::span<float> out_land_albedo,
                             std::span<float> out_canopy_snow_mask) noexcept
{
    const size_t n = out_land_albedo.size();
    const bool hasOverride = (mask.LandAlbedoOverride.size() == n);
    const bool hasBare = (!use_custom_land) && (mask.BareLandAlbedo.size() == n);
    const bool hasCanopy = (mask.CanopySnowMask.size() == n);
    const float defaultLand = static_cast<float>(rad.ClearSkyAlbedos.Land);
    const float starScale = static_cast<float>(rad.StarLandScale);
    const math::FloatVector8 vDefault = math::FloatVector8::Replicate(defaultLand);
    const math::FloatVector8 vStarScale = math::FloatVector8::Replicate(starScale);
    const math::FloatVector8 vAlbLo = math::FloatVector8::Replicate(0.05f);
    const math::FloatVector8 vAlbHi = math::FloatVector8::Replicate(0.85f);
    const math::FloatVector8 vZero = math::FloatVector8::Zero();
    const math::FloatVector8 vOne = math::FloatVector8::Replicate(1.0f);

    for (size_t next = 0u; next < n; next += static_cast<size_t>(k_FloatLanes))
    {
        const size_t i = (n >= static_cast<size_t>(k_FloatLanes))
            ? std::min(next, n - static_cast<size_t>(k_FloatLanes))
            : 0u;

        if (n < static_cast<size_t>(k_FloatLanes))
        {
            for (size_t j = 0u; j < n; ++j)
            {
                const float landAlb = hasOverride
                    ? std::clamp(mask.LandAlbedoOverride[j], 0.05f, 0.85f)
                    : (hasBare ? std::clamp(mask.BareLandAlbedo[j] * starScale, 0.05f, 0.85f) : defaultLand);
                out_land_albedo[j] = landAlb;
                out_canopy_snow_mask[j] = hasCanopy ? std::clamp(mask.CanopySnowMask[j], 0.0f, 1.0f) : 0.0f;
            }

            return;
        }

        math::FloatVector8 landAlb = vDefault;

        if (hasOverride)
        {
            landAlb = math::FloatVector8::Load(mask.LandAlbedoOverride.data() + i).Max(vAlbLo).Min(vAlbHi);
        }
        else if (hasBare)
        {
            landAlb = (math::FloatVector8::Load(mask.BareLandAlbedo.data() + i) * vStarScale)
                .Max(vAlbLo)
                .Min(vAlbHi);
        }

        const math::FloatVector8 canopyMask = hasCanopy
            ? math::FloatVector8::Load(mask.CanopySnowMask.data() + i).Max(vZero).Min(vOne)
            : vZero;

        landAlb.Store(out_land_albedo.data() + i);
        canopyMask.Store(out_canopy_snow_mask.data() + i);
    }
}

ClimateMask BuildCoupledBiosphereMask(const ClimateMask& base_mask,
                                      const ClimateStateM3& pass1_state,
                                      const RadiationParams& rad,
                                      const GenotypeParams& params)
{
    ClimateMask out = base_mask;
    const size_t n = base_mask.ConnectedOcean.size();

    if (n == 0u
        || pass1_state.Base.TempMeanC.size() != n
        || pass1_state.Moisture.AridityIndex.size() != n)
    {
        return out;
    }

    out.LandAlbedoOverride.resize(n);
    out.CanopySnowMask.resize(n);

    ClimateMask bareOnly = base_mask;
    bareOnly.LandAlbedoOverride.clear();
    bareOnly.CanopySnowMask.clear();
    ResolveCellSurfaceProps(bareOnly, rad, params.UseCustomLandAlbedo, out.LandAlbedoOverride, out.CanopySnowMask);

    if (params.Biosphere == BiosphereMode::None)
    {
        return out;
    }

    const double plantAlbScalar = params.UseCustomPlantAlbedo
        ? std::clamp(params.PlantAlbedo, 0.04, 0.50)
        : ComputeStarAdaptedPlantAlbedo(params.StarTemperatureK);
    const math::FloatVector8 vPlantAlb = math::FloatVector8::Replicate(static_cast<float>(plantAlbScalar));
    const math::FloatVector8 vZero = math::FloatVector8::Zero();
    const math::FloatVector8 vOne = math::FloatVector8::Replicate(1.0f);
    const math::FloatVector8 vAlbLo = math::FloatVector8::Replicate(0.05f);
    const math::FloatVector8 vAlbHi = math::FloatVector8::Replicate(0.85f);

    const bool isLichen = (params.Biosphere == BiosphereMode::Lichen);
    const math::FloatVector8 vTempLo = math::FloatVector8::Replicate(isLichen ? -6.0f : -4.0f);
    const math::FloatVector8 vTempHi = math::FloatVector8::Replicate(isLichen ? 8.0f : 12.0f);
    const math::FloatVector8 vAiLo = math::FloatVector8::Replicate(isLichen ? 0.10f : 0.12f);
    const math::FloatVector8 vAiHi = math::FloatVector8::Replicate(isLichen ? 0.45f : 0.75f);
    const math::FloatVector8 vMaxCover = math::FloatVector8::Replicate(isLichen ? 0.35f : 1.0f);
    const math::FloatVector8 vTreeAiLo = math::FloatVector8::Replicate(0.30f);
    const math::FloatVector8 vTreeAiHi = math::FloatVector8::Replicate(0.75f);

    for (size_t next = 0u; next < n; next += static_cast<size_t>(k_FloatLanes))
    {
        const size_t i = std::min(next, n - static_cast<size_t>(k_FloatLanes));
        const math::FloatVector8 bareAlb = math::FloatVector8::Load(out.LandAlbedoOverride.data() + i);
        const math::FloatVector8 tC = math::FloatVector8::Load(pass1_state.Base.TempMeanC.data() + i);
        const math::FloatVector8 ai = math::FloatVector8::Load(pass1_state.Moisture.AridityIndex.data() + i);

        const math::FloatVector8 wTemp = SmoothStepVec8(vTempLo, vTempHi, tC);
        const math::FloatVector8 wMoist = SmoothStepVec8(vAiLo, vAiHi, ai);
        const math::FloatVector8 fVeg = (vMaxCover * wTemp * wMoist).Max(vZero).Min(vOne);
        const math::FloatVector8 effAlb = (bareAlb + fVeg * (vPlantAlb - bareAlb)).Max(vAlbLo).Min(vAlbHi);
        const math::FloatVector8 snowMask = isLichen
            ? vZero
            : (fVeg * SmoothStepVec8(vTreeAiLo, vTreeAiHi, ai)).Max(vZero).Min(vOne);

        effAlb.Store(out.LandAlbedoOverride.data() + i);
        snowMask.Store(out.CanopySnowMask.data() + i);
    }

    return out;
}

MatsunoGillParams ComputeMatsunoGillParams(const ClimateConstants& constants) noexcept
{
    const double cEff = std::clamp(k_MgBaroclinicSpeedFactor * constants.GravityWaveSpeedMS,
                                   k_MinMgSpeedMS,
                                   k_MaxMgSpeedMS);
    const double scaleH = std::max(constants.ScaleHeightM, 100.0);
    const double tauDragOcean = std::clamp(scaleH / (k_DragOcean * cEff), k_MinTauDragS, k_MaxTauDragS);
    const double tauDragLand = std::clamp(scaleH / (k_DragLand * cEff), k_MinTauDragS, k_MaxTauDragS);
    const double tauRad = std::clamp(constants.RadiativeTimescaleS, k_MinTauRadS, k_MaxTauRadS);

    return MatsunoGillParams
    {
        .CEffMS = cEff,
        .C2TauRadM2 = cEff * cEff * tauRad,
        .AlphaOceanS = 1.0 / tauDragOcean,
        .AlphaLandS = 1.0 / tauDragLand,
        .TauRadS = tauRad,
    };
}

double ComputeIceAlbedo(double star_temperature_k) noexcept
{
    return k_AlbedoIceSun * (IceReflectance(star_temperature_k) / IceReflectance(k_SunTemperatureK));
}

double ComputeEffectiveDiffusivityD(const GenotypeParams& params, double t0_mean_c) noexcept
{
    const ClimateConstants pc = MakeClimateConstants(params);
    const double pRatio = std::max(params.SurfacePressurePa, 100.0) / k_EarthPressurePa;
    const double oRatio = std::max(std::abs(params.RotationRateRadS), 1.0e-12) / k_EarthOmega;
    const double rRatio = std::max(params.RadiusKm, 100.0) / k_EarthRadiusKm;
    const double scale = std::pow(pRatio, 0.4) * std::pow(oRatio, -0.8) * std::pow(rRatio, -1.2);
    const double cap = 1.44 * std::max(params.OlrB, 0.1);

    double dVal = params.UseMoistD ? params.DryDiffusivityForMoistWPerM2K : params.BaseDiffusivityWPerM2K;

    if (params.UseMoistD)
    {
        const double tempK = std::clamp(t0_mean_c + k_KelvinOffset, 200.0, 360.0);
        const double dqDt = DqStarDT(tempK, pc.SurfacePressurePa, pc.WaterAirMolarRatio);
        const double moistFactor = (k_Lv * params.RelHumidity / pc.SpecificHeatCp) * dqDt;
        dVal *= (1.0 + std::max(0.0, moistFactor));
    }

    return std::clamp(dVal * scale, 0.05, cap);
}
}
