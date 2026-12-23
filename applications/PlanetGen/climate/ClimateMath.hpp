#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_CLIMATE_MATH_HPP
#define DIAMOND_DOGS_PLANET_GEN_CLIMATE_MATH_HPP
#include "ClimateTypes.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace planet::climate
{
/** Chord between two cell centers projected onto the first cell's east and north axes. */
struct EdgeTangent
{
    double East;
    double North;
};

/** Unit direction of a cell edge in the local east and north frame, with the center distance in meters. */
struct EdgeOutwardUnit
{
    double East;
    double North;
    double DistanceM;
};

/** Returns the Magnus saturation vapour pressure in Pa for a temperature in degrees Celsius. */
[[nodiscard]] double SaturationVaporPressurePa(double temp_c) noexcept;

/** Returns the saturation specific humidity in kg/kg. The temperature is clamped to [-80, 60] C. */
[[nodiscard]] double SaturationSpecificHumidity(double temp_c, double pressure_pa) noexcept;

/** Returns d(q_sat)/dT in kg/kg/K at the Earth surface pressure. */
[[nodiscard]] double DqStarDT(double temp_k) noexcept;

/** Returns the Arrhenius moisture-transport coefficient, clamped to the configured beta range. */
[[nodiscard]] double ComputeBeta(double t_surf_c, double beta0) noexcept;

[[nodiscard]] EdgeTangent ProjectChordToTangent(const SphereMeshFV& mesh,
                                                  int32_t cell,
                                                  int32_t neighbor) noexcept;

[[nodiscard]] EdgeOutwardUnit ComputeEdgeOutwardUnit(const SphereMeshFV& mesh,
                                                     int32_t cell,
                                                     int32_t neighbor) noexcept;

/** Projects per-cell east and north components onto Cartesian axes (mesh.CellCount values). */
void ProjectTangentToCartesian(const SphereMeshFV& mesh,
                               std::span<const float> east,
                               std::span<const float> north,
                               std::span<double> out_x,
                               std::span<double> out_y,
                               std::span<double> out_z) noexcept;

void ProjectTangentToCartesian(const SphereMeshFV& mesh,
                               std::span<const float> east,
                               std::span<const float> north,
                               std::span<float> out_x,
                               std::span<float> out_y,
                               std::span<float> out_z) noexcept;

[[nodiscard]] double DotDouble(std::span<const float> a, std::span<const float> b) noexcept;
[[nodiscard]] double DotDouble(std::span<const double> a, std::span<const double> b) noexcept;
[[nodiscard]] double Norm2Double(std::span<const double> a) noexcept;

/** Computes y += alpha * x. */
void AxpyDouble(std::span<double> y, double alpha, std::span<const double> x) noexcept;

/** Computes y = scale * y + x. */
void ScaleAddDouble(std::span<double> y, double scale, std::span<const double> x) noexcept;

void WidenToDouble(std::span<const float> src, std::span<double> dst) noexcept;
void NarrowToFloat(std::span<const double> src, std::span<float> dst) noexcept;

/** Blurs a pad_w by pad_h row-major field with a separable Gaussian and clamped edges. */
void GaussianBlur2D(int32_t pad_w,
                    int32_t pad_h,
                    double sigma_px,
                    std::span<const float> src,
                    std::vector<float>& dst,
                    std::vector<float>& scratch);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_CLIMATE_MATH_HPP
