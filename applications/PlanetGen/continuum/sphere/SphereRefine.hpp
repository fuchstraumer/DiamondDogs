#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_REFINE_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_REFINE_HPP

#include "SphereTypes.hpp"
#include <filesystem>
#include <optional>

namespace continuum::sphere
{

/** Returns the file that a run with --resume starts from. This is the file of the options, or, when that one
 * is one order coarser than the run, a new checkpoint in the output folder with every cell split in four.
 * README, "Mid-Run Order Refinement". Prints why and returns nothing when the file cannot be split. */
[[nodiscard]] std::optional<std::filesystem::path> CheckpointOfThisOrder(const RunOptions& options,
                                                                         const SphereMeshData& mesh,
                                                                         const SphereSceneData& scene);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_REFINE_HPP
