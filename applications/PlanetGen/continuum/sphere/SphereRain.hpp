#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_RAIN_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_RAIN_HPP

#include "SphereTypes.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace continuum::sphere
{

// The order of the rain: k_OneRain gives the whole planet one value. A climate can give one value per nested cell of any order up to that
// of the mesh.
inline constexpr int32_t k_OneRain = -1;
inline constexpr int32_t k_RainOrder = k_OneRain;

struct RainField
{
    std::vector<float> Share; // 1 = the rain that the wear laws were measured in
    uint32_t Shift;           // cell >> Shift is the entry of Share

    [[nodiscard]] double At(uint32_t cell) const noexcept;
};

[[nodiscard]] bool HasRain(const RunOptions& options) noexcept;
[[nodiscard]] size_t RainCells(int32_t rain_order) noexcept;
[[nodiscard]] uint32_t RainShift(uint32_t mesh_order, int32_t rain_order) noexcept;
/** Even rain, as the wear laws have it. */
[[nodiscard]] RainField MakeRainField(uint32_t mesh_order, int32_t rain_order);

/** The rain of the whole planet from the share of it under water. A climate replaces this function. README, "Rain". */
void SolveRain(std::span<const float> above_sea_km, const RunOptions& options, RainField& out_rain);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_RAIN_HPP
