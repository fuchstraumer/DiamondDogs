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
#include <queue>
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
    void PrepareAmplifyInputs(const planet::erosion::RunOptions& options,
                              const planet::erosion::PatchData& patch,
                              planet::erosion::AmpUniformsHost& out_uniforms,
                              std::vector<planet::erosion::VolcanoSiteHost>& out_sites,
                              int32_t& out_strato_count,
                              int32_t& out_scoria_count);
    [[nodiscard]] bool ReadbackBytes(ResourceContext& resources,
                                     const loom::Graph& graph,
                                     GraphicsResource src,
                                     GraphicsResource staging,
                                     std::span<std::byte> dst);
    void DestroyBuffers(ResourceContext& resources, const SimBuffers& bufs);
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
            currentPatch = UpsampleCascadeLevel(currentPatch, currentOut, roiX, roiY, zoom, fineSize, fineSize, lvl, options.FineUOctave);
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

        if (options.PerturbM > 0.0)
        {
            const size_t count = static_cast<size_t>(cellCount);

            // White noise blurred by a separable Gaussian of sigma_px, normalized to unit standard deviation.
            const auto blurredNoise = [&](double sigma_px, uint32_t seed) -> std::vector<double>
            {
                const int32_t radius = std::max(1, static_cast<int32_t>(std::ceil(3.0 * sigma_px)));
                std::vector<double> kernel(static_cast<size_t>((radius * 2) + 1), 0.0);
                double kSum = 0.0;

                for (int32_t k = -radius; k <= radius; ++k)
                {
                    const double w = std::exp(-0.5 * (static_cast<double>(k * k) / (sigma_px * sigma_px)));
                    kernel[static_cast<size_t>(k + radius)] = w;
                    kSum += w;
                }

                for (double& w : kernel)
                {
                    w /= kSum;
                }

                std::vector<double> raw(count, 0.0);

                for (int32_t y = 0; y < patch.Height; ++y)
                {
                    for (int32_t x = 0; x < patch.Width; ++x)
                    {
                        uint32_t h = (static_cast<uint32_t>(x) * 0x9E3779B1u) ^ (static_cast<uint32_t>(y) * 0x85EBCA77u) ^ seed;
                        h ^= h >> 16u;
                        h *= 0x7FEB352Du;
                        h ^= h >> 15u;
                        h *= 0x846CA68Bu;
                        h ^= h >> 16u;
                        raw[(static_cast<size_t>(y) * static_cast<size_t>(patch.Width)) + static_cast<size_t>(x)] =
                            (static_cast<double>(h >> 8u) * (2.0 / 16777216.0)) - 1.0;
                    }
                }

                std::vector<double> tmp(count, 0.0);
                std::vector<double> out(count, 0.0);

                for (int32_t y = 0; y < patch.Height; ++y)
                {
                    for (int32_t x = 0; x < patch.Width; ++x)
                    {
                        double acc = 0.0;

                        for (int32_t k = -radius; k <= radius; ++k)
                        {
                            const int32_t sx = std::clamp(x + k, 0, patch.Width - 1);
                            acc += kernel[static_cast<size_t>(k + radius)] * raw[(static_cast<size_t>(y) * static_cast<size_t>(patch.Width)) + static_cast<size_t>(sx)];
                        }

                        tmp[(static_cast<size_t>(y) * static_cast<size_t>(patch.Width)) + static_cast<size_t>(x)] = acc;
                    }
                }

                double sumSq = 0.0;

                for (int32_t y = 0; y < patch.Height; ++y)
                {
                    for (int32_t x = 0; x < patch.Width; ++x)
                    {
                        double acc = 0.0;

                        for (int32_t k = -radius; k <= radius; ++k)
                        {
                            const int32_t sy = std::clamp(y + k, 0, patch.Height - 1);
                            acc += kernel[static_cast<size_t>(k + radius)] * tmp[(static_cast<size_t>(sy) * static_cast<size_t>(patch.Width)) + static_cast<size_t>(x)];
                        }

                        out[(static_cast<size_t>(y) * static_cast<size_t>(patch.Width)) + static_cast<size_t>(x)] = acc;
                        sumSq += acc * acc;
                    }
                }

                const double invStd = 1.0 / std::sqrt(std::max(sumSq / static_cast<double>(count), 1.0e-24));

                for (double& v : out)
                {
                    v *= invStd;
                }

                return out;
            };

            // Fine levels: octaves at sigma, 2 sigma, 4 sigma, 8 sigma with amplitude rising 2^0.8 per octave, so the
            // missing sub-coarse relief has a fractal spectrum. Level 0 keeps one octave.
            std::vector<double> noise(count, 0.0);

            for (int32_t o = 0; o < perturb_octaves; ++o)
            {
                const double weight = std::pow(2.0, 0.8 * static_cast<double>(o));
                const std::vector<double> octave = blurredNoise(sigma_perturb_px * std::pow(2.0, static_cast<double>(o)), 7u + (977u * static_cast<uint32_t>(o)));

                for (size_t i = 0u; i < count; ++i)
                {
                    noise[i] += weight * octave[i];
                }

            }

            // Peak-normalized, as before, so level 0 (one octave) moves by at most PerturbM exactly as it did.
            double maxAbs = 1.0e-12;

            for (const double v : noise)
            {
                maxAbs = std::max(maxAbs, std::abs(v));
            }

            const double invNorm = 1.0 / maxAbs;
            const float minLand = static_cast<float>(0.5 + options.SeaLevelOffsetM);
            const float invTwoDx = static_cast<float>(0.5 / patch.DxM);

            for (int32_t y = 1; y + 1 < patch.Height; ++y)
            {
                for (int32_t x = 1; x + 1 < patch.Width; ++x)
                {
                    const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(patch.Width)) + static_cast<size_t>(x);

                    if (patch.OceanBase[idx] <= k_LandSentinel * 0.5f && patch.StartH[idx] >= minLand)
                    {
                        // Fine levels scale the noise by the coarse slope: steep ground gets more relief, flats stay calm.
                        float relief = 1.0f;

                        if (perturb_octaves > 1)
                        {
                            const float sx = (patch.StartH[idx + 1u] - patch.StartH[idx - 1u]) * invTwoDx;
                            const float sy = (patch.StartH[idx + static_cast<size_t>(patch.Width)] - patch.StartH[idx - static_cast<size_t>(patch.Width)]) * invTwoDx;
                            relief = std::clamp(0.3f + (5.0f * std::sqrt((sx * sx) + (sy * sy))), 0.3f, 2.5f);
                        }

                        const float delta = static_cast<float>(noise[idx] * invNorm * options.PerturbM) * relief;
                        patch.StartH[idx] = std::max(minLand, patch.StartH[idx] + delta);
                    }
                }
            }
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
            struct FillNode
            {
                float WaterH;
                int32_t Idx;

                bool operator>(const FillNode& other) const noexcept
                {
                    return WaterH > other.WaterH;
                }
            };

            const float seaStart = static_cast<float>(options.SeaLevelOffsetM);
            const float eps = static_cast<float>(options.FillEpsM);
            std::vector<uint8_t> done(static_cast<size_t>(cellCount), 0u);
            std::priority_queue<FillNode, std::vector<FillNode>, std::greater<FillNode>> open;

            for (int32_t y = 0; y < patch.Height; ++y)
            {
                for (int32_t x = 0; x < patch.Width; ++x)
                {
                    const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(patch.Width)) + static_cast<size_t>(x);
                    const bool border = (x == 0) || (y == 0) || (x + 1 == patch.Width) || (y + 1 == patch.Height);
                    initWater[i] = patch.StartH[i] + patch.InitialSediment[i];

                    if (border || patch.MarineSpillH[i] < seaStart)
                    {
                        done[i] = 1u;
                        open.push(FillNode{ .WaterH = initWater[i], .Idx = static_cast<int32_t>(i) });
                    }
                }
            }

            constexpr int32_t k_FillDx[8]{ 1, 1, 0, -1, -1, -1, 0, 1 };
            constexpr int32_t k_FillDy[8]{ 0, 1, 1, 1, 0, -1, -1, -1 };

            while (!open.empty())
            {
                const FillNode cur = open.top();
                open.pop();
                const int32_t cx = cur.Idx % patch.Width;
                const int32_t cy = cur.Idx / patch.Width;

                for (int32_t k = 0; k < 8; ++k)
                {
                    const int32_t nx = cx + k_FillDx[k];
                    const int32_t ny = cy + k_FillDy[k];

                    if (nx < 0 || ny < 0 || nx >= patch.Width || ny >= patch.Height)
                    {
                        continue;
                    }

                    const size_t n = (static_cast<size_t>(ny) * static_cast<size_t>(patch.Width)) + static_cast<size_t>(nx);

                    if (done[n] != 0u)
                    {
                        continue;
                    }

                    done[n] = 1u;
                    initWater[n] = std::max(initWater[n], cur.WaterH + eps);
                    open.push(FillNode{ .WaterH = initWater[n], .Idx = static_cast<int32_t>(n) });
                }
            }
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
            struct FloodNode
            {
                float SpillH;
                int32_t Idx;
                bool operator>(const FloodNode& other) const noexcept
                {
                    return SpillH > other.SpillH;
                }
            };

            std::priority_queue<FloodNode, std::vector<FloodNode>, std::greater<FloodNode>> pq;
            std::vector<uint8_t> visited(static_cast<size_t>(cellCount), 0u);

            for (int32_t y = 0; y < patch.Height; ++y)
            {
                for (int32_t x = 0; x < patch.Width; ++x)
                {
                    const int32_t idx = (y * patch.Width) + x;
                    const bool isBorder = (x == 0) || (y == 0) || (x + 1 == patch.Width) || (y + 1 == patch.Height);
                    const bool isSea = oceanOut[static_cast<size_t>(idx)] > 0.5f;

                    if (isSea || isBorder)
                    {
                        visited[static_cast<size_t>(idx)] = 1u;
                        pq.push(FloodNode{ .SpillH = isSea ? seaThresh : heightOut[static_cast<size_t>(idx)], .Idx = idx });
                    }
                }
            }

            constexpr int32_t k_Dx[8]{ 1, 1, 0, -1, -1, -1, 0, 1 };
            constexpr int32_t k_Dy[8]{ 0, 1, 1, 1, 0, -1, -1, -1 };

            while (!pq.empty())
            {
                const FloodNode cur = pq.top();
                pq.pop();
                const int32_t cx = cur.Idx % patch.Width;
                const int32_t cy = cur.Idx / patch.Width;

                for (int32_t k = 0; k < 8; ++k)
                {
                    const int32_t nx = cx + k_Dx[k];
                    const int32_t ny = cy + k_Dy[k];

                    if (nx < 0 || ny < 0 || nx >= patch.Width || ny >= patch.Height)
                    {
                        continue;
                    }

                    const int32_t nIdx = (ny * patch.Width) + nx;

                    if (visited[static_cast<size_t>(nIdx)] != 0u)
                    {
                        continue;
                    }

                    visited[static_cast<size_t>(nIdx)] = 1u;
                    const float nh = heightOut[static_cast<size_t>(nIdx)];
                    const float spill = std::max(nh, cur.SpillH);
                    const float depth = spill - nh;

                    // Ice fills its basin: a hollow under a glacier is not a lake.
                    if (depth > 0.25f && iceOut[static_cast<size_t>(nIdx)] < 1.0f)
                    {
                        lakeDepthOut[static_cast<size_t>(nIdx)] = depth;
                    }

                    pq.push(FloodNode{ .SpillH = spill, .Idx = nIdx });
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

    void PrepareAmplifyInputs(const planet::erosion::RunOptions& options,
                              const planet::erosion::PatchData& patch,
                              planet::erosion::AmpUniformsHost& out_uniforms,
                              std::vector<planet::erosion::VolcanoSiteHost>& out_sites,
                              int32_t& out_strato_count,
                              int32_t& out_scoria_count)
    {
        using namespace planet::erosion;
        const int32_t width = patch.Width;
        const int32_t height = patch.Height;
        const int32_t cellCount = width * height;
        const float landThreshold = k_LandSentinel * 0.5f;

        std::vector<float> landEdot;
        landEdot.reserve(static_cast<size_t>(cellCount));
        std::vector<float> landGrowth;
        landGrowth.reserve(static_cast<size_t>(cellCount));

        for (int32_t i = 0; i < cellCount; ++i)
        {
            if (patch.OceanBase[static_cast<size_t>(i)] <= landThreshold)
            {
                landEdot.push_back(patch.EdotPerMy[static_cast<size_t>(i)]);
                landGrowth.push_back(patch.VolcGrowthKmMy[static_cast<size_t>(i)]);
            }
        }

        const auto percentileOf = [](std::vector<float>& vals, double pct) -> float
        {
            if (vals.empty())
            {
                return 0.0f;
            }

            const size_t idx = static_cast<size_t>(std::clamp(pct * 0.01 * static_cast<double>(vals.size() - 1u),
                                                              0.0,
                                                              static_cast<double>(vals.size() - 1u)));
            std::ranges::nth_element(vals, vals.begin() + static_cast<ptrdiff_t>(idx));
            return vals[idx];
        };

        const float edotP50 = percentileOf(landEdot, 50.0);
        const float edotP90 = percentileOf(landEdot, 90.0);
        const float edotDenom = std::max(edotP90 - edotP50, 1.0e-6f);

        double foldU2Sum = 0.0;
        int32_t foldUCnt = 0;
        double plainsU2Sum = 0.0;
        int32_t plainsUCnt = 0;

        for (int32_t i = 0; i < cellCount; ++i)
        {
            const size_t idx = static_cast<size_t>(i);

            if (patch.OceanBase[idx] > landThreshold)
            {
                continue;
            }

            const float t = std::clamp((patch.EdotPerMy[idx] - edotP50) / edotDenom, 0.0f, 1.0f);
            const float activity = t * t * (3.0f - (2.0f * t));
            const float gate = patch.BandStrength[idx] * (0.35f + (0.65f * activity));
            const double uVal = static_cast<double>(patch.UpliftRate[idx]);

            if (gate > 0.2f)
            {
                foldU2Sum += uVal * uVal;
                ++foldUCnt;
            }

            if (patch.BandStrength[idx] <= 0.15f)
            {
                plainsU2Sum += uVal * uVal;
                ++plainsUCnt;
            }
        }

        const float foldURefMYr = static_cast<float>(std::max((foldUCnt > 0) ? std::sqrt(foldU2Sum / static_cast<double>(foldUCnt)) : 0.0, 0.05e-3));
        const float plainsURefMYr = static_cast<float>(std::max((plainsUCnt > 0) ? std::sqrt(plainsU2Sum / static_cast<double>(plainsUCnt)) : 0.0, 0.01e-3));

        out_sites.clear();
        out_strato_count = 0;
        out_scoria_count = 0;

        if (options.AmpVolcanoes && !landGrowth.empty())
        {
            const float p90 = percentileOf(landGrowth, 90.0);
            const float p92 = percentileOf(landGrowth, 92.0);
            const float p98 = percentileOf(landGrowth, 98.0);

            if (p98 > 1.0e-6f)
            {
                constexpr int32_t k_CoastGuardPx = 4;
                std::vector<uint8_t> interior(static_cast<size_t>(cellCount), 0u);

                for (int32_t y = k_CoastGuardPx; y < height - k_CoastGuardPx; ++y)
                {
                    for (int32_t x = k_CoastGuardPx; x < width - k_CoastGuardPx; ++x)
                    {
                        bool ok = true;

                        for (int32_t dy = -k_CoastGuardPx; dy <= k_CoastGuardPx && ok; ++dy)
                        {
                            for (int32_t dx = -k_CoastGuardPx; dx <= k_CoastGuardPx; ++dx)
                            {
                                const size_t nIdx = (static_cast<size_t>(y + dy) * static_cast<size_t>(width)) + static_cast<size_t>(x + dx);

                                if (patch.OceanBase[nIdx] > landThreshold)
                                {
                                    ok = false;
                                    break;
                                }
                            }
                        }

                        if (ok)
                        {
                            interior[(static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x)] = 1u;
                        }
                    }
                }

                // Stratovolcanoes: local maxima within 30 km above p90, at least 30 km apart
                const int32_t stratoWinPx = std::max(3, static_cast<int32_t>(std::lround(30000.0 / patch.DxM)));
                const int32_t stratoHalf = stratoWinPx / 2;
                struct Cand
                {
                    int32_t X;
                    int32_t Y;
                    float Growth;
                };
                std::vector<Cand> stratoCands;

                for (int32_t y = k_CoastGuardPx; y < height - k_CoastGuardPx; ++y)
                {
                    for (int32_t x = k_CoastGuardPx; x < width - k_CoastGuardPx; ++x)
                    {
                        const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x);

                        if (interior[idx] == 0u || patch.VolcGrowthKmMy[idx] <= p90)
                        {
                            continue;
                        }

                        const float g = patch.VolcGrowthKmMy[idx];
                        bool isMax = true;
                        const int32_t y0 = std::max(0, y - stratoHalf);
                        const int32_t y1 = std::min(height - 1, y + stratoHalf);
                        const int32_t x0 = std::max(0, x - stratoHalf);
                        const int32_t x1 = std::min(width - 1, x + stratoHalf);

                        for (int32_t ny = y0; ny <= y1 && isMax; ++ny)
                        {
                            for (int32_t nx = x0; nx <= x1; ++nx)
                            {
                                if (patch.VolcGrowthKmMy[(static_cast<size_t>(ny) * static_cast<size_t>(width)) + static_cast<size_t>(nx)] > g)
                                {
                                    isMax = false;
                                    break;
                                }
                            }
                        }

                        if (isMax)
                        {
                            stratoCands.push_back(Cand{ .X = x, .Y = y, .Growth = g });
                        }
                    }
                }

                const auto sortDesc = [](const Cand& a, const Cand& b) -> bool
                {
                    return a.Growth > b.Growth;
                };
                std::ranges::sort(stratoCands, sortDesc);

                const int64_t stratoDist2 = static_cast<int64_t>(stratoWinPx) * static_cast<int64_t>(stratoWinPx);
                std::vector<std::pair<int32_t, int32_t>> stratoAccepted;

                for (const Cand& c : stratoCands)
                {
                    bool clear = true;

                    for (const auto& [ax, ay] : stratoAccepted)
                    {
                        const int64_t dx = static_cast<int64_t>(c.X - ax);
                        const int64_t dy = static_cast<int64_t>(c.Y - ay);

                        if ((dx * dx) + (dy * dy) < stratoDist2)
                        {
                            clear = false;
                            break;
                        }
                    }

                    if (clear)
                    {
                        stratoAccepted.emplace_back(c.X, c.Y);
                        const size_t idx = (static_cast<size_t>(c.Y) * static_cast<size_t>(width)) + static_cast<size_t>(c.X);
                        const float hM = std::min(2500.0f, 150.0f * patch.VolcKm[idx]);
                        out_sites.push_back(VolcanoSiteHost
                        {
                            .PosXM = static_cast<float>(patch.OriginXM + (static_cast<double>(c.X) * patch.DxM)),
                            .PosYM = static_cast<float>(patch.OriginYM + (static_cast<double>(c.Y) * patch.DxM)),
                            .HeightM = hM,
                            .RadiusM = 10000.0f,
                            .CraterRadiusM = 500.0f,
                            .CraterDepthM = 150.0f,
                            .IsStrato = 1u,
                            .Pad = 0u,
                        });
                        ++out_strato_count;
                    }
                }

                // Scoria cones: p92..p98, 12 km Poisson thinning
                std::vector<std::pair<int32_t, int32_t>> scoriaCands;

                for (int32_t y = k_CoastGuardPx; y < height - k_CoastGuardPx; ++y)
                {
                    for (int32_t x = k_CoastGuardPx; x < width - k_CoastGuardPx; ++x)
                    {
                        const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x);
                        const float g = patch.VolcGrowthKmMy[idx];

                        if (interior[idx] != 0u && g > p92 && g <= p98)
                        {
                            scoriaCands.emplace_back(x, y);
                        }
                    }
                }

                uint64_t rngState = static_cast<uint64_t>(static_cast<uint32_t>(options.AmpSeed)) * 6364136223846793005ull + 1442695040888963407ull;

                for (size_t i = scoriaCands.size(); i > 1u; --i)
                {
                    rngState = (rngState * 6364136223846793005ull) + 1442695040888963407ull;
                    const size_t j = static_cast<size_t>((rngState >> 32u) % i);
                    std::swap(scoriaCands[i - 1u], scoriaCands[j]);
                }

                const double scoriaSpacePx = 12000.0 / patch.DxM;
                const double scoriaDist2 = scoriaSpacePx * scoriaSpacePx;
                std::vector<std::pair<int32_t, int32_t>> scoriaAccepted;

                for (const auto& [cx, cy] : scoriaCands)
                {
                    bool clear = true;

                    for (const auto& [ax, ay] : scoriaAccepted)
                    {
                        const double dx = static_cast<double>(cx - ax);
                        const double dy = static_cast<double>(cy - ay);

                        if ((dx * dx) + (dy * dy) < scoriaDist2)
                        {
                            clear = false;
                            break;
                        }
                    }

                    if (clear)
                    {
                        scoriaAccepted.emplace_back(cx, cy);
                        const size_t idx = (static_cast<size_t>(cy) * static_cast<size_t>(width)) + static_cast<size_t>(cx);
                        const float frac = std::clamp((patch.VolcGrowthKmMy[idx] - p92) / 0.2f, 0.0f, 1.0f);
                        out_sites.push_back(VolcanoSiteHost
                        {
                            .PosXM = static_cast<float>(patch.OriginXM + (static_cast<double>(cx) * patch.DxM)),
                            .PosYM = static_cast<float>(patch.OriginYM + (static_cast<double>(cy) * patch.DxM)),
                            .HeightM = 100.0f + (150.0f * frac),
                            .RadiusM = 1000.0f,
                            .CraterRadiusM = 0.0f,
                            .CraterDepthM = 0.0f,
                            .IsStrato = 0u,
                            .Pad = 0u,
                        });
                        ++out_scoria_count;
                    }
                }
            }
        }

        const double blockPx = std::max(4.0, std::round(25000.0 / patch.DxM));
        const float blurSigmaPx = static_cast<float>(0.45 * blockPx);
        const uint32_t blurRadiusPx = static_cast<uint32_t>(std::clamp(static_cast<int32_t>(std::ceil(2.5 * static_cast<double>(blurSigmaPx))), 1, 32));

        out_uniforms = AmpUniformsHost
        {
            .Seed = static_cast<uint32_t>(options.AmpSeed),
            .VolcanoCount = static_cast<uint32_t>(out_sites.size()),
            .BlurRadiusPx = blurRadiusPx,
            .AmpFlags = 0u,
            .Aspect = 2.5f,
            .WarpKm = 10.0f,
            .WarpWavelengthKm = 45.0f,
            .KContrast = 0.75f,
            .UContrast = 0.25f,
            .FoldURel = static_cast<float>(options.AmpFoldURel),
            .FoldURefMYr = foldURefMYr,
            .SegmentKm = static_cast<float>(options.AmpSegmentKm),
            .OldBeltKBoost = static_cast<float>(options.AmpOldBeltKBoost),
            .OldBeltExhumLo = static_cast<float>(options.AmpOldBeltExhumLo),
            .OldBeltExhumHi = static_cast<float>(options.AmpOldBeltExhumHi),
            .EdotP50 = edotP50,
            .EdotP90 = edotP90,
            .PlainsURel = static_cast<float>(options.AmpPlainsURel),
            .PlainsURefMYr = plainsURefMYr,
            .BlurSigmaPx = blurSigmaPx,
            .VolcanoKMult = static_cast<float>(options.AmpVolcanoKMult),
            .AmpPad0 = 0.0f,
            .AmpPad1 = 0.0f,
            .AmpPad2 = 0.0f,
        };
    }
}
