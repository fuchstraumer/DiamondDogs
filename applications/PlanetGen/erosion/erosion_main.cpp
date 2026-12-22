#include "ErosionCascade.hpp"
#include "ErosionCascadeGpu.hpp"
#include "ErosionFft.hpp"
#include "ErosionIo.hpp"
#include "ErosionLevel.hpp"
#include "ErosionOptions.hpp"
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
#include <span>
#include <utility>

int main(int argc, char** argv)
{
    using namespace planet::erosion;
    foundation::process::InstallCrashReport();

    const std::span<char* const> arguments{ argv, static_cast<size_t>(argc) };
    RunOptions options = DefaultOptions();

    if (!ParseOptions(arguments, options))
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

    PatchData patch{};

    if (!LoadPatchDirectory(options.PatchDir, options.StrataModelPath, patch))
    {
        return 1;
    }

    PrepareOceanFloor(patch, options.ShelfWidthKm, true);

    if (options.CascadeLevels <= 1)
    {
        LevelOutputs outState{};
        return RunSingleLevel(boot, options, patch, options.OutputDir, 2.0, 1, outState) ? 0 : 1;
    }

    // Cascade time rule: every level ends at the same time. Level 0 covers the whole run; level l >= 1 covers the last
    // (levels - l) x FineResponseTimes / BaseK years, and starts from the coarser level's state at that time, not from
    // its end state. Both levels then hold the same uplift and differ only in how finely they erode.
    const auto levelSpanYr = [&options](int32_t lvl)
    {
        if (lvl == 0)
        {
            return static_cast<double>(options.Steps) * options.DtYr;
        }

        return static_cast<double>(options.CascadeLevels - lvl) * options.FineResponseTimes / options.BaseK;
    };

    PatchData currentPatch = std::move(patch);
    LevelOutputs currentOut{};
    LevelOutputs snapshotOut{};

    for (int32_t lvl = 0; lvl < options.CascadeLevels; ++lvl)
    {
        RunOptions levelOpts = options;
        const std::filesystem::path levelDir = options.OutputDir / std::format("level_{}", lvl);

        if (lvl == 0)
        {
            levelOpts.MaxDevM = 0.0;
        }
        else
        {
            // Three levels: 1250 -> 312.5 -> 156.25 m (x4, then x2). Four levels: x2 at every step, with 625 m between
            // L0 and the old L1, so each fine level needs a smaller K correction (calibrate_coarse.py).
            const int32_t zoom = ((lvl == 1) && (options.CascadeLevels < 4)) ? 4 : 2;
            const double roiX = (lvl == 1) ? options.RoiCenterX : 0.5;
            const double roiY = (lvl == 1) ? options.RoiCenterY : 0.5;
            PatchData fine{};

            if (!UpsampleCascadeLevel(boot, currentPatch, snapshotOut, lvl, zoom, 512, roiX, roiY, options.FineUOctave, fine))
            {
                return 1;
            }

            if (options.AnchorBlock > 0)
            {
                BuildAnchorTarget(currentPatch, currentOut, zoom, options.AnchorBlock, levelSpanYr(lvl), fine);
            }

            BuildEdgeInflow(currentPatch, currentOut, levelSpanYr(lvl), fine);

            if (options.EdgeFollow)
            {
                BuildEdgeHistory(currentPatch, currentOut, levelSpanYr(lvl), fine);
            }

            currentPatch = std::move(fine);
            PrepareOceanFloor(currentPatch, options.ShelfWidthKm, false);
            levelOpts.DtYr = levelSpanYr(lvl) / static_cast<double>(options.Steps);
            levelOpts.PerturbM = options.FinePerturbM / static_cast<double>(lvl);
            levelOpts.BaseDiffusivity = options.FineDiffusivity;
            levelOpts.MaxDevM = (options.MaxDevM > 0.0) ? (options.MaxDevM / static_cast<double>(lvl)) : 0.0;
            levelOpts.GpuAmplify = false;
            // Coarse L0 owns the regional barrier/rainshadow; fine levels add local ridge-scale modulation on top.
            levelOpts.OrographicStrength = options.OrographicStrength * 0.35;
        }

        if (static_cast<size_t>(lvl) < options.LevelKScale.size())
        {
            levelOpts.BaseK = options.BaseK * options.LevelKScale[static_cast<size_t>(lvl)];
        }

        if (lvl < options.GlacialFirstLevel)
        {
            levelOpts.GlacialStrength = 0.0;
        }

        const double sigmaPx = (lvl == 0) ? 2.0 : 1.5;
        const int32_t octaves = (lvl == 0) ? 1 : 4;

        if (lvl + 1 < options.CascadeLevels)
        {
            const int32_t replaySteps = static_cast<int32_t>(std::lround(levelSpanYr(lvl + 1) / levelOpts.DtYr));
            RunOptions snapshotOpts = levelOpts;
            snapshotOpts.Steps = options.Steps - replaySteps;
            levelOpts.RecordFromStep = snapshotOpts.Steps;
            snapshotOpts.Audit = false;

            if (snapshotOpts.Steps < 1)
            {
                std::cerr << std::format("PlanetErosionPatch: level {} spans {:.0f} yr, shorter than the {:.0f} yr that level {} replays\n",
                                         lvl, levelSpanYr(lvl), levelSpanYr(lvl + 1), lvl + 1);
                return 1;
            }

            std::cout << std::format("=== Cascade Level {} snapshot at step {} (level {} replays the last {:.0f} yr) ===\n",
                                     lvl, snapshotOpts.Steps, lvl + 1, levelSpanYr(lvl + 1));
            PatchData snapshotPatch = currentPatch;

            if (!RunSingleLevel(boot, snapshotOpts, snapshotPatch, levelDir / "snapshot", sigmaPx, octaves, snapshotOut))
            {
                return 1;
            }
        }
        std::cout << std::format(
            "=== Cascade Level {} ({}x{}, dx={:.1f} m, dt={:.1f} yr, max_dev={:.1f} m) ===\n",
            lvl,
            currentPatch.Width,
            currentPatch.Height,
            currentPatch.DxM,
            levelOpts.DtYr,
            levelOpts.MaxDevM);

        if (!RunSingleLevel(boot, levelOpts, currentPatch, levelDir, sigmaPx, octaves, currentOut))
        {
            return 1;
        }
    }

    return 0;
}
