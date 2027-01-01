#include "SphereCheckpoint.hpp"
#include "Checkpoint.hpp"
#include "LoomGraph.hpp"
#include "ResourceContext.hpp"
#include "SphereGpu.hpp"
#include "SphereRifts.hpp"
#include "SphereTypes.hpp"
#include "TerraneStrata.hpp"
#include "Timeline.hpp"
#include "content/HashSink.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace continuum::sphere
{

namespace
{
    constexpr std::string_view LiveSourcesBlock = "Host.LiveSources";
    constexpr std::string_view HeatBlock = "Host.Heat";
    constexpr std::string_view RiftTimesBlock = "Host.RiftTimes";
    constexpr std::string_view RiftEventsBlock = "Host.RiftEvents";
    constexpr std::string_view StartVolumeBlock = "Host.StartVolume";
    constexpr std::string_view DesertBlock = "Host.DesertMy";
    constexpr std::string_view DesertUntilBlock = "Host.DesertUntil";
    constexpr std::string_view VolcanoesBlock = "Host.Volcanoes";
    constexpr std::string_view VolcanoesUntilBlock = "Host.VolcanoesUntil";
    constexpr std::string_view PendingSeaBlock = "Pending.SeaState";
    constexpr std::string_view PendingLavaBlock = "Pending.VolcanoLava";
    constexpr std::string_view PendingWavesBlock = "Pending.WaveWear";
    constexpr std::string_view PendingMudBlock = "Pending.MudShare";
    constexpr std::string_view PendingSeaMudBlock = "Pending.SeaMudSource";
    constexpr std::string_view PendingTurnsBlock = "Pending.PlateTurn";
    constexpr std::string_view PendingRainBlock = "Pending.Rain";
    constexpr std::string_view PendingBasinsBlock = "Pending.BasinTarget";
    constexpr std::string_view PendingRiversBlock = "Pending.RiverWear";
    constexpr std::string_view PendingSourcesBlock = "Pending.NewSources";
    // Before the first update no volcano has moved.
    constexpr double k_NoUpdateYetMy = -1.0;

    static_assert(std::is_trivially_copyable_v<MantleSourceSpec>);
    static_assert(std::is_trivially_copyable_v<RiftEvent>);
    static_assert(std::is_trivially_copyable_v<Volcano>);

    template<typename T>
    [[nodiscard]] bool LoadBlock(const CheckpointReader& checkpoint,
                                 std::string_view name,
                                 std::vector<T>& out_values)
    {
        const std::optional<std::span<const std::byte>> block = checkpoint.Block(name);

        if (!block.has_value() || (block->size() % sizeof(T)) != 0u)
        {
            std::println(stderr, "PlanetContinuumSphere: the checkpoint has no valid block {}", name);
            return false;
        }

        out_values.resize(block->size() / sizeof(T));
        std::ranges::copy(*block, std::as_writable_bytes(std::span{ out_values }).begin());
        return true;
    }
}

foundation::content::Hash128 HashOfStart(const SphereMeshData& mesh, const SphereSceneData& scene) noexcept
{
    const std::array<double, 4> numbers
    {
        mesh.RadiusKm,
        scene.Time.StepMy(),
        scene.DriveBlendStartMy,
        scene.DriveBlendEndMy,
    };
    foundation::content::HashSink sink{};
    sink.WriteRawBytes(std::as_bytes(std::span{ numbers }));
    sink.WriteRawBytes(std::as_bytes(std::span{ scene.T0 }));
    sink.WriteRawBytes(std::as_bytes(std::span{ scene.Trait0 }));
    sink.WriteRawBytes(std::as_bytes(std::span{ scene.Mafic0 }));
    sink.WriteRawBytes(std::as_bytes(std::span{ scene.TerraneSeed }));
    sink.WriteRawBytes(std::as_bytes(std::span{ scene.DriveA }));
    sink.WriteRawBytes(std::as_bytes(std::span{ scene.DriveB }));
    sink.WriteRawBytes(std::as_bytes(std::span{ scene.MantleSourceRecords }));
    return sink.Finish();
}

std::optional<CheckpointReader> OpenCheckpointForRun(const std::filesystem::path& path,
                                                     const SphereMeshData& mesh,
                                                     SphereSceneData& scene)
{
    CheckpointResult<CheckpointReader> opened = CheckpointReader::Open(path);

    if (!opened.has_value())
    {
        std::println(stderr, "PlanetContinuumSphere: {}: {}", path.string(), ToString(opened.error()));
        return std::nullopt;
    }

    const CheckpointHeader& header = opened->Header();

    if (header.Order != mesh.Order)
    {
        std::println(stderr,
                     "PlanetContinuumSphere: {} has order {}, this run has order {}",
                     path.string(),
                     header.Order,
                     mesh.Order);
        return std::nullopt;
    }

    const foundation::content::Hash128 startHash = HashOfStart(mesh, scene);

    if (header.StartHash.Low != startHash.Low || header.StartHash.High != startHash.High)
    {
        std::println(stderr,
                     "PlanetContinuumSphere: {} comes from another start. Give the options of its run again.",
                     path.string());
        return std::nullopt;
    }

    if (header.Step < 0 || header.Step >= scene.Time.LastStep())
    {
        std::println(stderr, "PlanetContinuumSphere: {} is not before the end of this run", path.string());
        return std::nullopt;
    }

    scene.Time.StartAt(header.Step);
    return std::move(*opened);
}

HostRunState StartHostState(const SphereMeshData& mesh, const SphereSceneData& scene)
{
    double thicknessSum = 0.0;

    for (const float thickness : scene.T0)
    {
        thicknessSum += static_cast<double>(thickness);
    }

    return HostRunState
    {
        .LiveSources = scene.MantleSources,
        .HeatRifts = MakeHeatRiftState(0.0),
        .ActiveLipSource = -1,
        .StartVolumeKm3 = thicknessSum * mesh.CellAreaKm2,
        .DesertMy = std::vector<double>(planet::patch::k_TerraneIdCount, 0.0),
        .DesertUntilMy = 0.0,
        .Volcanic = VolcanoState{ .Volcanoes = {}, .LastMy = k_NoUpdateYetMy },
        .Pending = {},
    };
}

std::optional<HostRunState> LoadHostState(const CheckpointReader& checkpoint)
{
    HostRunState host
    {
        .LiveSources = {},
        .HeatRifts = MakeHeatRiftState(0.0),
        .ActiveLipSource = checkpoint.Header().ActiveLipSource,
        .StartVolumeKm3 = 0.0,
        .DesertMy = {},
        .DesertUntilMy = 0.0,
        .Volcanic = VolcanoState{ .Volcanoes = {}, .LastMy = k_NoUpdateYetMy },
        .Pending = {},
    };
    const size_t heatCells = host.HeatRifts.Heat.size();
    std::vector<double> times;
    std::vector<double> startVolume;
    std::vector<double> desertUntil;

    const bool loaded = LoadBlock(checkpoint, LiveSourcesBlock, host.LiveSources)
        && LoadBlock(checkpoint, HeatBlock, host.HeatRifts.Heat)
        && LoadBlock(checkpoint, RiftTimesBlock, times)
        && LoadBlock(checkpoint, RiftEventsBlock, host.HeatRifts.Events)
        && LoadBlock(checkpoint, StartVolumeBlock, startVolume)
        && LoadBlock(checkpoint, DesertBlock, host.DesertMy)
        && LoadBlock(checkpoint, DesertUntilBlock, desertUntil);
    const bool sizesFit =
        host.HeatRifts.Heat.size() == heatCells && times.size() == 2u && startVolume.size() == 1u
        && host.DesertMy.size() == planet::patch::k_TerraneIdCount && desertUntil.size() == 1u;

    if (!loaded || !sizesFit)
    {
        return std::nullopt;
    }

    host.HeatRifts.LastTimeMy = times[0];
    host.HeatRifts.LastRiftMy = times[1];
    host.StartVolumeKm3 = startVolume[0];
    host.DesertUntilMy = desertUntil[0];

    // Checkpoints from before the volcanoes do not have them. Such a run starts with none.
    if (checkpoint.Block(VolcanoesBlock).has_value())
    {
        std::vector<double> volcanoesUntil;

        if (!LoadBlock(checkpoint, VolcanoesBlock, host.Volcanic.Volcanoes)
            || !LoadBlock(checkpoint, VolcanoesUntilBlock, volcanoesUntil) || volcanoesUntil.size() != 1u)
        {
            return std::nullopt;
        }

        host.Volcanic.LastMy = volcanoesUntil[0];
    }

    // Older checkpoints have no waiting result. The first slow update of such a run applies its own at once.
    if (checkpoint.Block(PendingSeaBlock).has_value())
    {
        std::vector<float> sea;

        if (!LoadBlock(checkpoint, PendingSeaBlock, sea) || sea.size() != host.Pending.SeaState.size()
            || !LoadBlock(checkpoint, PendingLavaBlock, host.Pending.VolcanoLava)
            || !LoadBlock(checkpoint, PendingWavesBlock, host.Pending.WaveWear)
            || !LoadBlock(checkpoint, PendingBasinsBlock, host.Pending.BasinTarget)
            || !LoadBlock(checkpoint, PendingRiversBlock, host.Pending.RiverWear)
            || !LoadBlock(checkpoint, PendingSourcesBlock, host.Pending.NewSources))
        {
            return std::nullopt;
        }

        // Checkpoints from before the plate drift do not have it.
        if (checkpoint.Block(PendingTurnsBlock).has_value() && !LoadBlock(checkpoint, PendingTurnsBlock, host.Pending.PlateTurn))
        {
            return std::nullopt;
        }

        // nor those from before the rain
        if (checkpoint.Block(PendingRainBlock).has_value() && !LoadBlock(checkpoint, PendingRainBlock, host.Pending.Rain))
        {
            return std::nullopt;
        }

        // nor those from before mud stayed at home
        if (checkpoint.Block(PendingMudBlock).has_value() && !LoadBlock(checkpoint, PendingMudBlock, host.Pending.MudShare))
        {
            return std::nullopt;
        }

        // nor those from before rivers brought mud to the trenches
        if (checkpoint.Block(PendingSeaMudBlock).has_value() && !LoadBlock(checkpoint, PendingSeaMudBlock, host.Pending.SeaMudSource))
        {
            return std::nullopt;
        }

        std::ranges::copy(sea, host.Pending.SeaState.begin());
        host.Pending.IsThere = true;
    }

    return host;
}

bool SaveCheckpoint(ResourceContext& resources,
                    const loom::Graph& graph,
                    const SimResources& sim,
                    const SphereMeshData& mesh,
                    const Timeline& time,
                    const foundation::content::Hash128& start_hash,
                    const HostRunState& host,
                    const std::filesystem::path& out_dir,
                    foundation::io::MappedFile::StorageIntent storage)
{
    using HostBlock = std::pair<std::string_view, std::span<const std::byte>>;
    const std::array<double, 2> riftTimes{ host.HeatRifts.LastTimeMy, host.HeatRifts.LastRiftMy };
    const std::array<HostBlock, 19> hostBlocks
    {
        HostBlock{ LiveSourcesBlock, std::as_bytes(std::span{ host.LiveSources }) },
        HostBlock{ HeatBlock, std::as_bytes(std::span{ host.HeatRifts.Heat }) },
        HostBlock{ RiftTimesBlock, std::as_bytes(std::span{ riftTimes }) },
        HostBlock{ RiftEventsBlock, std::as_bytes(std::span{ host.HeatRifts.Events }) },
        HostBlock{ StartVolumeBlock, std::as_bytes(std::span{ &host.StartVolumeKm3, 1u }) },
        HostBlock{ DesertBlock, std::as_bytes(std::span{ host.DesertMy }) },
        HostBlock{ DesertUntilBlock, std::as_bytes(std::span{ &host.DesertUntilMy, 1u }) },
        HostBlock{ VolcanoesBlock, std::as_bytes(std::span{ host.Volcanic.Volcanoes }) },
        HostBlock{ VolcanoesUntilBlock, std::as_bytes(std::span{ &host.Volcanic.LastMy, 1u }) },
        HostBlock{ PendingSeaBlock, std::as_bytes(std::span{ host.Pending.SeaState }) },
        HostBlock{ PendingLavaBlock, std::as_bytes(std::span{ host.Pending.VolcanoLava }) },
        HostBlock{ PendingWavesBlock, std::as_bytes(std::span{ host.Pending.WaveWear }) },
        HostBlock{ PendingMudBlock, std::as_bytes(std::span{ host.Pending.MudShare }) },
        HostBlock{ PendingSeaMudBlock, std::as_bytes(std::span{ host.Pending.SeaMudSource }) },
        HostBlock{ PendingTurnsBlock, std::as_bytes(std::span{ host.Pending.PlateTurn }) },
        HostBlock{ PendingRainBlock, std::as_bytes(std::span{ host.Pending.Rain }) },
        HostBlock{ PendingBasinsBlock, std::as_bytes(std::span{ host.Pending.BasinTarget }) },
        HostBlock{ PendingRiversBlock, std::as_bytes(std::span{ host.Pending.RiverWear }) },
        HostBlock{ PendingSourcesBlock, std::as_bytes(std::span{ host.Pending.NewSources }) },
    };
    std::vector<CheckpointBlockSpec> specs;
    specs.reserve(sim.State.size() + hostBlocks.size());
    uint64_t largest = 0u;

    for (const StateBuffer& state : sim.State)
    {
        specs.push_back(CheckpointBlockSpec{ .Name = state.Name, .ByteSize = state.ByteSize });
        largest = std::max(largest, state.ByteSize);
    }

    for (const HostBlock& block : hostBlocks)
    {
        specs.push_back(CheckpointBlockSpec{ .Name = block.first, .ByteSize = block.second.size() });
    }

    const CheckpointMoment moment
    {
        .Order = mesh.Order,
        .CellCount = static_cast<uint32_t>(mesh.CellCount),
        .Step = time.Step(),
        .ActiveLipSource = host.ActiveLipSource,
        .StepMy = time.StepMy(),
        .StartHash = start_hash,
    };
    const std::filesystem::path path = out_dir / std::format("checkpoint_{:06.1f}my.ckpt", time.NowMy());
    CheckpointResult<CheckpointWriter> created = CheckpointWriter::Create(path, moment, specs, storage);

    if (!created.has_value())
    {
        std::println(stderr, "PlanetContinuumSphere: {}: {}", path.string(), ToString(created.error()));
        return false;
    }

    MappedBuffer staging{};

    if (!CreateReadbackBuffer(resources, largest, "Sphere.CheckpointReadback", staging))
    {
        return false;
    }

    bool read = true;

    for (const StateBuffer& state : sim.State)
    {
        read = read && ReadbackBytes(resources, graph, state.Buffer, staging, created->Block(state.Name));
    }

    for (const HostBlock& block : hostBlocks)
    {
        std::ranges::copy(block.second, created->Block(block.first).begin());
    }

    const bool destroyed = WaitAndDestroy(resources, staging.Handle);

    if (!read || !destroyed)
    {
        return false;
    }

    const CheckpointError finished = created->Finish();

    if (finished != CheckpointError::Success)
    {
        std::println(stderr, "PlanetContinuumSphere: {}: {}", path.string(), ToString(finished));
        return false;
    }

    const std::string pathText = path.string();
    std::cout << std::format("[checkpoint] t={:.2f} My step {}: {}\n", time.NowMy(), time.Step(), pathText);
    return true;
}

}
