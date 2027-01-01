#include "SphereRain.hpp"
#include "SphereConstants.hpp"
#include "SphereTypes.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace continuum::sphere
{

double RainField::At(uint32_t cell) const noexcept
{
    return static_cast<double>(Share[cell >> Shift]);
}

bool HasRain(const RunOptions& options) noexcept
{
    return options.RainFromSea > 0.0;
}

size_t RainCells(int32_t rain_order) noexcept
{
    return (rain_order == k_OneRain) ? size_t{ 1u } : (size_t{ 12u } << (2 * rain_order));
}

uint32_t RainShift(uint32_t mesh_order, int32_t rain_order) noexcept
{
    assert(rain_order <= static_cast<int32_t>(mesh_order));
    // 12 faces need 4 bits more than the cells of one face
    return (rain_order == k_OneRain) ? (2u * mesh_order) + 4u : 2u * (mesh_order - static_cast<uint32_t>(rain_order));
}

RainField MakeRainField(uint32_t mesh_order, int32_t rain_order)
{
    RainField rain{ .Share = {}, .Shift = RainShift(mesh_order, rain_order) };
    rain.Share.assign(RainCells(rain_order), 1.0f);
    return rain;
}

void SolveRain(std::span<const float> above_sea_km, const RunOptions& options, RainField& out_rain)
{
    const auto isUnderWater = [](float height_km) { return height_km < 0.0f; };
    const double wetCells = static_cast<double>(std::ranges::count_if(above_sea_km, isUnderWater));
    const double seaShare = wetCells / static_cast<double>(above_sea_km.size());
    const double rain = std::pow(seaShare / k_RainSeaShare, options.RainFromSea);
    std::ranges::fill(out_rain.Share, static_cast<float>(rain));
}

}
