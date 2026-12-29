#pragma once
#ifndef DIAMOND_DOGS_NOISE_REFERENCE_HPP
#define DIAMOND_DOGS_NOISE_REFERENCE_HPP
#include "NoiseKinds.hpp"
#include <array>
#include <span>

// The noise nodes in double, from the definitions in the README of assets/shaders/compute/Noise and its sources, and not
// from the shaders. The gradient of a basis is a difference of values, so a fault in an analytic gradient shows.
namespace noiseref
{
    using Point = std::array<double, 3>;

    [[nodiscard]] double BasisValue(noise::Basis basis, const Point& position, uint32_t seed);

    [[nodiscard]] double Fbm(const noise::FbmParams& params, const Point& position);
    [[nodiscard]] double Billow(const noise::BillowParams& params, const Point& position);
    [[nodiscard]] double RidgedMulti(const noise::RidgedMultiParams& params, const Point& position);
    [[nodiscard]] double Swiss(const noise::SwissParams& params, const Point& position);
    [[nodiscard]] double Jordan(const noise::JordanParams& params, const Point& position);
    [[nodiscard]] double Cellular(const noise::CellularParams& params, const Point& position);

    [[nodiscard]] double Select(const noise::SelectParams& params, double inside, double outside, double control);
    [[nodiscard]] double Curve(std::span<const noise::ControlPoint> points, double source);
    [[nodiscard]] double Terrace(std::span<const float> levels, bool invert, double source);
}

#endif // !DIAMOND_DOGS_NOISE_REFERENCE_HPP
