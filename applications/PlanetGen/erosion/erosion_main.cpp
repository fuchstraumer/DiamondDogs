#include "ErosionAmplifyPrep.hpp"
#include "ErosionCascade.hpp"
#include "ErosionGraph.hpp"
#include "ErosionIo.hpp"
#include "ErosionOptions.hpp"
#include "ErosionTypes.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceFilter.hpp"
#include "FramePlan.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiHandle.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "SpineNeeds.hpp"
#include "geo/Strata.hpp"
#include "process/CrashReport.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <numbers>
#include <optional>
#include <ratio>
#include <span>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace
{
    constexpr int32_t k_FrameSlots = 2;

    struct SimBuffers
    {
        GraphicsResource Uniforms;
        GraphicsResource StrataModel;
        GraphicsResource UpliftRate;
        GraphicsResource KMult;
        GraphicsResource Precip;
        GraphicsResource OceanBase;
        GraphicsResource EdgeInflow;
        GraphicsResource CoarseRefH;
        GraphicsResource BedrockH;
        GraphicsResource SedimentH;
        GraphicsResource IceH;
        GraphicsResource WearH;
        GraphicsResource SedProvenance;
        GraphicsResource TransportDist;
        GraphicsResource WaterH;
        GraphicsResource DrainArea;
        GraphicsResource RockLayer;
        GraphicsResource StepState;
        GraphicsResource AmpUniforms;
        GraphicsResource AmpStrikeE;
        GraphicsResource AmpStrikeN;
        GraphicsResource AmpBandStrength;
        GraphicsResource AmpWavelengthKm;
        GraphicsResource AmpEdot;
        GraphicsResource AmpExhumation;
        GraphicsResource AmpBasinFill;
        GraphicsResource AmpVolcanoSites;
        GraphicsResource Readback;
    };

    void PrintDiagnostics(const loom::CollectingSink& sink);
    [[nodiscard]] bool CreateAndSupplyBufferBytes(ResourceContext& resources,
                                                  loom::Graph& graph,
                                                  loom::ResourceKey<loom::Buffer> key,
                                                  std::span<const std::byte> initial_bytes,
                                                  BufferUsageBits usage,
                                                  ResourceDomain domain,
                                                  std::string_view name,
                                                  GraphicsResource& out_handle);
    [[nodiscard]] bool CreateReadbackBuffer(ResourceContext& resources,
                                            uint64_t byte_size,
                                            std::string_view name,
                                            GraphicsResource& out_handle);
    [[nodiscard]] bool TickPassGroup(loom::Graph& graph,
                                     ResourceContext& resources,
                                     loom::PassGroupKey group_key);
    [[nodiscard]] bool ReadbackBytes(ResourceContext& resources,
                                     const loom::Graph& graph,
                                     GraphicsResource src,
                                     GraphicsResource staging,
                                     std::span<std::byte> dst);
    void DestroyBuffers(ResourceContext& resources, const SimBuffers& bufs);
    [[nodiscard]] bool RunGpuPerturbation(HeadlessBoot& boot,
                                          const planet::erosion::UniformsHost& uniforms,
                                          planet::erosion::PatchData& patch,
                                          double perturb_m,
                                          double sea_level_offset_m,
                                          double sigma_perturb_px,
                                          int32_t perturb_octaves);
    [[nodiscard]] bool RunGpuCascadeSdf(HeadlessBoot& boot,
                                        std::span<const float> mask,
                                        int32_t width,
                                        int32_t height,
                                        std::vector<float>& out_sdf);
    [[nodiscard]] bool RunGpuUpsampleField(HeadlessBoot& boot,
                                           std::span<const float> coarse_field,
                                           const planet::erosion::CascadeUpsampleConfig& cfg,
                                           std::vector<float>& out_fine);
    [[nodiscard]] bool RunSingleLevel(HeadlessBoot& boot,
                                      const planet::erosion::RunOptions& options,
                                      planet::erosion::PatchData& patch,
                                      const std::filesystem::path& output_dir,
                                      double sigma_perturb_px,
                                      int32_t perturb_octaves,
                                      planet::erosion::LevelOutputs& out_state);
}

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

    PatchData patch{};

    if (!LoadPatchDirectory(options.PatchDir, options.StrataModelPath, options.ShelfFillM, patch))
    {
        return 1;
    }

    PrepareOceanFloor(patch, options.ShelfWidthKm, true);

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
            const int32_t fineSize = 512;
            const double roiX = (lvl == 1) ? options.RoiCenterX : 0.5;
            const double roiY = (lvl == 1) ? options.RoiCenterY : 0.5;

            {
                const int32_t cw = currentPatch.Width;
                const int32_t ch = currentPatch.Height;
                const double invZoom = 1.0 / static_cast<double>(zoom);
                const double spanX = static_cast<double>(fineSize) * invZoom;
                const double spanY = static_cast<double>(fineSize) * invZoom;
                const double maxOriginX = std::max(2.0, static_cast<double>(cw) - 2.0 - spanX);
                const double maxOriginY = std::max(2.0, static_cast<double>(ch) - 2.0 - spanY);
                const double x0 = std::clamp((roiX * static_cast<double>(cw)) - (0.5 * spanX), 2.0, maxOriginX);
                const double y0 = std::clamp((roiY * static_cast<double>(ch)) - (0.5 * spanY), 2.0, maxOriginY);

                // Coastline of the coarse level's last step, so coast that flooded stays ocean.
                std::vector<float> coarseMask = currentPatch.OceanBase;
                if (currentOut.Ocean.size() == coarseMask.size())
                {
                    for (size_t i = 0u; i < coarseMask.size(); ++i)
                    {
                        coarseMask[i] = (currentOut.Ocean[i] > 0.5f) ? 0.0f : k_LandSentinel;
                    }
                }

                std::vector<float> coarseSdf;
                if (!RunGpuCascadeSdf(boot, coarseMask, cw, ch, coarseSdf))
                {
                    return 1;
                }

                const auto makeCfg = [&](float clampMin, bool hasClamp) -> CascadeUpsampleConfig
                {
                    return CascadeUpsampleConfig
                    {
                        .CoarseWidth = cw,
                        .CoarseHeight = ch,
                        .FineWidth = fineSize,
                        .FineHeight = fineSize,
                        .X0 = x0,
                        .Y0 = y0,
                        .InvZoom = invZoom,
                        .ClampMin = clampMin,
                        .HasClampMin = hasClamp,
                    };
                };

                const size_t fineCount = static_cast<size_t>(fineSize) * static_cast<size_t>(fineSize);
                PatchData fine{};
                fine.Width = fineSize;
                fine.Height = fineSize;
                fine.DxM = currentPatch.DxM * invZoom;
                fine.OriginXM = currentPatch.OriginXM + (x0 * currentPatch.DxM);
                fine.OriginYM = currentPatch.OriginYM + (y0 * currentPatch.DxM);
                fine.WindX = currentPatch.WindX;
                fine.WindY = currentPatch.WindY;
                fine.SeaLevelTempC = currentPatch.SeaLevelTempC;
                fine.HasStrata = currentPatch.HasStrata;
                fine.StrataGpu = currentPatch.StrataGpu;
                fine.StartH.resize(fineCount, 0.0f);
                fine.InitialSediment.resize(fineCount, 0.0f);
                fine.CoarseRefH.resize(fineCount, 0.0f);
                fine.SeafloorH.resize(fineCount, 0.0f);
                fine.OceanBase.resize(fineCount, k_LandSentinel);
                fine.EdgeInflow.resize(fineCount, 0.0f);
                fine.OctaveWave.resize(fineCount, 0.0f);

                std::vector<float> sdfFine;
                std::vector<float> bedFine;
                std::vector<float> sedFine;
                std::vector<float> strikeEFine;
                std::vector<float> strikeNFine;
                std::vector<float> bandFine;
                std::vector<float> waveKmFine;

                const bool upOk =
                    RunGpuUpsampleField(boot, coarseSdf, makeCfg(0.0f, false), sdfFine) &&
                    RunGpuUpsampleField(boot, currentOut.BedrockH, makeCfg(0.0f, false), bedFine) &&
                    RunGpuUpsampleField(boot, currentOut.SedimentH, makeCfg(0.0f, true), sedFine) &&
                    RunGpuUpsampleField(boot, currentOut.WearH, makeCfg(0.0f, true), fine.InitialWear) &&
                    RunGpuUpsampleField(boot, currentPatch.UpliftRate, makeCfg(0.0f, false), fine.UpliftRate) &&
                    RunGpuUpsampleField(boot, currentPatch.KMult, makeCfg(0.05f, true), fine.KMult) &&
                    RunGpuUpsampleField(boot, currentPatch.Precip, makeCfg(0.0f, true), fine.Precip) &&
                    RunGpuUpsampleField(boot, currentPatch.FoldStrikeEast, makeCfg(0.0f, false), strikeEFine) &&
                    RunGpuUpsampleField(boot, currentPatch.FoldStrikeNorth, makeCfg(0.0f, false), strikeNFine) &&
                    RunGpuUpsampleField(boot, currentPatch.BandStrength, makeCfg(0.0f, true), bandFine) &&
                    RunGpuUpsampleField(boot, currentPatch.FoldWavelengthKm, makeCfg(1.0f, true), waveKmFine);

                if (!upOk)
                {
                    return 1;
                }

                fine.FoldStrikeEast.resize(fineCount, 1.0f);
                fine.FoldStrikeNorth.resize(fineCount, 0.0f);
                fine.BandStrength = std::move(bandFine);
                fine.FoldWavelengthKm = std::move(waveKmFine);

                const double fineScale = std::pow(2.0, lvl);
                for (int32_t fy = 0; fy < fineSize; ++fy)
                {
                    const double yM = fine.OriginYM + (static_cast<double>(fy) * fine.DxM);
                    for (int32_t fx = 0; fx < fineSize; ++fx)
                    {
                        const size_t idx = (static_cast<size_t>(fy) * static_cast<size_t>(fineSize)) + static_cast<size_t>(fx);
                        const float norm = std::hypot(strikeEFine[idx], strikeNFine[idx]);
                        const float sE = (norm > 1.0e-6f) ? (strikeEFine[idx] / norm) : 1.0f;
                        const float sN = (norm > 1.0e-6f) ? (strikeNFine[idx] / norm) : 0.0f;
                        fine.FoldStrikeEast[idx] = sE;
                        fine.FoldStrikeNorth[idx] = sN;

                        const double xM = fine.OriginXM + (static_cast<double>(fx) * fine.DxM);
                        const double acrossM = (-xM * static_cast<double>(sN)) + (yM * static_cast<double>(sE));
                        const double fineWavelengthM = static_cast<double>(fine.FoldWavelengthKm[idx]) * 1000.0 / fineScale;
                        const float octaveWave = fine.BandStrength[idx] * static_cast<float>(std::cos(2.0 * std::numbers::pi * acrossM / fineWavelengthM));
                        fine.OctaveWave[idx] = octaveWave;

                        if (options.FineUOctave > 0.0)
                        {
                            fine.UpliftRate[idx] += static_cast<float>(options.FineUOctave * 1.0e-3 * static_cast<double>(octaveWave));
                        }

                        if (sdfFine[idx] < 0.0f)
                        {
                            const float floorM = std::min(bedFine[idx] + sedFine[idx], -1.0f);
                            fine.OceanBase[idx] = 0.0f;
                            fine.StartH[idx] = floorM;
                            fine.InitialSediment[idx] = 0.0f;
                            fine.CoarseRefH[idx] = floorM;
                            fine.SeafloorH[idx] = floorM;
                        }
                        else
                        {
                            fine.OceanBase[idx] = k_LandSentinel;
                            fine.StartH[idx] = std::max(bedFine[idx], 0.5f);
                            fine.InitialSediment[idx] = sedFine[idx];
                            fine.CoarseRefH[idx] = fine.StartH[idx] + fine.InitialSediment[idx];
                            fine.SeafloorH[idx] = 0.0f;
                        }
                    }
                }

                // Inject coarse drainage area along the 4 inner-border rings.
                const float coarseCellArea = static_cast<float>(currentPatch.DxM * currentPatch.DxM);
                const auto injectBorderInflow = [&](int32_t fx, int32_t fy, int32_t out_dx, int32_t out_dy)
                {
                    const size_t fineIdx = (static_cast<size_t>(fy) * static_cast<size_t>(fineSize)) + static_cast<size_t>(fx);
                    if (fine.OceanBase[fineIdx] > k_LandSentinel * 0.5f)
                    {
                        return;
                    }
                    const double sx = x0 + ((static_cast<double>(fx) + 0.5) * invZoom) - 0.5;
                    const double sy = y0 + ((static_cast<double>(fy) + 0.5) * invZoom) - 0.5;
                    const int32_t cxIn = std::clamp(static_cast<int32_t>(std::lround(sx)), 0, cw - 1);
                    const int32_t cyIn = std::clamp(static_cast<int32_t>(std::lround(sy)), 0, ch - 1);
                    const int32_t cxOut = std::clamp(cxIn + out_dx, 0, cw - 1);
                    const int32_t cyOut = std::clamp(cyIn + out_dy, 0, ch - 1);
                    const size_t idxIn = (static_cast<size_t>(cyIn) * static_cast<size_t>(cw)) + static_cast<size_t>(cxIn);
                    const size_t idxOut = (static_cast<size_t>(cyOut) * static_cast<size_t>(cw)) + static_cast<size_t>(cxOut);
                    if (coarseMask[idxOut] > k_LandSentinel * 0.5f)
                    {
                        return;
                    }
                    const float hIn = currentOut.BedrockH[idxIn] + currentOut.SedimentH[idxIn];
                    const float hOut = currentOut.BedrockH[idxOut] + currentOut.SedimentH[idxOut];
                    if (hOut > hIn)
                    {
                        fine.EdgeInflow[fineIdx] += std::max(0.0f, currentOut.DrainArea[idxOut] - coarseCellArea) * static_cast<float>(invZoom);
                    }
                };

                for (int32_t fx = 1; fx + 1 < fineSize; ++fx)
                {
                    injectBorderInflow(fx, 1, 0, -1);
                    injectBorderInflow(fx, fineSize - 2, 0, 1);
                }
                for (int32_t fy = 1; fy + 1 < fineSize; ++fy)
                {
                    injectBorderInflow(1, fy, -1, 0);
                    injectBorderInflow(fineSize - 2, fy, 1, 0);
                }

                currentPatch = std::move(fine);
            }
            PrepareOceanFloor(currentPatch, options.ShelfWidthKm, false);
            levelOpts.DtYr = options.DtYr * (currentPatch.DxM / baseDxM);
            levelOpts.PerturbM = options.FinePerturbM / static_cast<double>(lvl);
            // Hillslope diffusivity stands in for unresolved relief, so it scales with the cell area. At the base
            // 3 m2/yr over 1.9 My smooths across sqrt(D t) = 2.4 km and erased every feature a fine level resolves.
            const double dxRatio = currentPatch.DxM / baseDxM;
            levelOpts.BaseDiffusivity = options.BaseDiffusivity * dxRatio * dxRatio;
            levelOpts.MaxDevM = (options.MaxDevM > 0.0) ? (options.MaxDevM / static_cast<double>(lvl)) : 0.0;
            levelOpts.GpuAmplify = false;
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

namespace
{
    bool RunSingleLevel(HeadlessBoot& boot,
                        const planet::erosion::RunOptions& options,
                        planet::erosion::PatchData& patch,
                        const std::filesystem::path& output_dir,
                        double sigma_perturb_px,
                        int32_t perturb_octaves,
                        planet::erosion::LevelOutputs& out_state)
    {
        using namespace planet::erosion;
        const int32_t cellCount = patch.Width * patch.Height;

        double maxDiffusivity = options.BaseDiffusivity;

        if (patch.HasStrata)
        {
            const uint32_t layerCount = std::min(patch.StrataGpu.Counts[1], geo::k_StrataMaxLayers);
            const uint32_t totalLayers = layerCount + ((patch.StrataGpu.Counts[2] != 0u) ? 1u : 0u);

            for (uint32_t i = 0u; i < totalLayers; ++i)
            {
                maxDiffusivity = std::max(maxDiffusivity, static_cast<double>(patch.StrataGpu.Layers[i].Rock[3]));
            }
        }

        const double maxDiffuseCfl = (maxDiffusivity * options.DtYr) / (patch.DxM * patch.DxM);
        int32_t diffuseSubsteps = std::max(1, static_cast<int32_t>(std::ceil(maxDiffuseCfl / 0.20)));

        if ((diffuseSubsteps & 1) == 0)
        {
            ++diffuseSubsteps;
        }

        if (diffuseSubsteps > 1)
        {
            std::cout << std::format(
                "PlanetErosionPatch: diffusion CFL {:.3f} > 0.20 (D_max={:.4g} m^2/yr, dx={:.1f} m) -> substepping {}x\n",
                maxDiffuseCfl,
                maxDiffusivity,
                patch.DxM,
                diffuseSubsteps);
        }

        AmpUniformsHost ampUniforms{};
        std::vector<VolcanoSiteHost> volcanoSites;
        int32_t stratoCount = 0;
        int32_t scoriaCount = 0;

        if (options.GpuAmplify)
        {
            PrepareAmplifyInputs(options, patch, ampUniforms, volcanoSites, stratoCount, scoriaCount);
        }

        const GraphConfig graphCfg
        {
            .Width = patch.Width,
            .Height = patch.Height,
            .CellCount = cellCount,
            .AreaSolver = options.AreaSolver,
            .FillPasses = options.FillPasses,
            .AreaPasses = options.AreaPasses,
            .StreamPasses = options.StreamPasses,
            .DiffuseSubsteps = diffuseSubsteps,
            .LateralPasses = (options.LateralStrength > 0.0) ? 2 : 0,
            .CoastalPasses = (options.CoastalStrength > 0.0) ? 2 : 0,
            .GlacialPasses = (options.GlacialStrength > 0.0) ? 2 : 0,
            .EnableAmplify = options.GpuAmplify,
            .VolcanoSiteCount = static_cast<int32_t>(volcanoSites.size()),
        };

        loom::GraphBuilder builder{ "ErosionPatch", "planet_erosion_shaders" };
        BuildGraph(builder, graphCfg);

        loom::CollectingSink sink{};
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        const loom::CompileInputs compileInputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, compileInputs, sink);

        if (!compiled.has_value())
        {
            std::cerr << "PlanetErosionPatch: loom::Compile failed\n";
            PrintDiagnostics(sink);
            return false;
        }

        ResourceContext& resources = boot.Gpu.Resources();
        const loom::RealizeInputs realizeInputs
        {
            .Resources = resources,
            .Device = device,
            .FrameSlots = k_FrameSlots,
            .Timestamps = loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
            .Debug = loom::LoomDebugModes{},
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            std::cerr << "PlanetErosionPatch: loom::Graph::Realize failed\n";
            PrintDiagnostics(sink);
            return false;
        }

        std::unique_ptr<loom::Graph> graph = std::move(*realized);

        uint32_t flags = 0u;

        if (patch.HasStrata)
        {
            flags |= k_FlagUseStrata;
        }

        if (options.AreaSolver == AreaMode::Exact)
        {
            flags |= k_FlagExactArea;
        }

        const double degToRad = std::numbers::pi / 180.0;
        const UniformsHost uniforms
        {
            .Width = static_cast<uint32_t>(patch.Width),
            .Height = static_cast<uint32_t>(patch.Height),
            .CellCount = static_cast<uint32_t>(cellCount),
            .Flags = flags,
            .DxM = static_cast<float>(patch.DxM),
            .InvDxM = static_cast<float>(1.0 / patch.DxM),
            .CellAreaM2 = static_cast<float>(patch.DxM * patch.DxM),
            .DtYr = static_cast<float>(options.DtYr),
            .BaseK = static_cast<float>(options.BaseK),
            .StreamM = static_cast<float>(options.StreamM),
            .StreamN = static_cast<float>(options.StreamN),
            .BaseDiffusivity = static_cast<float>(options.BaseDiffusivity),
            .DefaultTalusTan = static_cast<float>(std::tan(options.DefaultTalusDeg * degToRad)),
            .DefaultScreeTan = static_cast<float>(std::tan(options.DefaultScreeDeg * degToRad)),
            .TalusRelax = static_cast<float>(options.TalusRelax),
            .DepositionG = static_cast<float>(options.DepositionG),
            .FillEpsM = static_cast<float>(options.FillEpsM),
            .SeaLevelOffsetM = static_cast<float>(options.SeaLevelOffsetM),
            .UpliftScale = static_cast<float>(options.UpliftScale),
            .PrecipScale = static_cast<float>(options.PrecipScale),
            .OriginXM = static_cast<float>(patch.OriginXM),
            .OriginYM = static_cast<float>(patch.OriginYM),
            .FillLdsIters = static_cast<uint32_t>(options.FillLdsIters),
            .AreaLdsIters = static_cast<uint32_t>(options.AreaLdsIters),
            .MfdExponent = static_cast<float>(options.MfdExponent),
            .StreamLdsIters = static_cast<uint32_t>(options.StreamLdsIters),
            .DiffuseDtYr = static_cast<float>(options.DtYr / static_cast<double>(diffuseSubsteps)),
            .MaxDevM = static_cast<float>(options.MaxDevM),
            .CoastalStrength = static_cast<float>(options.CoastalStrength),
            .WindX = static_cast<float>(options.HasWindOverride ? options.WindX : patch.WindX),
            .WindY = static_cast<float>(options.HasWindOverride ? options.WindY : patch.WindY),
            .CoastalPad = 0.0f,
            .SeaSwingM = static_cast<float>(options.SeaSwingM),
            .SeaPeriodYr = static_cast<float>(options.SeaPeriodYr),
            .StepDtYr = static_cast<float>(options.DtYr),
            .SwingPad = 0.0f,
            .GlacialStrength = static_cast<float>(options.GlacialStrength),
            .SeaLevelTempC = static_cast<float>(options.HasTempOverride ? options.SeaLevelTempC : patch.SeaLevelTempC),
            .LateralStrength = static_cast<float>(options.LateralStrength),
            .LakeFill = static_cast<float>(options.LakeFill),
        };

        if (options.PerturbM > 0.0 &&
            !RunGpuPerturbation(boot, uniforms, patch, options.PerturbM, options.SeaLevelOffsetM, sigma_perturb_px, perturb_octaves))
        {
            std::cerr << "PlanetErosionPatch: GPU perturbation failed\n";
            return false;
        }

        const std::vector<float> zeroFloats(static_cast<size_t>(cellCount), 0.0f);
        const std::vector<uint32_t> zeroUints(static_cast<size_t>(cellCount), 0u);
        const std::array<uint32_t, 1> zeroStep{ 0u };
        const std::vector<uint32_t> zeroProv(static_cast<size_t>(cellCount) * 4u, 0u);
        std::vector<float> initArea(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> initWater(static_cast<size_t>(cellCount), 0.0f);

        // Exact Priority-Flood fill (Barnes 2014, with an epsilon gradient) from the ocean and the patch border. The GPU
        // Planchon-Darboux passes only lower water, so they need a start at or above the true fill.
        {
            const float seaStart = static_cast<float>(options.SeaLevelOffsetM);
            const float eps = static_cast<float>(options.FillEpsM);
            std::vector<float> groundH(static_cast<size_t>(cellCount), 0.0f);
            std::vector<uint8_t> isSeed(static_cast<size_t>(cellCount), 0u);

            for (int32_t y = 0; y < patch.Height; ++y)
            {
                for (int32_t x = 0; x < patch.Width; ++x)
                {
                    const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(patch.Width)) + static_cast<size_t>(x);
                    const bool border = (x == 0) || (y == 0) || (x + 1 == patch.Width) || (y + 1 == patch.Height);
                    groundH[i] = patch.StartH[i] + patch.InitialSediment[i];

                    if (border || patch.MarineSpillH[i] < seaStart)
                    {
                        isSeed[i] = 1u;
                    }
                }
            }

            ComputePriorityFlood(patch.Width, patch.Height, groundH, groundH, isSeed, eps, initWater);
        }

        for (size_t i = 0u; i < static_cast<size_t>(cellCount); ++i)
        {

            if (patch.OceanBase[i] <= k_LandSentinel * 0.5f)
            {
                initArea[i] = (uniforms.CellAreaM2 * patch.Precip[i] * uniforms.PrecipScale) + patch.EdgeInflow[i];
            }
        }

        constexpr BufferUsageBits k_GpuUav = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
        SimBuffers bufs{};
        const bool uploaded =
            CreateAndSupplyBufferBytes(resources, *graph, Keys::Uniforms,
                                       std::as_bytes(std::span{ &uniforms, 1u }),
                                       BufferUsageBits::ComputeShaderUBO, ResourceDomain::CPUToGPU, "Erosion.Uniforms", bufs.Uniforms) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::StrataModel,
                                       std::as_bytes(std::span{ &patch.StrataGpu, 1u }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.StrataModel", bufs.StrataModel) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::UpliftRate,
                                       std::as_bytes(std::span{ patch.UpliftRate }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.UpliftRate", bufs.UpliftRate) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::KMult,
                                       std::as_bytes(std::span{ patch.KMult }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.KMult", bufs.KMult) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::Precip,
                                       std::as_bytes(std::span{ patch.Precip }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Precip", bufs.Precip) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::OceanBase,
                                       std::as_bytes(std::span{ patch.MarineSpillH }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.OceanBase", bufs.OceanBase) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::EdgeInflow,
                                       std::as_bytes(std::span{ patch.EdgeInflow }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.EdgeInflow", bufs.EdgeInflow) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::CoarseRefH,
                                       std::as_bytes(std::span{ patch.CoarseRefH }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.CoarseRefH", bufs.CoarseRefH) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::BedrockH,
                                       std::as_bytes(std::span{ patch.StartH }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.BedrockH", bufs.BedrockH) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::SedimentH,
                                       std::as_bytes(std::span{ patch.InitialSediment }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.SedimentH", bufs.SedimentH) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::IceH,
                                       std::as_bytes(std::span{ zeroFloats }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.IceH", bufs.IceH) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::WearH,
                                       std::as_bytes(std::span{ patch.InitialWear }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.WearH", bufs.WearH) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::SedProvenance,
                                       std::as_bytes(std::span{ zeroProv }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.SedProvenance", bufs.SedProvenance) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::TransportDist,
                                       std::as_bytes(std::span{ zeroFloats }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.TransportDist", bufs.TransportDist) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::WaterH,
                                       std::as_bytes(std::span{ initWater }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.WaterH", bufs.WaterH) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::DrainArea,
                                       std::as_bytes(std::span{ initArea }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.DrainArea", bufs.DrainArea) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::RockLayer,
                                       std::as_bytes(std::span{ zeroUints }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.RockLayer", bufs.RockLayer) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::StepState,
                                       std::as_bytes(std::span{ zeroStep }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.StepState", bufs.StepState) &&
            CreateReadbackBuffer(resources, static_cast<uint64_t>(cellCount) * sizeof(float), "Erosion.Readback", bufs.Readback);

        bool ampUploaded = true;

        if (uploaded && options.GpuAmplify)
        {
            const VolcanoSiteHost dummySite{};
            const std::span<const VolcanoSiteHost> siteSpan = volcanoSites.empty()
                ? std::span<const VolcanoSiteHost>{ &dummySite, 1u }
                : std::span<const VolcanoSiteHost>{ volcanoSites };

            ampUploaded =
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AmpUniforms,
                                           std::as_bytes(std::span{ &ampUniforms, 1u }),
                                           BufferUsageBits::ComputeShaderUBO, ResourceDomain::CPUToGPU, "Erosion.AmpUniforms", bufs.AmpUniforms) &&
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AmpStrikeE,
                                           std::as_bytes(std::span{ patch.FoldStrikeEast }),
                                           k_GpuUav, ResourceDomain::GPUOnly, "Erosion.AmpStrikeE", bufs.AmpStrikeE) &&
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AmpStrikeN,
                                           std::as_bytes(std::span{ patch.FoldStrikeNorth }),
                                           k_GpuUav, ResourceDomain::GPUOnly, "Erosion.AmpStrikeN", bufs.AmpStrikeN) &&
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AmpBandStrength,
                                           std::as_bytes(std::span{ patch.BandStrength }),
                                           k_GpuUav, ResourceDomain::GPUOnly, "Erosion.AmpBandStrength", bufs.AmpBandStrength) &&
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AmpWavelengthKm,
                                           std::as_bytes(std::span{ patch.FoldWavelengthKm }),
                                           k_GpuUav, ResourceDomain::GPUOnly, "Erosion.AmpWavelengthKm", bufs.AmpWavelengthKm) &&
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AmpEdot,
                                           std::as_bytes(std::span{ patch.EdotPerMy }),
                                           k_GpuUav, ResourceDomain::GPUOnly, "Erosion.AmpEdot", bufs.AmpEdot) &&
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AmpExhumation,
                                           std::as_bytes(std::span{ patch.ExhumationKm }),
                                           k_GpuUav, ResourceDomain::GPUOnly, "Erosion.AmpExhumation", bufs.AmpExhumation) &&
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AmpBasinFill,
                                           std::as_bytes(std::span{ patch.BasinFillKm }),
                                           k_GpuUav, ResourceDomain::GPUOnly, "Erosion.AmpBasinFill", bufs.AmpBasinFill) &&
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AmpVolcanoSites,
                                           std::as_bytes(siteSpan),
                                           k_GpuUav, ResourceDomain::GPUOnly, "Erosion.AmpVolcanoSites", bufs.AmpVolcanoSites);
        }

        if (!uploaded || !ampUploaded)
        {
            std::cerr << "PlanetErosionPatch: buffer upload failed\n";
            graph.reset();
            DestroyBuffers(resources, bufs);
            return false;
        }

        const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (!graph->Ready() && std::chrono::steady_clock::now() < readyDeadline)
        {
            const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
            resources.Tick(std::span{ &pending, 1u });
            (void)graph->Tick(std::chrono::duration<double>{ 1.0 / 60.0 });
            std::this_thread::yield();
        }

        if (!graph->Ready())
        {
            std::cerr << "PlanetErosionPatch: graph did not become ready\n";
            graph.reset();
            DestroyBuffers(resources, bufs);
            return false;
        }

        if (options.GpuAmplify)
        {
            const auto tAmp0 = std::chrono::steady_clock::now();

            if (!TickPassGroup(*graph, resources, Keys::AmplifyGroup))
            {
                graph.reset();
                DestroyBuffers(resources, bufs);
                return false;
            }

            const double ampMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tAmp0).count();
            std::cout << std::format(
                "PlanetErosionPatch: GPU amplify ({} strato, {} scoria) submitted in {:.2f} ms\n",
                stratoCount,
                scoriaCount,
                ampMs);
        }

        const auto t0 = std::chrono::steady_clock::now();

        for (int32_t step = 0; step < options.Steps; ++step)
        {
            if (!TickPassGroup(*graph, resources, Keys::StepGroup))
            {
                graph.reset();
                DestroyBuffers(resources, bufs);
                return false;
            }
        }

        out_state.BedrockH.assign(static_cast<size_t>(cellCount), 0.0f);
        out_state.SedimentH.assign(static_cast<size_t>(cellCount), 0.0f);
        out_state.DrainArea.assign(static_cast<size_t>(cellCount), 0.0f);
        out_state.WearH.assign(static_cast<size_t>(cellCount), 0.0f);
        out_state.RockLayer.assign(static_cast<size_t>(cellCount), 0u);

        std::vector<float> iceOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> waterOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> oceanBaseOut(static_cast<size_t>(cellCount), 0.0f);

        const bool readOk =
            ReadbackBytes(resources, *graph, bufs.BedrockH, bufs.Readback, std::as_writable_bytes(std::span{ out_state.BedrockH })) &&
            ReadbackBytes(resources, *graph, bufs.SedimentH, bufs.Readback, std::as_writable_bytes(std::span{ out_state.SedimentH })) &&
            ReadbackBytes(resources, *graph, bufs.IceH, bufs.Readback, std::as_writable_bytes(std::span{ iceOut })) &&
            ReadbackBytes(resources, *graph, bufs.WaterH, bufs.Readback, std::as_writable_bytes(std::span{ waterOut })) &&
            ReadbackBytes(resources, *graph, bufs.OceanBase, bufs.Readback, std::as_writable_bytes(std::span{ oceanBaseOut })) &&
            ReadbackBytes(resources, *graph, bufs.DrainArea, bufs.Readback, std::as_writable_bytes(std::span{ out_state.DrainArea })) &&
            ReadbackBytes(resources, *graph, bufs.WearH, bufs.Readback, std::as_writable_bytes(std::span{ out_state.WearH })) &&
            ReadbackBytes(resources, *graph, bufs.RockLayer, bufs.Readback, std::as_writable_bytes(std::span{ out_state.RockLayer }));

        const auto t1 = std::chrono::steady_clock::now();
        const double wallSec = std::chrono::duration<double>(t1 - t0).count();

        if (!readOk)
        {
            std::cerr << "PlanetErosionPatch: readback failed\n";
            graph.reset();
            DestroyBuffers(resources, bufs);
            return false;
        }

        std::vector<float> heightOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> oceanOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> lakeDepthOut(static_cast<size_t>(cellCount), 0.0f);
        double landSum = 0.0;
        double landMax = -1.0e30;
        double sedMax = 0.0;
        double wearMax = 0.0;
        int64_t landCount = 0;

        // Sea level of the last step, as CurrentSeaLevelM computes it on the GPU.
        const double lastStepYr = static_cast<double>(std::max(options.Steps, 1) - 1) * options.DtYr;
        const float seaThresh = static_cast<float>(
            options.SeaLevelOffsetM
            + (options.SeaSwingM * std::sin(2.0 * std::numbers::pi * lastStepYr / std::max(options.SeaPeriodYr, 1.0))));

        for (size_t i = 0u; i < static_cast<size_t>(cellCount); ++i)
        {
            const float h = out_state.BedrockH[i] + out_state.SedimentH[i];
            const bool isLand = oceanBaseOut[i] >= seaThresh;
            heightOut[i] = h;
            oceanOut[i] = isLand ? 0.0f : 1.0f;
            out_state.Ocean.resize(static_cast<size_t>(cellCount), 0.0f);
            out_state.Ocean[i] = oceanOut[i];

            if (isLand)
            {
                landSum += static_cast<double>(h);
                landMax = std::max(landMax, static_cast<double>(h));
                sedMax = std::max(sedMax, static_cast<double>(out_state.SedimentH[i]));
                wearMax = std::max(wearMax, static_cast<double>(out_state.WearH[i]));
                ++landCount;
            }
        }

        // Exact Barnes (2014) Priority-Flood on final heightOut for spill-height lake_depth_m.npy
        {
            std::vector<float> seedHeights(static_cast<size_t>(cellCount), 0.0f);
            std::vector<float> spillHeights(static_cast<size_t>(cellCount), 0.0f);
            std::vector<uint8_t> isSeed(static_cast<size_t>(cellCount), 0u);

            for (int32_t y = 0; y < patch.Height; ++y)
            {
                for (int32_t x = 0; x < patch.Width; ++x)
                {
                    const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(patch.Width)) + static_cast<size_t>(x);
                    const bool isBorder = (x == 0) || (y == 0) || (x + 1 == patch.Width) || (y + 1 == patch.Height);
                    const bool isSea = oceanOut[idx] > 0.5f;
                    seedHeights[idx] = isSea ? seaThresh : heightOut[idx];

                    if (isSea || isBorder)
                    {
                        isSeed[idx] = 1u;
                    }
                }
            }

            ComputePriorityFlood(patch.Width, patch.Height, heightOut, seedHeights, isSeed, 0.0f, spillHeights);

            for (size_t i = 0u; i < static_cast<size_t>(cellCount); ++i)
            {
                const float depth = spillHeights[i] - heightOut[i];

                // Ice fills its basin: a hollow under a glacier is not a lake.
                if (isSeed[i] == 0u && depth > 0.25f && iceOut[i] < 1.0f)
                {
                    lakeDepthOut[i] = depth;
                }
            }
        }

        std::error_code ec;
        std::filesystem::create_directories(output_dir, ec);

        const bool wroteOk =
            WriteNpyFloat2D(output_dir / "height_m.npy", patch.Height, patch.Width, heightOut) &&
            WriteNpyFloat2D(output_dir / "ocean.npy", patch.Height, patch.Width, oceanOut) &&
            WriteNpyFloat2D(output_dir / "bedrock_m.npy", patch.Height, patch.Width, out_state.BedrockH) &&
            WriteNpyFloat2D(output_dir / "sediment_m.npy", patch.Height, patch.Width, out_state.SedimentH) &&
            WriteNpyFloat2D(output_dir / "ice_m.npy", patch.Height, patch.Width, iceOut) &&
            WriteNpyFloat2D(output_dir / "water_surface_m.npy", patch.Height, patch.Width, waterOut) &&
            WriteNpyFloat2D(output_dir / "lake_depth_m.npy", patch.Height, patch.Width, lakeDepthOut) &&
            WriteNpyFloat2D(output_dir / "area_m2.npy", patch.Height, patch.Width, out_state.DrainArea) &&
            WriteNpyFloat2D(output_dir / "wear_m.npy", patch.Height, patch.Width, out_state.WearH) &&
            WriteNpyUint2D(output_dir / "rock_layer.npy", patch.Height, patch.Width, out_state.RockLayer) &&
            (patch.OctaveWave.empty() || WriteNpyFloat2D(output_dir / "octave_wave.npy", patch.Height, patch.Width, patch.OctaveWave)) &&
            WriteRunJson(output_dir / "run.json", options, patch, diffuseSubsteps, wallSec);

        const double meanLand = (landCount > 0) ? (landSum / static_cast<double>(landCount)) : 0.0;
        std::cout << std::format(
            "PlanetErosionPatch: {}x{} {} steps ({:.2f} My, area={}) in {:.3f} s ({:.2f} ms/step) | "
            "land mean={:.1f} m max={:.1f} m | sed_max={:.1f} m wear_max={:.1f} m\n",
            patch.Width,
            patch.Height,
            options.Steps,
            static_cast<double>(options.Steps) * options.DtYr * 1.0e-6,
            (options.AreaSolver == AreaMode::Exact) ? "exact" : "jacobi",
            wallSec,
            (wallSec * 1000.0) / static_cast<double>(options.Steps),
            meanLand,
            landMax,
            sedMax,
            wearMax);

        graph.reset();
        DestroyBuffers(resources, bufs);
        return wroteOk;
    }

    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("  {} {}: {} (pass '{}', resource '{}')\n",
                                     loom::ToString(diagnostic.Code),
                                     loom::ToString(diagnostic.Severity),
                                     loom::SummaryOf(diagnostic.Code),
                                     diagnostic.Pass.Name,
                                     diagnostic.Resource.Name);
        }
    }

    bool CreateAndSupplyBufferBytes(ResourceContext& resources,
                                    loom::Graph& graph,
                                    loom::ResourceKey<loom::Buffer> key,
                                    std::span<const std::byte> initial_bytes,
                                    BufferUsageBits usage,
                                    ResourceDomain domain,
                                    std::string_view name,
                                    GraphicsResource& out_handle)
    {
        const RhiBufferResourceData init{ initial_bytes, 0u };
        BufferCreateInfo info{};
        info.Domain = domain;
        info.Usage = usage;
        info.Size = initial_bytes.size();
        info.Name = name;

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, std::span{ &init, 1u });

        if (resources.Wait(reply, planet::erosion::k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        out_handle = reply.Get();
        graph.Supply(key, std::move(reply));
        return true;
    }

    bool CreateReadbackBuffer(ResourceContext& resources,
                              uint64_t byte_size,
                              std::string_view name,
                              GraphicsResource& out_handle)
    {
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUToCPU;
        info.Usage = BufferUsageBits::TransferDestination;
        info.Size = byte_size;
        info.Name = name;

        rhi::ResourceFuture<GraphicsResource> reply = resources.CreateBuffer(info, {});

        if (resources.Wait(reply, planet::erosion::k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        out_handle = reply.Get();
        return true;
    }

    bool TickPassGroup(loom::Graph& graph,
                       ResourceContext& resources,
                       loom::PassGroupKey group_key)
    {
        const std::optional<std::span<const int32_t>> triggerSet = graph.Compiled().TriggerSetOf(group_key.ToRef());
        const int32_t expectedRan = triggerSet.has_value() ? static_cast<int32_t>(triggerSet->size()) : 0;

        if (!graph.Trigger(group_key))
        {
            std::cerr << "PlanetErosionPatch: Trigger(group) failed\n";
            return false;
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(planet::erosion::k_TimeoutNs);

        while (std::chrono::steady_clock::now() < deadline)
        {
            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });

            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

            switch (result.Status)
            {
            case loom::TickStatus::Submitted:
                if (result.Ran != expectedRan)
                {
                    std::cerr << std::format("PlanetErosionPatch: expected {} passes, ran {}\n{}\n",
                                             expectedRan,
                                             result.Ran,
                                             graph.ExplainLastTick());
                    return false;
                }

                return true;
            case loom::TickStatus::NoFrameSlot:
                if (!graph.WaitForFrameSlot(std::chrono::nanoseconds(planet::erosion::k_TimeoutNs)))
                {
                    std::cerr << "PlanetErosionPatch: frame slot timeout\n";
                    return false;
                }

                break;
            case loom::TickStatus::NothingToRun:
                std::this_thread::yield();
                break;
            case loom::TickStatus::Invalid:
                [[fallthrough]];
            case loom::TickStatus::TargetNotReady:
                [[fallthrough]];
            case loom::TickStatus::Failed:
                std::cerr << "PlanetErosionPatch: Tick failed\n";
                return false;
            }
        }

        std::cerr << "PlanetErosionPatch: Tick timed out\n";
        return false;
    }

    bool ReadbackBytes(ResourceContext& resources,
                       const loom::Graph& graph,
                       GraphicsResource src,
                       GraphicsResource staging,
                       std::span<std::byte> dst)
    {
        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        rhi::OperationFuture copyReply = resources.CopyBufferContents(src, staging, std::span{ &afterGraph, 1u });
        rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(staging, dst.size_bytes(), 0u);

        if (resources.Wait(copyReply, planet::erosion::k_TimeoutNs) != rhi::FutureState::Complete ||
            resources.Wait(mapReply, planet::erosion::k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        std::memcpy(dst.data(), mapReply.Get(), dst.size_bytes());
        rhi::OperationFuture unmapReply = resources.UnmapBuffer(staging, dst.size_bytes(), 0u);
        return resources.Wait(unmapReply, planet::erosion::k_TimeoutNs) == rhi::FutureState::Complete;
    }

    void DestroyBuffers(ResourceContext& resources, const SimBuffers& bufs)
    {
        const GraphicsResource handles[]
        {
            bufs.Uniforms,
            bufs.StrataModel,
            bufs.UpliftRate,
            bufs.KMult,
            bufs.Precip,
            bufs.OceanBase,
            bufs.EdgeInflow,
            bufs.CoarseRefH,
            bufs.BedrockH,
            bufs.SedimentH,
            bufs.IceH,
            bufs.WearH,
            bufs.SedProvenance,
            bufs.TransportDist,
            bufs.WaterH,
            bufs.DrainArea,
            bufs.RockLayer,
            bufs.StepState,
            bufs.AmpUniforms,
            bufs.AmpStrikeE,
            bufs.AmpStrikeN,
            bufs.AmpBandStrength,
            bufs.AmpWavelengthKm,
            bufs.AmpEdot,
            bufs.AmpExhumation,
            bufs.AmpBasinFill,
            bufs.AmpVolcanoSites,
            bufs.Readback,
        };

        for (const GraphicsResource h : handles)
        {
            if (h)
            {
                rhi::OperationFuture reply = resources.DestroyResource(h);
                (void)resources.Wait(reply, planet::erosion::k_TimeoutNs);
            }
        }
    }

    bool RunGpuPerturbation(HeadlessBoot& boot,
                            const planet::erosion::UniformsHost& uniforms,
                            planet::erosion::PatchData& patch,
                            double perturb_m,
                            double sea_level_offset_m,
                            double sigma_perturb_px,
                            int32_t perturb_octaves)
    {
        using namespace planet::erosion;
        const int32_t cellCount = patch.Width * patch.Height;

        const PerturbGraphConfig cfg
        {
            .Width = patch.Width,
            .Height = patch.Height,
            .CellCount = cellCount,
            .PerturbM = perturb_m,
            .SeaLevelOffsetM = sea_level_offset_m,
            .DxM = patch.DxM,
            .SigmaPerturbPx = sigma_perturb_px,
            .PerturbOctaves = perturb_octaves,
        };

        loom::GraphBuilder builder{ "ErosionPerturb", "planet_erosion_shaders" };
        BuildPerturbGraph(builder, cfg);

        loom::CollectingSink sink{};
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        const loom::CompileInputs compileInputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, compileInputs, sink);

        if (!compiled.has_value())
        {
            std::cerr << "PlanetErosionPatch: perturb loom::Compile failed\n";
            PrintDiagnostics(sink);
            return false;
        }

        ResourceContext& resources = boot.Gpu.Resources();
        const loom::RealizeInputs realizeInputs
        {
            .Resources = resources,
            .Device = device,
            .FrameSlots = k_FrameSlots,
            .Timestamps = loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
            .Debug = loom::LoomDebugModes{},
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            std::cerr << "PlanetErosionPatch: perturb loom::Graph::Realize failed\n";
            PrintDiagnostics(sink);
            return false;
        }

        std::unique_ptr<loom::Graph> graph = std::move(*realized);
        constexpr BufferUsageBits k_GpuUav = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;

        GraphicsResource uniformBuf{};
        GraphicsResource oceanBuf{};
        GraphicsResource bedInBuf{};
        GraphicsResource bedOutBuf{};
        GraphicsResource readbackBuf{};
        const std::vector<float> zeroBed(static_cast<size_t>(cellCount), 0.0f);

        const auto cleanup = [&]()
        {
            graph.reset();
            for (const GraphicsResource h : { uniformBuf, oceanBuf, bedInBuf, bedOutBuf, readbackBuf })
            {
                if (h)
                {
                    rhi::OperationFuture reply = resources.DestroyResource(h);
                    (void)resources.Wait(reply, planet::erosion::k_TimeoutNs);
                }
            }
        };

        const bool uploaded =
            CreateAndSupplyBufferBytes(resources, *graph, Keys::Uniforms,
                                       std::as_bytes(std::span{ &uniforms, 1u }),
                                       BufferUsageBits::ComputeShaderUBO, ResourceDomain::CPUToGPU, "Erosion.Perturb.Uniforms", uniformBuf) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::OceanBase,
                                       std::as_bytes(std::span{ patch.OceanBase }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Perturb.OceanBase", oceanBuf) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::BedrockH,
                                       std::as_bytes(std::span{ patch.StartH }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Perturb.BedrockIn", bedInBuf) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::BedrockB,
                                       std::as_bytes(std::span{ zeroBed }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Perturb.BedrockOut", bedOutBuf) &&
            CreateReadbackBuffer(resources, static_cast<uint64_t>(cellCount) * sizeof(float), "Erosion.Perturb.Readback", readbackBuf);

        if (!uploaded)
        {
            cleanup();
            return false;
        }

        const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (!graph->Ready() && std::chrono::steady_clock::now() < readyDeadline)
        {
            const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
            resources.Tick(std::span{ &pending, 1u });
            (void)graph->Tick(std::chrono::duration<double>{ 1.0 / 60.0 });
            std::this_thread::yield();
        }

        if (!graph->Ready() || !TickPassGroup(*graph, resources, Keys::PerturbGroup))
        {
            cleanup();
            return false;
        }

        const bool readOk = ReadbackBytes(resources, *graph, bedOutBuf, readbackBuf, std::as_writable_bytes(std::span{ patch.StartH }));
        cleanup();
        return readOk;
    }

    bool RunGpuCascadeSdf(HeadlessBoot& boot,
                          std::span<const float> mask,
                          int32_t width,
                          int32_t height,
                          std::vector<float>& out_sdf)
    {
        using namespace planet::erosion;
        const size_t cellCount = static_cast<size_t>(width) * static_cast<size_t>(height);
        out_sdf.assign(cellCount, 0.0f);

        loom::GraphBuilder builder{ "ErosionCascadeSdf", "planet_erosion_shaders" };
        BuildCascadeSdfGraph(builder, CascadeSdfConfig{ .Width = width, .Height = height });

        loom::CollectingSink sink{};
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        const loom::CompileInputs compileInputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, compileInputs, sink);
        if (!compiled.has_value())
        {
            PrintDiagnostics(sink);
            return false;
        }

        ResourceContext& resources = boot.Gpu.Resources();
        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), loom::RealizeInputs
        {
            .Resources = resources,
            .Device = device,
            .FrameSlots = k_FrameSlots,
            .Timestamps = loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
            .Debug = loom::LoomDebugModes{},
        });
        if (!realized.has_value())
        {
            PrintDiagnostics(sink);
            return false;
        }

        std::unique_ptr<loom::Graph> graph = std::move(*realized);
        constexpr BufferUsageBits k_GpuUav = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
        GraphicsResource maskBuf{};
        GraphicsResource sdfBuf{};
        GraphicsResource readbackBuf{};

        const auto cleanup = [&]()
        {
            graph.reset();
            for (const GraphicsResource h : { maskBuf, sdfBuf, readbackBuf })
            {
                if (h)
                {
                    rhi::OperationFuture reply = resources.DestroyResource(h);
                    (void)resources.Wait(reply, planet::erosion::k_TimeoutNs);
                }
            }
        };

        const bool uploaded =
            CreateAndSupplyBufferBytes(resources, *graph, Keys::CascadeMaskIn, std::as_bytes(mask),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Cascade.MaskIn", maskBuf) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::CascadeSdfOut, std::as_bytes(std::span{ out_sdf }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Cascade.SdfOut", sdfBuf) &&
            CreateReadbackBuffer(resources, static_cast<uint64_t>(cellCount) * sizeof(float), "Erosion.Cascade.SdfReadback", readbackBuf);
        if (!uploaded)
        {
            cleanup();
            return false;
        }

        const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);
        while (!graph->Ready() && std::chrono::steady_clock::now() < readyDeadline)
        {
            const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
            resources.Tick(std::span{ &pending, 1u });
            (void)graph->Tick(std::chrono::duration<double>{ 1.0 / 60.0 });
            std::this_thread::yield();
        }

        if (!graph->Ready() || !TickPassGroup(*graph, resources, Keys::CascadeSdfGroup))
        {
            cleanup();
            return false;
        }

        const bool readOk = ReadbackBytes(resources, *graph, sdfBuf, readbackBuf, std::as_writable_bytes(std::span{ out_sdf }));
        cleanup();
        return readOk;
    }

    bool RunGpuUpsampleField(HeadlessBoot& boot,
                             std::span<const float> coarse_field,
                             const planet::erosion::CascadeUpsampleConfig& cfg,
                             std::vector<float>& out_fine)
    {
        using namespace planet::erosion;
        const size_t fineCount = static_cast<size_t>(cfg.FineWidth) * static_cast<size_t>(cfg.FineHeight);
        out_fine.assign(fineCount, 0.0f);

        loom::GraphBuilder builder{ "ErosionCascadeUpsample", "planet_erosion_shaders" };
        BuildCascadeUpsampleGraph(builder, cfg);

        loom::CollectingSink sink{};
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        const loom::CompileInputs compileInputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, compileInputs, sink);
        if (!compiled.has_value())
        {
            PrintDiagnostics(sink);
            return false;
        }

        ResourceContext& resources = boot.Gpu.Resources();
        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), loom::RealizeInputs
        {
            .Resources = resources,
            .Device = device,
            .FrameSlots = k_FrameSlots,
            .Timestamps = loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
            .Debug = loom::LoomDebugModes{},
        });
        if (!realized.has_value())
        {
            PrintDiagnostics(sink);
            return false;
        }

        std::unique_ptr<loom::Graph> graph = std::move(*realized);
        constexpr BufferUsageBits k_GpuUav = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
        GraphicsResource coarseBuf{};
        GraphicsResource fineBuf{};
        GraphicsResource readbackBuf{};

        const auto cleanup = [&]()
        {
            graph.reset();
            for (const GraphicsResource h : { coarseBuf, fineBuf, readbackBuf })
            {
                if (h)
                {
                    rhi::OperationFuture reply = resources.DestroyResource(h);
                    (void)resources.Wait(reply, planet::erosion::k_TimeoutNs);
                }
            }
        };

        const bool uploaded =
            CreateAndSupplyBufferBytes(resources, *graph, Keys::CascadeCoarseIn, std::as_bytes(coarse_field),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Cascade.CoarseIn", coarseBuf) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::CascadeFineOut, std::as_bytes(std::span{ out_fine }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Cascade.FineOut", fineBuf) &&
            CreateReadbackBuffer(resources, static_cast<uint64_t>(fineCount) * sizeof(float), "Erosion.Cascade.UpReadback", readbackBuf);
        if (!uploaded)
        {
            cleanup();
            return false;
        }

        const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);
        while (!graph->Ready() && std::chrono::steady_clock::now() < readyDeadline)
        {
            const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
            resources.Tick(std::span{ &pending, 1u });
            (void)graph->Tick(std::chrono::duration<double>{ 1.0 / 60.0 });
            std::this_thread::yield();
        }

        if (!graph->Ready() || !TickPassGroup(*graph, resources, Keys::CascadeUpsampleGroup))
        {
            cleanup();
            return false;
        }

        const bool readOk = ReadbackBytes(resources, *graph, fineBuf, readbackBuf, std::as_writable_bytes(std::span{ out_fine }));
        cleanup();
        return readOk;
    }
}
