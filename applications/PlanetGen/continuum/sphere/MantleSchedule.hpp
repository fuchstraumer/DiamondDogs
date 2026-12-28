#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_MANTLE_SCHEDULE_HPP
#define DIAMOND_DOGS_PLANETGEN_MANTLE_SCHEDULE_HPP

#include "SphereTypes.hpp"
#include <cstdint>
#include <vector>

namespace continuum::sphere
{

// Returns the mantle sources of noise_earth: waves of six convection cells with spreading ridges inside the cells,
// downwelling belts on the edges between them, flood basalt traps and drifting hotspots.
[[nodiscard]] std::vector<MantleSourceSpec> BuildConvectionCells(uint32_t seed,
                                                                 double span_my,
                                                                 double planet_radius_km,
                                                                 const DriveShapeSpec& drive_shape);

}

#endif // !DIAMOND_DOGS_PLANETGEN_MANTLE_SCHEDULE_HPP
