#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_MANTLE_SOURCES_HPP
#define DIAMOND_DOGS_PLANETGEN_MANTLE_SOURCES_HPP

#include "SphereTypes.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace continuum::sphere
{

// Returns the peak speed of the summed kernel of a straight source line per unit scale. This is used to scale a chain
// of segments.
[[nodiscard]] double MantleLinePeakKernel(double radius_km, double length_km);
// Packs sources into Mantle.slang records, then reserve empty (inert) slots.
void PackMantleSourceRecords(std::span<const MantleSourceSpec> sources, int32_t reserve, std::vector<float>& out_records);
// Cuts long drive arcs into bent segments with their own strengths and times.
[[nodiscard]] std::vector<MantleSourceSpec> SegmentDriveArcs(std::span<const MantleSourceSpec> sources,
                                                             uint32_t seed,
                                                             const DriveShapeSpec& shape);
// Returns the largest drive speed over the run. Reads the packed source records of the scene.
[[nodiscard]] double EvaluatePeakDrive(const SphereMeshData& mesh, const SphereSceneData& scene, double span_my);

}

#endif // !DIAMOND_DOGS_PLANETGEN_MANTLE_SOURCES_HPP
