#include "PlanetConstants.hpp"

namespace planet
{
namespace
{
    // We scale each derived value from its value on Earth, so that Earth gives the exact numbers that the
    // programs had as constants.
    constexpr double k_EarthGravityMPerS2 = 9.81;
    constexpr double k_EarthSpinRadPerS = 7.292115e-5;
    constexpr double k_EarthRotationSeconds = k_EarthRotationHours * k_SecondsPerHour;
    constexpr double k_EarthPressurePa = 101325.0;
    constexpr double k_EarthAirMolarMass = 28.97;
    constexpr double k_EarthAirDensity = 1.225;
    constexpr double k_EarthAirHeatCapacity = 1004.0;
    constexpr double k_EarthWaterToAirMassRatio = 0.622;
    constexpr double k_EarthScaleHeightKm = 8.43;
    constexpr double k_EarthLapseRateKPerKm = 6.5;
    constexpr double k_EarthSalinity = 0.035;
    constexpr double k_EarthSeaFreezingC = -1.8;
    constexpr double k_FreshWaterDensity = 1000.0;
    constexpr double k_EarthSeaSaltDensity = 25.0;

    constexpr double k_PascalPerBar = 100000.0;
    constexpr double k_MeterPerKilometer = 1000.0;
    constexpr double k_CubicMeterPerCubicKilometer = 1.0e9;
    constexpr double k_SecondsPerMillionYears = k_SecondsPerYear * 1.0e6;
}

PlanetConstants MakePlanetConstants(const PlanetDescriptor& descriptor) noexcept
{
    const StarLight& light = descriptor.Light;
    const OrbitAndSpin& orbit = descriptor.Orbit;
    const SolidBody& body = descriptor.Body;
    const CrustState& crust = descriptor.Crust;
    const WaterAndAir& water = descriptor.Water;

    const double yearSeconds = InBaseUnit(orbit.Year);
    const bool lockedToStar = orbit.Spin == SpinKind::LockedToStar;
    const double rotationSeconds = lockedToStar ? yearSeconds : InBaseUnit(orbit.Rotation);

    const double massKg = InBaseUnit(body.Mass);
    const double radiusM = InBaseUnit(body.Radius);
    const double massInEarths = massKg / k_EarthMassKg;
    const double radiusInEarths = radiusM / k_EarthRadiusM;
    const double gravityInEarths = massInEarths / (radiusInEarths * radiusInEarths);

    const double crustDensity = InBaseUnit(crust.CrustDensity);
    const double mantleDensity = InBaseUnit(crust.MantleDensity);

    const double seaWaterDensity = k_FreshWaterDensity + (k_EarthSeaSaltDensity * (water.Salinity / k_EarthSalinity));
    const double pressurePa = InBaseUnit(water.SurfacePressure);
    const double airMolarMass = InBaseUnit(water.AirMolarMass);
    const double airMassInEarths = airMolarMass / k_EarthAirMolarMass;

    return PlanetConstants
    {
        .SunlightWPerM2 = InBaseUnit(light.Sunlight),
        .StarTemperatureK = InBaseUnit(light.StarTemperature),
        .YearSeconds = yearSeconds,
        .Eccentricity = orbit.Eccentricity,
        .PerihelionDeg = InBaseUnit(orbit.Perihelion),
        .ObliquityDeg = InBaseUnit(orbit.Obliquity),
        .Spin = orbit.Spin,
        .RotationSeconds = rotationSeconds,
        .SpinRateRadPerS = k_EarthSpinRadPerS * (k_EarthRotationSeconds / rotationSeconds),
        .MassKg = massKg,
        .RadiusM = radiusM,
        .RadiusKm = radiusM / k_MeterPerKilometer,
        .GravityMPerS2 = k_EarthGravityMPerS2 * gravityInEarths,
        .AgeMy = InBaseUnit(body.Age) / k_SecondsPerMillionYears,
        .HeatFlowWPerM2 = InBaseUnit(body.HeatFlow),
        .CrustThicknessKm = InBaseUnit(crust.MeanThickness) / k_MeterPerKilometer,
        .ElasticThicknessKm = InBaseUnit(crust.ElasticThickness) / k_MeterPerKilometer,
        .CrustDensityKgPerM3 = crustDensity,
        .MantleDensityKgPerM3 = mantleDensity,
        .CrustBuoyancy = 1.0 - (crustDensity / mantleDensity),
        .WaterEarthOceans = InBaseUnit(water.Water) / k_EarthOceanKg,
        .SeaWaterDensityKgPerM3 = seaWaterDensity,
        .WaterVolumeKm3 = InBaseUnit(water.Water) / seaWaterDensity / k_CubicMeterPerCubicKilometer,
        .SeaFreezingC = k_EarthSeaFreezingC * (water.Salinity / k_EarthSalinity),
        .WarmSeaDepthM = InBaseUnit(water.WarmSeaDepth),
        .SurfacePressurePa = pressurePa,
        .AirMolarMassGPerMol = airMolarMass,
        .AirDensityKgPerM3 = k_EarthAirDensity * (pressurePa / k_EarthPressurePa) * airMassInEarths,
        .AirHeatCapacityJPerKgK = k_EarthAirHeatCapacity / airMassInEarths,
        .WaterToAirMassRatio = k_EarthWaterToAirMassRatio / airMassInEarths,
        .ScaleHeightKm = k_EarthScaleHeightKm / (airMassInEarths * gravityInEarths),
        // the dry rate is gravity over heat capacity, and we keep Earth's share of moist air
        .LapseRateKPerKm = k_EarthLapseRateKPerKm * gravityInEarths * airMassInEarths,
        .CarbonDioxideBar = InBaseUnit(water.CarbonDioxide) / k_PascalPerBar,
        .MethaneBar = InBaseUnit(water.Methane) / k_PascalPerBar,
        .ExtraGreenhouseWPerM2 = InBaseUnit(water.ExtraGreenhouse),
        .StratosphericAerosolTau = water.StratosphericAerosolTau,
        .MarineSulfateAlbedoDelta = water.MarineSulfateAlbedoDelta,
        .PlantRecycling = water.PlantRecycling,
    };
}

double GravityInEarths(const PlanetConstants& world) noexcept
{
    return world.GravityMPerS2 / k_EarthGravityMPerS2;
}
}
