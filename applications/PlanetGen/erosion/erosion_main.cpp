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

    const double baseDxM = patch.DxM;
    PatchData currentPatch = std::move(patch);
    LevelOutputs currentOut{};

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
            const int32_t zoom = (lvl == 1) ? 4 : 2;
            const double roiX = (lvl == 1) ? options.RoiCenterX : 0.5;
            const double roiY = (lvl == 1) ? options.RoiCenterY : 0.5;
            PatchData fine{};

            if (!UpsampleCascadeLevel(boot, currentPatch, currentOut, lvl, zoom, 512, roiX, roiY, options.FineUOctave, fine))
            {
                return 1;
            }

            currentPatch = std::move(fine);
            PrepareOceanFloor(currentPatch, options.ShelfWidthKm, false);
            levelOpts.DtYr = options.DtYr * (currentPatch.DxM / baseDxM) * options.FineTimeScale;
            levelOpts.PerturbM = options.FinePerturbM / static_cast<double>(lvl);
            levelOpts.BaseDiffusivity = options.FineDiffusivity;
            levelOpts.MaxDevM = (options.MaxDevM > 0.0) ? (options.MaxDevM / static_cast<double>(lvl)) : 0.0;
            levelOpts.GpuAmplify = false;
            // Coarse L0 owns the regional barrier/rainshadow; fine levels add local ridge-scale modulation on top.
            levelOpts.OrographicStrength = options.OrographicStrength * 0.35;
        }

        if (lvl < options.GlacialFirstLevel)
        {
            levelOpts.GlacialStrength = 0.0;
        }

        const double sigmaPx = (lvl == 0) ? 2.0 : 1.5;
        std::cout << std::format(
            "=== Cascade Level {} ({}x{}, dx={:.1f} m, dt={:.1f} yr, max_dev={:.1f} m) ===\n",
            lvl,
            currentPatch.Width,
            currentPatch.Height,
            currentPatch.DxM,
            levelOpts.DtYr,
            levelOpts.MaxDevM);

        if (!RunSingleLevel(boot, levelOpts, currentPatch, levelDir, sigmaPx, (lvl == 0) ? 1 : 4, currentOut))
        {
            return 1;
        }
    }

    return 0;
}
