#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_CLIMATE_KINDS_HPP
#define DIAMOND_DOGS_PLANET_GEN_CLIMATE_KINDS_HPP
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "async/Task.hpp"
#include "reflect/Describe.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace cc
{
class KindRegistry;
}

namespace planet::climate
{
struct ClimateSphereParams
{
    uint32_t Order{ 4u };
    double S0{ 1360.0 };
    double ObliquityDeg{ 23.45 };
    double WaterInventoryScale{ 1.0 };
    double GreenhouseA{ 203.3 };
    int32_t BiomeClusters{ 0 };
    double BiomeGamma{ 1.0 };
};

struct ClimateTileParams
{
    uint32_t Order{ 4u };
    double CenterLatDeg{ 0.0 };
    double CenterLonDeg{ 0.0 };
    double SizeKm{ 512.0 };
    uint32_t InnerPx{ 64u };
    uint32_t HaloPx{ 16u };
    std::string Mode{ "lfpm" };
};

struct ClimateSphereKind
{
    static constexpr std::string_view Name{ "planet.ClimateSphere" };
    static constexpr uint32_t Version{ 1u };
    using Params = ClimateSphereParams;
    static constexpr std::array<cc::Slot, 0> Slots{};
    static constexpr std::array Outputs
    {
        cc::Output{ "TempMeanC", cc::ArtifactKind::CpuBytes },
        cc::Output{ "PrecipAnnualMYr", cc::ArtifactKind::CpuBytes },
        cc::Output{ "AridityIndex", cc::ArtifactKind::CpuBytes },
        cc::Output{ "FloodRainShare", cc::ArtifactKind::CpuBytes },
    };

    static foundation::Task<cc::KindResult> Run(const Params& params,
                                                cc::Inputs inputs,
                                                cc::Context& context);
};

struct ClimateTileKind
{
    static constexpr std::string_view Name{ "planet.ClimateTile" };
    static constexpr uint32_t Version{ 1u };
    using Params = ClimateTileParams;
    static constexpr std::array<cc::Slot, 0> Slots{};
    static constexpr std::array Outputs
    {
        cc::Output{ "PrecipAnnualMYr", cc::ArtifactKind::CpuBytes },
        cc::Output{ "TempMeanC", cc::ArtifactKind::CpuBytes },
        cc::Output{ "FloodRainShare", cc::ArtifactKind::CpuBytes },
        cc::Output{ "RainAnomalyLog", cc::ArtifactKind::CpuBytes },
    };

    static foundation::Task<cc::KindResult> Run(const Params& params,
                                                cc::Inputs inputs,
                                                cc::Context& context);
};

/** Registers all planet climate kinds into the ContentCompiler registry. Empty return means success. */
[[nodiscard]] std::vector<cc::Diagnostic> RegisterClimateKinds(cc::KindRegistry& registry);
}

namespace foundation::reflect
{
template<>
struct Describe<planet::climate::ClimateSphereParams>
{
    using T = planet::climate::ClimateSphereParams;

    static constexpr std::string_view Name = "planet.ClimateSphereParams";
    static constexpr std::tuple Fields
    {
        Field<T, uint32_t>{ "Order", &T::Order },
        Field<T, double>{ "S0", &T::S0 },
        Field<T, double>{ "ObliquityDeg", &T::ObliquityDeg },
        Field<T, double>{ "WaterInventoryScale", &T::WaterInventoryScale },
        Field<T, double>{ "GreenhouseA", &T::GreenhouseA },
        Field<T, int32_t>{ "BiomeClusters", &T::BiomeClusters },
        Field<T, double>{ "BiomeGamma", &T::BiomeGamma },
    };
};

template<>
struct Describe<planet::climate::ClimateTileParams>
{
    using T = planet::climate::ClimateTileParams;

    static constexpr std::string_view Name = "planet.ClimateTileParams";
    static constexpr std::tuple Fields
    {
        Field<T, uint32_t>{ "Order", &T::Order },
        Field<T, double>{ "CenterLatDeg", &T::CenterLatDeg },
        Field<T, double>{ "CenterLonDeg", &T::CenterLonDeg },
        Field<T, double>{ "SizeKm", &T::SizeKm },
        Field<T, uint32_t>{ "InnerPx", &T::InnerPx },
        Field<T, uint32_t>{ "HaloPx", &T::HaloPx },
        Field<T, std::string>{ "Mode", &T::Mode },
    };
};
}

#endif // !DIAMOND_DOGS_PLANET_GEN_CLIMATE_KINDS_HPP
