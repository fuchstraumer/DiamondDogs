#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_NOISE_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_NOISE_HPP

#include "math/MathDouble.hpp"
#include <cstdint>

namespace continuum::sphere
{

[[nodiscard]] uint64_t MixSeed64(uint64_t state) noexcept;
// Returns a number in [0, 1) and advances the state.
[[nodiscard]] double SeedUniform(uint64_t& state) noexcept;
// Returns a uniform direction on the unit sphere and advances the state.
[[nodiscard]] math::Double3 SeedDirection(uint64_t& state) noexcept;
// Returns fractal value noise in [0, 1] using k_NoiseGain.
[[nodiscard]] double Fbm3D(const math::Double3& p, uint32_t seed, int32_t octaves) noexcept;
// Returns fractal value noise in [0, 1] with an explicit per-octave amplitude gain.
[[nodiscard]] double Fbm3D(const math::Double3& p, uint32_t seed, int32_t octaves, double gain) noexcept;
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_NOISE_HPP
