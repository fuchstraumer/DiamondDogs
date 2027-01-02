#include "SphereRefine.hpp"
#include "CellSplit.hpp"
#include "Checkpoint.hpp"
#include "MarkerSplit.hpp"
#include "SphereCheckpoint.hpp"
#include "SphereConstants.hpp"
#include "SphereMesh.hpp"
#include "SphereOptions.hpp"
#include "SphereScene.hpp"
#include "SphereTypes.hpp"
#include "Timeline.hpp"
#include "content/HashSink.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iterator>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace continuum::sphere
{

namespace
{
    // How the four children get the state of their parent
    enum class SplitRule : uint8_t
    {
        Invalid = 0,
        Slope,         // a value or an amount in km, on a limited slope
        Share,         // a part of the crust: the slope belongs to its share of the thickness
        Velocity,
        OceanState,
        OceanHeight,   // follows from the ocean state
        CopyToChildren,
        Keep,          // not per cell
        SumsOverCells, // sums of km over all cells
        Markers,
    };

    struct BlockRule
    {
        std::string_view Name;
        SplitRule Rule;
    };

    // A block without a rule stops the split, so that new state cannot be forgotten.
    constexpr BlockRule k_BlockRules[]
    {
        { ThicknessKey.Name, SplitRule::Slope },
        { VolcKey.Name, SplitRule::Share },
        { TraitKey.Name, SplitRule::Share },
        { DamageKey.Name, SplitRule::Share },
        { CrustHeatKey.Name, SplitRule::Share },
        { MaficKey.Name, SplitRule::Share },
        { LipKey.Name, SplitRule::Share },
        { BasinFillKey.Name, SplitRule::Share },
        { LipDepositKey.Name, SplitRule::Slope },
        { EdotKey.Name, SplitRule::Slope },
        { FlexureOffsetKey.Name, SplitRule::Slope },
        { VelKey.Name, SplitRule::Velocity },
        { OceanStateKey.Name, SplitRule::OceanState },
        { OceanElevKey.Name, SplitRule::OceanHeight },
        { SlabKey.Name, SplitRule::CopyToChildren },
        // the slow update at the moment of the split makes these again
        { BasinTargetKey.Name, SplitRule::CopyToChildren },
        { RiverWearKey.Name, SplitRule::CopyToChildren },
        { VolcanoLavaKey.Name, SplitRule::CopyToChildren },
        { WaveWearKey.Name, SplitRule::CopyToChildren },
        { MudShareKey.Name, SplitRule::CopyToChildren },
        { SeaMudSourceKey.Name, SplitRule::CopyToChildren },
        { SeaMudKey.Name, SplitRule::CopyToChildren },
        { PlateTurnKey.Name, SplitRule::Keep },
        // its order is not that of the mesh
        { RainKey.Name, SplitRule::Keep },
        { ArcBKey.Name, SplitRule::CopyToChildren },
        { SeaStateKey.Name, SplitRule::Keep },
        { TerraneSeedKey.Name, SplitRule::CopyToChildren },
        // maps of the markers: only the frame at the moment of the split shows them
        { RockFamilyKey.Name, SplitRule::CopyToChildren },
        { FoldFieldKey.Name, SplitRule::CopyToChildren },
        { MarkerHistoryKey.Name, SplitRule::CopyToChildren },
        { VolcHistoryKey.Name, SplitRule::CopyToChildren },
        { TectHistoryKey.Name, SplitRule::CopyToChildren },
        { RockTimesKey.Name, SplitRule::CopyToChildren },
        { ArcBudgetKey.Name, SplitRule::SumsOverCells },
        { MantleSourcesKey.Name, SplitRule::Keep },
        { MarkerPoolKey.Name, SplitRule::Markers },
        { MarkerPageTableKey.Name, SplitRule::Markers },
        { MarkerTileCountKey.Name, SplitRule::Markers },
        { MarkerAllocatorKey.Name, SplitRule::Markers },
        { "Host.LiveSources", SplitRule::Keep },
        { "Host.Heat", SplitRule::Keep },
        { "Host.RiftTimes", SplitRule::Keep },
        { "Host.RiftEvents", SplitRule::Keep },
        { "Host.StartVolume", SplitRule::Keep },
        { "Host.DesertMy", SplitRule::Keep },
        { "Host.DesertUntil", SplitRule::Keep },
        { "Host.Volcanoes", SplitRule::Keep },
        { "Host.VolcanoesUntil", SplitRule::Keep },
        { "Pending.SeaState", SplitRule::Keep },
        { "Pending.VolcanoLava", SplitRule::CopyToChildren },
        { "Pending.WaveWear", SplitRule::CopyToChildren },
        { "Pending.MudShare", SplitRule::CopyToChildren },
        { "Pending.SeaMudSource", SplitRule::CopyToChildren },
        { "Pending.PlateTurn", SplitRule::Keep },
        { "Pending.Rain", SplitRule::Keep },
        { "Pending.BasinTarget", SplitRule::CopyToChildren },
        { "Pending.RiverWear", SplitRule::CopyToChildren },
        { "Pending.NewSources", SplitRule::Keep },
    };

    [[nodiscard]] SplitRule RuleOf(std::string_view block_name) noexcept;
    [[nodiscard]] uint64_t SplitByteSize(const CheckpointBlockSpec& block, SplitRule rule) noexcept;
    // The slow update nearest to the time of the coarse state, or nothing when none is within a coarse step
    [[nodiscard]] std::optional<int32_t> StepOfSplit(const Timeline& time,
                                                     const CheckpointHeader& coarse) noexcept;
    template<typename T>
    [[nodiscard]] std::span<const T> BlockAs(const CheckpointReader& checkpoint,
                                             std::string_view name) noexcept;
    template<typename T>
    [[nodiscard]] std::span<T> BlockAs(CheckpointWriter& checkpoint, std::string_view name) noexcept;
    void CopyToChildren(std::span<const std::byte> parents,
                        size_t cell_count,
                        std::span<std::byte> out_children);
    // Four times the cells have four times the sum of km. An amount of one step also has the length of the
    // step.
    void ScaleSums(std::span<const float> sums, double step_ratio, std::span<float> out_sums) noexcept;
    void SplitBlock(const SplitMeshes& meshes,
                    std::string_view name,
                    SplitRule rule,
                    double step_ratio,
                    const CheckpointReader& coarse,
                    CheckpointWriter& fine);
}

std::optional<std::filesystem::path> CheckpointOfThisOrder(const RunOptions& options,
                                                           const SphereMeshData& mesh,
                                                           const SphereSceneData& scene)
{
    const std::string pathText = options.ResumeFile.string();
    const CheckpointResult<CheckpointReader> coarse = CheckpointReader::Open(options.ResumeFile);

    if (!coarse.has_value())
    {
        std::println(stderr, "PlanetContinuumSphere: {}: {}", pathText, ToString(coarse.error()));
        return std::nullopt;
    }

    const CheckpointHeader& header = coarse->Header();

    if (header.Order + 1u != mesh.Order)
    {
        return options.ResumeFile;
    }

    if (options.OutDir.empty())
    {
        std::println(stderr, "PlanetContinuumSphere: a new order needs --out-dir");
        return std::nullopt;
    }

    const SphereMeshData coarseMesh = BuildSphereMesh(header.Order, mesh.RadiusKm);
    const foundation::content::Hash128 startHash =
        HashOfStart(coarseMesh, BuildSceneOfRun(options, coarseMesh));

    if (header.StartHash.Low != startHash.Low || header.StartHash.High != startHash.High)
    {
        std::println(stderr,
                     "PlanetContinuumSphere: {} comes from another start. Give the options of its run again.",
                     pathText);
        return std::nullopt;
    }

    const std::optional<int32_t> step = StepOfSplit(scene.Time, header);

    if (!step.has_value())
    {
        std::println(stderr,
                     "PlanetContinuumSphere: {} is too far from a slow update, so its order cannot change",
                     pathText);
        return std::nullopt;
    }

    const std::vector<CheckpointBlockSpec> coarseBlocks = coarse->Blocks();
    std::vector<CheckpointBlockSpec> fineBlocks;
    fineBlocks.reserve(coarseBlocks.size());

    for (const CheckpointBlockSpec& block : coarseBlocks)
    {
        const SplitRule rule = RuleOf(block.Name);

        if (rule == SplitRule::Invalid)
        {
            std::println(stderr, "PlanetContinuumSphere: no rule to split the block {}", block.Name);
            return std::nullopt;
        }

        fineBlocks.push_back(
            CheckpointBlockSpec{ .Name = block.Name, .ByteSize = SplitByteSize(block, rule) });
    }

    const CheckpointMoment moment
    {
        .Order = mesh.Order,
        .CellCount = static_cast<uint32_t>(mesh.CellCount),
        .Step = *step,
        .ActiveLipSource = header.ActiveLipSource,
        .StepMy = scene.Time.StepMy(),
        .StartHash = HashOfStart(mesh, scene),
    };
    const double timeMy = static_cast<double>(*step) * scene.Time.StepMy();
    const std::filesystem::path finePath =
        options.OutDir / std::format("checkpoint_{:06.1f}my_order{}.ckpt", timeMy, mesh.Order);
    std::error_code ignored{};
    std::filesystem::create_directories(options.OutDir, ignored);
    CheckpointResult<CheckpointWriter> fine = 
        CheckpointWriter::Create(finePath, moment, fineBlocks, StorageOfFiles(options));

    if (!fine.has_value())
    {
        std::println(stderr, "PlanetContinuumSphere: {}: {}", finePath.string(), ToString(fine.error()));
        return std::nullopt;
    }

    const SplitMeshes meshes{ .Coarse = coarseMesh, .Fine = mesh };
    const double stepRatio = scene.Time.StepMy() / header.StepMy;
    // the other blocks need the thickness of the children, and the height of the sea floor needs its age
    SplitBlock(meshes, ThicknessKey.Name, SplitRule::Slope, stepRatio, *coarse, *fine);
    SplitBlock(meshes, OceanStateKey.Name, SplitRule::OceanState, stepRatio, *coarse, *fine);

    for (const CheckpointBlockSpec& block : coarseBlocks)
    {
        const bool isDone = block.Name == ThicknessKey.Name || block.Name == OceanStateKey.Name;
        const SplitRule rule = RuleOf(block.Name);

        if (!isDone && rule != SplitRule::Markers)
        {
            SplitBlock(meshes, block.Name, rule, stepRatio, *coarse, *fine);
        }
    }

    if (coarse->Block(MarkerPoolKey.Name).has_value())
    {
        const MarkerTiles markers
        {
            .Pool = BlockAs<MarkerRecordHost>(*coarse, MarkerPoolKey.Name),
            .PageTable = BlockAs<uint32_t>(*coarse, MarkerPageTableKey.Name),
            .TileCount = BlockAs<uint32_t>(*coarse, MarkerTileCountKey.Name),
            .Allocator = BlockAs<int32_t>(*coarse, MarkerAllocatorKey.Name),
        };
        const MarkerTilesOut fineMarkers
        {
            .Pool = BlockAs<MarkerRecordHost>(*fine, MarkerPoolKey.Name),
            .PageTable = BlockAs<uint32_t>(*fine, MarkerPageTableKey.Name),
            .TileCount = BlockAs<uint32_t>(*fine, MarkerTileCountKey.Name),
            .Allocator = BlockAs<int32_t>(*fine, MarkerAllocatorKey.Name),
        };
        const std::span<const float> thickness = BlockAs<float>(*fine, ThicknessKey.Name);
        const MarkerSplitStats stats = SplitMarkers(meshes, thickness, markers, fineMarkers);
        std::println("[order {}] markers: {} kept, {} copied, {} lost",
                     mesh.Order,
                     stats.Kept,
                     stats.Copied,
                     stats.Lost);
    }

    const CheckpointError finished = fine->Finish();

    if (finished != CheckpointError::Success)
    {
        std::println(stderr, "PlanetContinuumSphere: {}: {}", finePath.string(), ToString(finished));
        return std::nullopt;
    }

    const double coarseTimeMy = static_cast<double>(header.Step) * header.StepMy;
    std::println("[order {}] {:.3f} My of order {} goes on as {:.3f} My: {}",
                 mesh.Order,
                 coarseTimeMy,
                 header.Order,
                 timeMy,
                 finePath.string());
    return finePath;
}

namespace
{
    SplitRule RuleOf(std::string_view block_name) noexcept
    {
        const BlockRule* const found = std::ranges::find(k_BlockRules, block_name, &BlockRule::Name);
        return (found != std::end(k_BlockRules)) ? found->Rule : SplitRule::Invalid;
    }

    uint64_t SplitByteSize(const CheckpointBlockSpec& block, SplitRule rule) noexcept
    {
        constexpr uint64_t k_AllocatorHeaderBytes = uint64_t{ k_MarkerAllocHeaderInts } * sizeof(int32_t);

        if (rule == SplitRule::Keep || rule == SplitRule::SumsOverCells)
        {
            return block.ByteSize;
        }

        if (block.Name == MarkerAllocatorKey.Name)
        {
            return k_AllocatorHeaderBytes + ((block.ByteSize - k_AllocatorHeaderBytes) * 4u);
        }

        return block.ByteSize * 4u;
    }

    std::optional<int32_t> StepOfSplit(const Timeline& time, const CheckpointHeader& coarse) noexcept
    {
        const double coarseTimeMy = static_cast<double>(coarse.Step) * coarse.StepMy;
        const auto distanceMy = [&time, coarseTimeMy](int32_t step)
        {
            return std::abs((static_cast<double>(step) * time.StepMy()) - coarseTimeMy);
        };
        const std::span<const int32_t> slowSteps = time.DueSteps(TimelineListener::SlowProcesses);
        const int32_t nearest = *std::ranges::min_element(slowSteps, {}, distanceMy);
        return (distanceMy(nearest) <= coarse.StepMy) ? std::optional{ nearest } : std::nullopt;
    }

    template<typename T>
    std::span<const T> BlockAs(const CheckpointReader& checkpoint, std::string_view name) noexcept
    {
        const std::span<const std::byte> bytes =
            checkpoint.Block(name).value_or(std::span<const std::byte>{});
        return std::span{ reinterpret_cast<const T*>(bytes.data()), bytes.size() / sizeof(T) };
    }

    template<typename T>
    std::span<T> BlockAs(CheckpointWriter& checkpoint, std::string_view name) noexcept
    {
        const std::span<std::byte> bytes = checkpoint.Block(name);
        return std::span{ reinterpret_cast<T*>(bytes.data()), bytes.size() / sizeof(T) };
    }

    void CopyToChildren(std::span<const std::byte> parents,
                        size_t cell_count,
                        std::span<std::byte> out_children)
    {
        const size_t cellBytes = parents.size() / cell_count; // 0 for a process that is off

        for (size_t child = 0u; child < cell_count * 4u; ++child)
        {
            const std::span<const std::byte> parent = parents.subspan((child / 4u) * cellBytes, cellBytes);
            std::ranges::copy(parent, out_children.subspan(child * cellBytes, cellBytes).begin());
        }
    }

    void ScaleSums(std::span<const float> sums, double step_ratio, std::span<float> out_sums) noexcept
    {
        // each row: two amounts of one step, then the two parts of a sum over the whole run
        for (size_t i = 0u; i < sums.size(); ++i)
        {
            const bool isOfOneStep = (i % 4u) < 2u;
            const double scale = isOfOneStep ? (4.0 * step_ratio) : 4.0;
            out_sums[i] = static_cast<float>(static_cast<double>(sums[i]) * scale);
        }
    }

    void SplitBlock(const SplitMeshes& meshes,
                    std::string_view name,
                    SplitRule rule,
                    double step_ratio,
                    const CheckpointReader& coarse,
                    CheckpointWriter& fine)
    {
        const std::span<const float> parents = BlockAs<float>(coarse, name);
        const std::span<float> children = BlockAs<float>(fine, name);
        const std::span<const float> parentThickness = BlockAs<float>(coarse, ThicknessKey.Name);
        const std::span<const float> childThickness = BlockAs<float>(fine, ThicknessKey.Name);

        switch (rule)
        {
        case SplitRule::Slope:
            SplitValues(meshes, 1, parents, children);
            break;
        case SplitRule::Share:
            SplitShares(meshes, parentThickness, childThickness, parents, children);
            break;
        case SplitRule::Velocity:
            SplitValues(meshes, 4, parents, children);
            ProjectVelocitiesToGround(meshes.Fine, children);
            break;
        case SplitRule::OceanState:
            SplitOceanState(meshes, parentThickness, childThickness, parents, children);
            break;
        case SplitRule::OceanHeight:
            SeaFloorHeights(childThickness, BlockAs<float>(fine, OceanStateKey.Name), children);
            break;
        case SplitRule::CopyToChildren:
            CopyToChildren(*coarse.Block(name), meshes.Coarse.CellDirs.size(), fine.Block(name));
            break;
        case SplitRule::Keep:
            std::ranges::copy(*coarse.Block(name), fine.Block(name).begin());
            break;
        case SplitRule::SumsOverCells:
            ScaleSums(parents, step_ratio, children);
            break;
        case SplitRule::Markers:
        case SplitRule::Invalid:
            break;
        }
    }
}

}
