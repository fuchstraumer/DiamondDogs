#pragma once
#ifndef DIAMOND_DOGS_TESTS_PLANET_EROSION_REFERENCE_LAKES_HPP
#define DIAMOND_DOGS_TESTS_PLANET_EROSION_REFERENCE_LAKES_HPP
#include "ErosionLakes.hpp"

#include <cstdint>
#include <span>

namespace reference
{

// The rules of LakeSolver as plain loops, maps and one heap, with no regard for speed.
[[nodiscard]] planet::erosion::LakeStats SolveLakes(const planet::erosion::LakeInputs& in,
                                                    const planet::erosion::LakeParams& params,
                                                    const planet::erosion::LakeOutputs& out);

// The Priority-Flood of Barnes (2014) as published: every cell goes through the heap.
void PriorityFlood(int32_t width,
                   int32_t height,
                   std::span<const float> ground,
                   std::span<const float> seed_h,
                   std::span<const uint8_t> is_seed,
                   float eps,
                   std::span<float> out_filled);

// The surface that a volume fills to over cells of these heights, lowest cells first (the volume in heights of one cell).
[[nodiscard]] double FillLevel(std::span<const float> ground, double volume);

} // namespace reference

#endif // !DIAMOND_DOGS_TESTS_PLANET_EROSION_REFERENCE_LAKES_HPP
