#include "ClimateConstants.hpp"
#include "../descriptor/PlanetConstants.hpp"
#include "ClimateMath.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>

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
    constexpr int32_t k_DoubleLanes = 4;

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
}
}
