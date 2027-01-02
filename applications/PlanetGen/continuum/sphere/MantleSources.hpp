#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_MANTLE_SOURCES_HPP
#define DIAMOND_DOGS_PLANETGEN_MANTLE_SOURCES_HPP

#include "SphereTypes.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace continuum::sphere
{

// Changes 1 - cos of a small angle on Earth to the same distance on this planet.
[[nodiscard]] double DynamicTopoEpsScale(double planet_radius_km) noexcept;
// Returns the peak speed of the summed kernel of a straight source line per unit scale. This is used to scale a chain
// of segments.
[[nodiscard]] double MantleLinePeakKernel(double radius_km, double length_km, double planet_radius_km);
// Packs sources into Mantle.slang records, then reserve empty (inert) slots.
void PackMantleSourceRecords(std::span<const MantleSourceSpec> sources,
                             int32_t reserve,
                             double planet_radius_km,
                             std::vector<float>& out_records);
// Cuts long drive arcs into bent segments with their own strengths and times.
[[nodiscard]] std::vector<MantleSourceSpec> SegmentDriveArcs(std::span<const MantleSourceSpec> sources,
                                                             uint32_t seed,
                                                             const DriveShapeSpec& shape,
                                                             double planet_radius_km);
// Returns the flow of the convection cells (km/My) at a time, without the push of heat rifts. The number of dirs is a multiple of 4.
[[nodiscard]] std::vector<math::Double3> EvaluateCellFlow(std::span<const MantleSourceSpec> sources,
                                                          double time_my,
                                                          std::span<const math::Double3> dirs,
                                                          double planet_radius_km);
// Returns the largest drive speed over the run. Reads the packed source records of the scene.
[[nodiscard]] double EvaluatePeakDrive(const SphereMeshData& mesh, const SphereSceneData& scene, double span_my);
// Returns the smoothstepped activity envelope of a mantle source in [0, 1] at time_my.
[[nodiscard]] double SourceEnvelope(const MantleSourceSpec& spec, double time_my) noexcept;

}

#endif // !DIAMOND_DOGS_PLANETGEN_MANTLE_SOURCES_HPP
