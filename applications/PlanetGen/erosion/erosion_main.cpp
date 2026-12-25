#include "DescriptorFile.hpp"
#include "ErosionCascade.hpp"
#include "ErosionCascadeGpu.hpp"
#include "ErosionFft.hpp"
#include "ErosionIo.hpp"
#include "ErosionLevel.hpp"
#include "ErosionOptions.hpp"
#include "ErosionPlanet.hpp"
#include "ErosionTileTree.hpp"
#include "ErosionTypes.hpp"
#include "DeviceConfig.hpp"
#include "HeadlessBoot.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "SpineNeeds.hpp"
#include "process/CrashReport.hpp"
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <expected>
#include <span>
#include <optional>
#include <string>
#include <utility>

namespace
{
    using namespace planet::erosion;

    // Levels under the patch of --patch-dir: 0 is that patch, -1 its parent.
    [[nodiscard]] int32_t LevelUnderPatch(const RunOptions& options, int32_t level) noexcept;
    // Every level ends at the same time. The patch and its parent cover the whole run. A level under the patch covers the
    // last (levels - level) x FineResponseTimes / RiverK years, and starts from its parent's state at that time, not from
    // its end state. Both levels then hold the same uplift and differ only in how finely they erode.
    [[nodiscard]] double LevelSpanYr(const RunOptions& options, int32_t level) noexcept;
    // A node's own inputs: from its folder, or upsampled from its parent.
    [[nodiscard]] bool MakeNode(HeadlessBoot& boot,
                                const RunOptions& options,
                                int32_t level,
                                const PatchData& parent,
                                const LevelOutputs& parent_state,
                                PatchData& out_node);
    [[nodiscard]] bool MakeLevelOptions(const RunOptions& options, int32_t level, RunOptions& out_options);
    // Makes one level from the level above it, runs it and writes it.
    [[nodiscard]] bool RunNode(HeadlessBoot& boot,
                               const RunOptions& options,
                               int32_t level,
                               const std::filesystem::path& out_dir,
                               const PatchData& parent,
                               const LevelOutputs& parent_state,
                               PatchData& out_node,
                               LevelOutputs& out_state);
    [[nodiscard]] bool RunCascade(HeadlessBoot& boot, const RunOptions& options);
    // The parent of the patch, the patch, and then each tile once, from the state of its parent.
    [[nodiscard]] bool RunTileTree(HeadlessBoot& boot, const RunOptions& options, const TileTree& tree);
    [[nodiscard]] bool RunTiles(HeadlessBoot& boot,
                                const RunOptions& options,
                                const TileTree& tree,
                                std::span<const int32_t> tiles,
                                const PatchData& parent,
                                const LevelOutputs& parent_state);
    // Takes the planet that the patch stored. The parent patch must be from the same planet.
    [[nodiscard]] bool ApplyPlanet(RunOptions& io_options);
    [[nodiscard]] bool ReadPatchPlanet(const std::filesystem::path& patch_dir, planet::PlanetConstants& out_world);
}

int main(int argc, char** argv)
{
    foundation::process::InstallCrashReport();

    const std::span<char* const> arguments{ argv, static_cast<size_t>(argc) };
    RunOptions options = DefaultOptions();
    const ParseOptionsResult parseRes = ParseOptions(arguments, options);

    if (parseRes == ParseOptionsResult::HelpRequested)
    {
        return 0;
    }

    if (parseRes != ParseOptionsResult::Success)
    {
        return 1;
    }

    std::optional<TileTree> tree;

    if (!options.TileTreePath.empty())
    {
        std::expected<TileTree, std::string> loaded = LoadTileTree(options.TileTreePath);

        if (!loaded.has_value())
        {
            std::cerr << std::format("PlanetErosionPatch: --tile-tree: {}\n", loaded.error());
            return 1;
        }

        tree = std::move(*loaded);
        options.CascadeLevels = (options.ParentDir.empty() ? 1 : 2) + tree->Depth;
    }

    if (!options.FftSelftestDir.has_value() && !ApplyPlanet(options))
    {
        return 1;
    }

    HeadlessBoot boot{};
    bootstrap::DeviceConfig deviceConfig{};
    deviceConfig.Validation = options.ValidationFull ? rhi::ValidationLayers::Full : rhi::ValidationLayers::None;
    deviceConfig.ApplicationName = "PlanetErosionPatch";

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = PLANET_EROSION_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    if (!StartHeadlessBoot(boot, std::span{ argv, 1u }, k_Bundles, bootstrap::ShaderObjectNeeds(), deviceConfig))
    {
        return 1;
    }

    if (options.FftSelftestDir.has_value())
    {
        return RunFftSelfTest(boot, *options.FftSelftestDir) ? 0 : 1;
    }

    if (tree.has_value())
    {
        return RunTileTree(boot, options, *tree) ? 0 : 1;
    }

    if (options.CascadeLevels <= 1)
    {
        PatchData patch{};

        if (!LoadPatchDirectory(options.PatchDir, options.StrataModelPath, patch))
        {
            return 1;
        }

        ApplyRockDials(options, patch);
        PrepareOceanFloor(patch, options.ShelfWidthKm, true);
        LevelOutputs outState{};
        return RunSingleLevel(boot, options, patch, options.OutputDir, 2.0, 1, outState) ? 0 : 1;
    }

    return RunCascade(boot, options) ? 0 : 1;
}

namespace
{
    int32_t LevelUnderPatch(const RunOptions& options, int32_t level) noexcept
    {
        return options.ParentDir.empty() ? level : (level - 1);
    }

    double LevelSpanYr(const RunOptions& options, int32_t level) noexcept
    {
        if (LevelUnderPatch(options, level) <= 0)
        {
            return static_cast<double>(options.Steps) * options.DtYr;
        }

        return static_cast<double>(options.CascadeLevels - level) * options.FineResponseTimes / RiverK(options.BaseK, options.World);
    }

    bool MakeNode(HeadlessBoot& boot,
                  const RunOptions& options,
                  int32_t level,
                  const PatchData& parent,
                  const LevelOutputs& parent_state,
                  PatchData& out_node)
    {
        const int32_t underPatch = LevelUnderPatch(options, level);

        if (underPatch < 0)
        {
            // The layers of a parent have their own datum, so its folder has its own model.
            const std::optional<std::filesystem::path> strata = options.StrataModelPath.has_value()
                ? std::optional<std::filesystem::path>{ options.ParentDir / "strata_model.json" }
                : std::nullopt;
            const bool loaded = LoadPatchDirectory(options.ParentDir, strata, out_node);
            ApplyRockDials(options, out_node);
            return loaded;
        }

        if (underPatch == 0)
        {
            const bool loaded = LoadPatchDirectory(options.PatchDir, options.StrataModelPath, out_node);
            ApplyRockDials(options, out_node);
            return loaded;
        }

        // Two levels under the patch: 1250 -> 312.5 -> 156.25 m (x4, then x2). Three: x2 at every step, with 625 m between,
        // so each level adds less detail.
        const int32_t levelsUnderPatch = LevelUnderPatch(options, options.CascadeLevels - 1);
        const bool isTile = !options.TileTreePath.empty();
        const int32_t zoom = ((underPatch == 1) && (levelsUnderPatch < 3) && !isTile) ? 4 : 2;
        const double roiX = (underPatch == 1 || isTile) ? options.RoiCenterX : 0.5;
        const double roiY = (underPatch == 1 || isTile) ? options.RoiCenterY : 0.5;
        return UpsampleCascadeLevel(boot, parent, parent_state.NextStart, underPatch, zoom, options.TileCells, roiX, roiY, options.FineUOctave, options.LevelBend, out_node);
    }

    bool ApplyPlanet(RunOptions& io_options)
    {
        if (!ReadPatchPlanet(io_options.PatchDir, io_options.World))
        {
            return false;
        }

        if (!io_options.ParentDir.empty())
        {
            planet::PlanetConstants parentWorld{};

            if (!ReadPatchPlanet(io_options.ParentDir, parentWorld))
            {
                return false;
            }

            if (parentWorld != io_options.World)
            {
                std::cerr << std::format("PlanetErosionPatch: {} and its parent {} are from two different planets\n",
                                         io_options.PatchDir.string(),
                                         io_options.ParentDir.string());
                return false;
            }
        }

        if (io_options.PlateKm == k_PlateOfPlanet)
        {
            io_options.PlateKm = io_options.World.ElasticThicknessKm;
        }

        return true;
    }

    bool ReadPatchPlanet(const std::filesystem::path& patch_dir, planet::PlanetConstants& out_world)
    {
        out_world = planet::MakePlanetConstants(planet::PlanetDescriptor{});
        const std::filesystem::path metaPath = patch_dir / "patch_meta.json";

        // a synthetic patch can come without this file
        if (!std::filesystem::exists(metaPath))
        {
            return true;
        }

        const std::optional<planet::DescriptorResult> recorded = planet::LoadRecordedPlanet(metaPath);

        if (!recorded.has_value())
        {
            return true;
        }

        for (const planet::DescriptorIssue& issue : recorded->Issues)
        {
            std::cerr << std::format("PlanetErosionPatch: {}: {}: {}\n", metaPath.string(), issue.Field, issue.Message);
        }

        if (!recorded->Succeeded())
        {
            return false;
        }

        out_world = planet::MakePlanetConstants(recorded->Descriptor);
        std::cout << std::format("[planet] {}: gravity {:.2f} m/s2, plate {:.0f} km\n",
                                 recorded->Descriptor.Name,
                                 out_world.GravityMPerS2,
                                 out_world.ElasticThicknessKm);

        return true;
    }

    bool MakeLevelOptions(const RunOptions& options, int32_t level, RunOptions& out_options)
    {
        const int32_t underPatch = LevelUnderPatch(options, level);
        out_options = options;

        if (underPatch < 0)
        {
            // The relief would drain the wide, shallow lakes of a parent, and the patch gets them from it.
            out_options.StartReliefM = 0.0;
        }

        if (underPatch <= 0)
        {
            out_options.MaxDevM = 0.0;
        }
        else
        {
            out_options.DtYr = LevelSpanYr(options, level) / static_cast<double>(options.Steps);
            out_options.PerturbM = options.FinePerturbM / static_cast<double>(underPatch);
            // The relief of the level above holds it already.
            out_options.StartReliefM = 0.0;
            out_options.BaseDiffusivity = options.FineDiffusivity;
            out_options.MaxDevM = (options.MaxDevM > 0.0) ? (options.MaxDevM / static_cast<double>(underPatch)) : 0.0;
        }

        // The amplification keeps the mean of U over 25 km, so the plain U of a parent is the mean of its child's.
        out_options.GpuAmplify = options.GpuAmplify && (underPatch == 0);

        if (underPatch < options.GlacialFirstLevel)
        {
            out_options.GlacialStrength = 0.0;
        }

        out_options.RecordFrames = level + 1 < options.CascadeLevels;
        out_options.RecordFromStep = 0;

        if (out_options.RecordFrames && (underPatch >= 0))
        {
            // The next level starts from this level's state after this step.
            const double nextSpanYr = LevelSpanYr(options, level + 1);
            const int32_t replaySteps = static_cast<int32_t>(std::lround(nextSpanYr / out_options.DtYr));
            out_options.RecordFromStep = options.Steps - replaySteps;

            if (out_options.RecordFromStep < 1)
            {
                std::cerr << std::format("PlanetErosionPatch: level {} spans {:.0f} yr, shorter than the {:.0f} yr that level {} replays\n",
                                         level, LevelSpanYr(options, level), nextSpanYr, level + 1);
                return false;
            }
        }

        return true;
    }

    bool RunNode(HeadlessBoot& boot,
                 const RunOptions& options,
                 int32_t level,
                 const std::filesystem::path& out_dir,
                 const PatchData& parent,
                 const LevelOutputs& parent_state,
                 PatchData& out_node,
                 LevelOutputs& out_state)
    {
        const int32_t underPatch = LevelUnderPatch(options, level);
        RunOptions levelOptions{};
        PatchData next{};

        if (!MakeLevelOptions(options, level, levelOptions) || !MakeNode(boot, options, level, parent, parent_state, next))
        {
            return false;
        }

        PrepareOceanFloor(next, options.ShelfWidthKm, underPatch <= 0);

        if (level > 0)
        {
            next.StartYr = (underPatch > 0) ? (parent.StartYr + parent_state.NextStartYr) : 0.0;
            const ParentLink link
            {
                .SpanYr = LevelSpanYr(options, level),
                .AnchorBlock = (underPatch == 0) ? options.ParentAnchorBlock : options.AnchorBlock,
                .AnchorRock = options.AnchorRock,
                .EdgeFollow = options.EdgeFollow,
            };

            if (!ConnectToParent(parent, parent_state, link, next))
            {
                return false;
            }
        }

        out_node = std::move(next);
        std::cout << std::format(
            "=== Cascade Level {} ({}x{}, dx={:.1f} m, dt={:.1f} yr, max_dev={:.1f} m) ===\n",
            level,
            out_node.Width,
            out_node.Height,
            out_node.DxM,
            levelOptions.DtYr,
            levelOptions.MaxDevM);

        const double sigmaPx = (underPatch <= 0) ? 2.0 : 1.5;
        const int32_t octaves = (underPatch <= 0) ? 1 : 4;
        return RunSingleLevel(boot, levelOptions, out_node, out_dir, sigmaPx, octaves, out_state);
    }

    bool RunCascade(HeadlessBoot& boot, const RunOptions& options)
    {
        PatchData node{};
        LevelOutputs state{};

        for (int32_t level = 0; level < options.CascadeLevels; ++level)
        {
            PatchData next{};
            LevelOutputs nextState{};

            if (!RunNode(boot, options, level, options.OutputDir / std::format("level_{}", level), node, state, next, nextState))
            {
                return false;
            }

            node = std::move(next);
            state = std::move(nextState);
        }

        return true;
    }

    bool RunTileTree(HeadlessBoot& boot, const RunOptions& options, const TileTree& tree)
    {
        PatchData node{};
        LevelOutputs state{};
        const int32_t patchLevels = options.ParentDir.empty() ? 1 : 2;

        for (int32_t level = 0; level < patchLevels; ++level)
        {
            PatchData next{};
            LevelOutputs nextState{};

            if (!RunNode(boot, options, level, options.OutputDir / std::format("level_{}", level), node, state, next, nextState))
            {
                return false;
            }

            node = std::move(next);
            state = std::move(nextState);
        }

        return RunTiles(boot, options, tree, tree.Roots, node, state);
    }

    bool RunTiles(HeadlessBoot& boot,
                  const RunOptions& options,
                  const TileTree& tree,
                  std::span<const int32_t> tiles,
                  const PatchData& parent,
                  const LevelOutputs& parent_state)
    {
        for (const int32_t index : tiles)
        {
            const ErosionTile& tile = tree.Tiles[static_cast<size_t>(index)];
            RunOptions tileOptions = options;
            tileOptions.RoiCenterX = tile.CenterX;
            tileOptions.RoiCenterY = tile.CenterY;
            tileOptions.TileCells = tile.Cells;
            PatchData node{};
            LevelOutputs state{};
            const int32_t level = (options.ParentDir.empty() ? 0 : 1) + tile.Depth;
            std::cout << std::format("=== Tile {} ===\n", tile.Id);

            if (!RunNode(boot, tileOptions, level, options.OutputDir / tile.Id, parent, parent_state, node, state) ||
                !RunTiles(boot, options, tree, tile.Children, node, state))
            {
                return false;
            }
        }

        return true;
    }
}
