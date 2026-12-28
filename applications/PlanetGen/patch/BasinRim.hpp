#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_BASIN_RIM_HPP
#define DIAMOND_DOGS_PLANET_GEN_BASIN_RIM_HPP
#include <cstdint>
#include <span>

namespace planet::patch
{
    // Raises the ground between the ocean and a closed basin to the height of the basin's rim on the planet. The rim can be one
    // planet cell wide, and the resampling smooths it away, which let the sea into the basin (README,
    // "Transform Pipeline"). The masks are 1 where the planet cell of a pixel is ocean, or lies in a closed
    // basin below the sea. rim_m is the lowest way out of that basin and is read in basin pixels only.
    // Returns the number of raised pixels.
    [[nodiscard]] int32_t RestoreBasinRims(int32_t width,
                                           int32_t height,
                                           double cell_px,
                                           std::span<const uint8_t> ocean_mask,
                                           std::span<const uint8_t> basin_mask,
                                           std::span<const float> rim_m,
                                           std::span<float> io_start_m);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_BASIN_RIM_HPP
