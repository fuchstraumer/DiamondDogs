#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_CHECKPOINT_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_CHECKPOINT_HPP

#include "SphereRifts.hpp"
#include "SphereTypes.hpp"
#include "SphereVolcanoes.hpp"
#include "content/HashSink.hpp"
#include "io/MappedFile.hpp"
#include <array>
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

// What the slow processes give to the GPU. The run applies it one slow update after the surface that it comes from.
struct SurfaceResult
{
    std::vector<float> VolcanoLava; // 4 floats per cell; a process that is off has an empty vector
    std::vector<float> WaveWear;
    std::vector<float> MudShare;
    std::vector<float> SeaMudSource;
    std::vector<float> Rain;        // one value per cell of k_RainOrder (SphereRain.hpp)
    std::vector<float> PlateTurn;   // 4 floats per cell of the table (SpherePlateDrift.hpp)
    std::vector<float> BasinTarget;
    std::vector<float> RiverWear;
    std::array<float, 4> SeaState;
    std::vector<MantleSourceSpec> NewSources; // of a new heat rift
    bool RiftWasDropped;
    bool IsThere;
};

// Serializable CPU-side simulation state.
struct HostRunState
{
    std::vector<MantleSourceSpec> LiveSources; // Scheduled sources plus spawned heat-driven rifts.
    HeatRiftState HeatRifts;
    int32_t ActiveLipSource; // Source index currently populating LipDeposit, or -1.
    double StartVolumeKm3;   // Preserved across order refinement where start noise would differ.
    std::vector<double> DesertMy;
    double DesertUntilMy;
    VolcanoState Volcanic;
    SurfaceResult Pending;
};

/** Hashes start-defining scene inputs so checkpoints reject mismatched start configurations. */
[[nodiscard]] foundation::content::Hash128 HashOfStart(const SphereMeshData& mesh,
                                                       const SphereSceneData& scene) noexcept;

/** Opens a checkpoint, validates its start hash, and advances scene's Timeline; returns nullopt on mismatch. */
[[nodiscard]] std::optional<CheckpointReader> OpenCheckpointForRun(const std::filesystem::path& path,
                                                                   const SphereMeshData& mesh,
                                                                   SphereSceneData& scene);

[[nodiscard]] HostRunState StartHostState(const SphereMeshData& mesh, const SphereSceneData& scene);
[[nodiscard]] std::optional<HostRunState> LoadHostState(const CheckpointReader& checkpoint);

/** Serializes current simulation state before any listeners due at this step execute. */
[[nodiscard]] bool SaveCheckpoint(ResourceContext& resources,
                                  const loom::Graph& graph,
                                  const SimResources& sim,
                                  const SphereMeshData& mesh,
                                  const Timeline& time,
                                  const foundation::content::Hash128& start_hash,
                                  const HostRunState& host,
                                  const std::filesystem::path& out_dir,
                                  foundation::io::MappedFile::StorageIntent storage);

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_CHECKPOINT_HPP
