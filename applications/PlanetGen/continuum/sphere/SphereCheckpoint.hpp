#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_CHECKPOINT_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_CHECKPOINT_HPP

#include "SphereRifts.hpp"
#include "SphereTypes.hpp"
#include "content/HashSink.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

class ResourceContext;

namespace loom
{
    class Graph;
}

namespace continuum::sphere
{

class CheckpointReader;

// The part of the state that lives on the CPU
struct HostRunState
{
    std::vector<MantleSourceSpec> LiveSources; // rifts that open during the run join the sources of the scene
    HeatRiftState HeatRifts;
    int32_t ActiveLipSource; // whose lava is in the LipDeposit buffer, -1 for none
    double StartVolumeKm3;   // of the crust. After a new order, the start of this run has another volume
    std::vector<double> DesertMy; // per terrane, for the rock of the erosion (planet::patch::DesertClock)
    double DesertUntilMy;    // DesertMy counts up to this time
};

/** Returns a hash of all that the scene gives to the physics. A checkpoint fits only a run with the same start. */
[[nodiscard]] foundation::content::Hash128 HashOfStart(const SphereMeshData& mesh,
                                                       const SphereSceneData& scene) noexcept;

/** Opens a checkpoint and sets the time of the scene to its moment. Prints why and returns nothing when it does not
 * fit this run. */
[[nodiscard]] std::optional<CheckpointReader> OpenCheckpointForRun(const std::filesystem::path& path,
                                                                   const SphereMeshData& mesh,
                                                                   SphereSceneData& scene);

[[nodiscard]] HostRunState StartHostState(const SphereMeshData& mesh, const SphereSceneData& scene);
[[nodiscard]] std::optional<HostRunState> LoadHostState(const CheckpointReader& checkpoint);

/** Writes the state at the time now, before any work that is due now. */
[[nodiscard]] bool SaveCheckpoint(ResourceContext& resources,
                                  const loom::Graph& graph,
                                  const SimResources& sim,
                                  const SphereMeshData& mesh,
                                  const Timeline& time,
                                  const foundation::content::Hash128& start_hash,
                                  const HostRunState& host,
                                  const std::filesystem::path& out_dir);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_CHECKPOINT_HPP
