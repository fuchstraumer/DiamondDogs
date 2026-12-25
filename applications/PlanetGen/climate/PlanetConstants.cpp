#include "PlanetConstants.hpp"
#include "../descriptor/PlanetDescriptor.hpp"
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
    constexpr double k_Lv = 2.5e6;
    constexpr double k_Rv = 461.5;
    constexpr double k_KelvinOffset = 273.15;
    constexpr double k_SecondsPerDay = 86400.0;
    constexpr double k_SecondsPerHour = 3600.0;
    constexpr double k_DefaultEarthGreenhouseA = 203.3;
    constexpr double k_DefaultCo2Bar = 4.0e-4;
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

    template<typename WaterT>
    void ReadOptionalWaterFields(const WaterT& water, PlanetConstants& io_pc) noexcept
    {
        if constexpr (requires { water.CO2Bar; })
        {
            io_pc.CO2Bar = std::max(water.CO2Bar, 0.0);
        }

        if constexpr (requires { water.CH4Bar; })
        {
            io_pc.CH4Bar = std::max(water.CH4Bar, 0.0);
        }

        if constexpr (requires { water.StratosphericAerosolTau; })
        {
            io_pc.StratosphericAerosolTau = std::max(water.StratosphericAerosolTau, 0.0);
        }

        if constexpr (requires { water.MarineSulfateAlbedoDelta; })
        {
            io_pc.MarineSulfateAlbedoDelta = water.MarineSulfateAlbedoDelta;
        }
    }
    double DeriveMoistLapseRateKPerKm(double gravity,
                                      double rd,
                                      double cp,
                                      double pressure_pa,
                                      double temp_ref_k,
                                      double rel_humidity,
                                      double water_air_ratio) noexcept;
    void PopulateDerivedFields(PlanetConstants& io_pc) noexcept;
    double HorizontalSum(math::DoubleVector value) noexcept;
}

PlanetConstants MakePlanetConstants(const planet::PlanetDescriptor& descriptor) noexcept
{
    PlanetConstants pc{};
    pc.FluxWPerM2 = std::max(descriptor.Light.FluxWPerM2, 0.0);
    pc.StarTemperatureK = std::clamp(descriptor.Light.StarTemperatureK, 2000.0, 50000.0);
    pc.YearDays = std::max(descriptor.Orbit.YearDays, 1.0e-3);
    pc.Eccentricity = std::clamp(descriptor.Orbit.Eccentricity, 0.0, 0.95);
    pc.PerihelionDeg = descriptor.Orbit.PerihelionDeg;
    pc.Spin = MapSpinKind(descriptor.Orbit.Spin);
    pc.RotationRateRadS = (2.0 * std::numbers::pi)
        / (std::max(descriptor.Orbit.RotationHours, 1.0e-3) * k_SecondsPerHour);
    pc.ObliquityDeg = std::clamp(descriptor.Orbit.ObliquityDeg, 0.0, 90.0);
    pc.MassEarths = std::max(descriptor.Body.MassEarths, 1.0e-5);
    pc.RadiusM = std::max(descriptor.Body.RadiusKm, 10.0) * 1000.0;
    pc.HeatFlowWPerM2 = std::max(descriptor.Body.HeatFlowWPerM2, 0.0);
    pc.SurfacePressurePa = std::max(descriptor.Water.SurfacePressurePa, 100.0);
    pc.MolarMassGPerMol = std::clamp(descriptor.Water.MolarMassGPerMol, 2.0, 150.0);
    pc.ExtraGreenhouseWPerM2 = descriptor.Water.ExtraGreenhouseWPerM2;
    pc.CO2Bar = k_DefaultCo2Bar;
    pc.CH4Bar = 0.0;
    pc.StratosphericAerosolTau = 0.0;
    pc.MarineSulfateAlbedoDelta = 0.0;
    ReadOptionalWaterFields(descriptor.Water, pc);

    pc.PlantRecycling = std::clamp(descriptor.Water.PlantRecycling, 0.0, 0.95);
    pc.RelHumidity = 0.8;
    pc.Fidelity = FidelityTier::Standard;

    PopulateDerivedFields(pc);
    return pc;
}

PlanetConstants MakePlanetConstants(const GenotypeParams& legacy) noexcept
{
    PlanetConstants pc{};
    pc.FluxWPerM2 = std::max(legacy.S0, 0.0);
    pc.StarTemperatureK = std::clamp(legacy.StarTemperatureK, 2000.0, 50000.0);
    pc.YearDays = std::max(legacy.YearDays, 1.0e-3);
    pc.Eccentricity = std::clamp(legacy.Eccentricity, 0.0, 0.95);
    pc.PerihelionDeg = legacy.PerihelionDeg;

    if (legacy.Spin == SpinMode::LockedToPlanet)
    {
        pc.Spin = SpinMode::LockedToPlanet;
    }
    else if (legacy.Spin == SpinMode::LockedToStar || legacy.TidalLock)
    {
        pc.Spin = SpinMode::LockedToStar;
    }
    else
    {
        pc.Spin = SpinMode::Free;
    }

    pc.RotationRateRadS = legacy.RotationRateRadS;
    pc.ObliquityDeg = std::clamp(legacy.ObliquityDeg, 0.0, 90.0);
    pc.MassEarths = std::max(legacy.MassEarths, 1.0e-5);
    pc.RadiusM = std::max(legacy.RadiusKm, 10.0) * 1000.0;
    pc.HeatFlowWPerM2 = std::max(legacy.HeatFlowWPerM2, 0.0);
    pc.SurfacePressurePa = std::max(legacy.SurfacePressurePa, 100.0);
    pc.MolarMassGPerMol = std::clamp(legacy.MolarMassGPerMol, 2.0, 150.0);
    pc.ExtraGreenhouseWPerM2 = k_DefaultEarthGreenhouseA - legacy.GreenhouseA;
    pc.CO2Bar = std::max(legacy.CO2Bar, 0.0);
    pc.CH4Bar = std::max(legacy.CH4Bar, 0.0);
    pc.StratosphericAerosolTau = std::max(legacy.StratosphericAerosolTau, 0.0);
    pc.MarineSulfateAlbedoDelta = legacy.MarineSulfateAlbedoDelta;
    pc.PlantRecycling = std::clamp(legacy.LandRecyclingMax, 0.0, 0.95);
    pc.RelHumidity = std::clamp(legacy.RelHumidity, 0.0, 1.0);
    pc.Fidelity = (legacy.Fidelity == FidelityTier::Invalid) ? FidelityTier::Standard : legacy.Fidelity;

    PopulateDerivedFields(pc);
    return pc;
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

NonDimNumbers ComputeNonDimNumbers(const PlanetConstants& constants,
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

    void PopulateDerivedFields(PlanetConstants& io_pc) noexcept
    {
        io_pc.MeanInsolationQ = 0.25 * io_pc.FluxWPerM2;
        io_pc.EquilibriumTempK = (io_pc.MeanInsolationQ > 0.0)
            ? std::pow(io_pc.MeanInsolationQ / k_StefanBoltzmann, 0.25)
            : 150.0;
        io_pc.ReferenceTempK = std::clamp(io_pc.EquilibriumTempK, 120.0, 1000.0);
        io_pc.GravityMS2 = (k_EarthGmM3S2 * io_pc.MassEarths) / (io_pc.RadiusM * io_pc.RadiusM);
        io_pc.YearSeconds = io_pc.YearDays * k_SecondsPerDay;
        io_pc.MonthSeconds = io_pc.YearSeconds / 12.0;
        io_pc.OmegaOrbRadS = (2.0 * std::numbers::pi) / io_pc.YearSeconds;
        io_pc.GasConstantRd = k_UniversalGasConstant / (io_pc.MolarMassGPerMol * 1.0e-3);
        io_pc.SpecificHeatCp = io_pc.GasConstantRd / k_DiatomicKappa;
        io_pc.WaterAirMolarRatio = k_WaterMolarMassGPerMol / io_pc.MolarMassGPerMol;
        io_pc.ColumnAirMassKgM2 = io_pc.SurfacePressurePa / std::max(io_pc.GravityMS2, 1.0e-4);
        io_pc.RhoAirKgM3 = io_pc.SurfacePressurePa / (io_pc.GasConstantRd * io_pc.ReferenceTempK);
        io_pc.ScaleHeightM = (io_pc.GasConstantRd * io_pc.ReferenceTempK)
            / std::max(io_pc.GravityMS2, 1.0e-4);
        io_pc.DryLapseRateKPerKm = 1000.0 * (io_pc.GravityMS2 / io_pc.SpecificHeatCp);
        io_pc.LapseRateKPerKm = DeriveMoistLapseRateKPerKm(io_pc.GravityMS2,
                                                           io_pc.GasConstantRd,
                                                           io_pc.SpecificHeatCp,
                                                           io_pc.SurfacePressurePa,
                                                           io_pc.ReferenceTempK,
                                                           io_pc.RelHumidity,
                                                           io_pc.WaterAirMolarRatio);
        io_pc.GravityWaveSpeedMS = std::sqrt(k_DiatomicKappa * io_pc.GasConstantRd * io_pc.ReferenceTempK);

        const double tRef3 = io_pc.ReferenceTempK * io_pc.ReferenceTempK * io_pc.ReferenceTempK;
        io_pc.RadiativeTimescaleS = (k_NominalOpticalDepthIr * io_pc.SpecificHeatCp * io_pc.SurfacePressurePa)
            / std::max(4.0 * io_pc.GravityMS2 * k_StefanBoltzmann * tRef3, 1.0e-12);

        const double dryLapseKPerM = io_pc.DryLapseRateKPerKm * 1.0e-3;
        const double moistLapseKPerM = io_pc.LapseRateKPerKm * 1.0e-3;
        const double stabilityKPerM = std::max(dryLapseKPerM - moistLapseKPerM, 0.15 * dryLapseKPerM);
        const double bruntVaisalaS = std::sqrt((io_pc.GravityMS2 / io_pc.ReferenceTempK) * stabilityKPerM);
        io_pc.EadyThermalWindCoeff = k_EadyGrowthFactor
            * (io_pc.GravityMS2 / std::max(bruntVaisalaS * io_pc.ReferenceTempK, 1.0e-6));

        io_pc.ClearSkyAlbedos = InterpolateShieldsClearSkyAlbedos(io_pc.StarTemperatureK);
        io_pc.NonDim = ComputeNonDimNumbers(io_pc, k_NominalDeltaH, k_NominalDeltaV);
    }

    double HorizontalSum(math::DoubleVector value) noexcept
    {
        std::array<double, k_DoubleLanes> lanes{};
        value.Store(lanes.data());
        return (lanes[0] + lanes[1]) + (lanes[2] + lanes[3]);
    }
}
}
