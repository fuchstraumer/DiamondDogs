#include "ErosionCascadeGpu.hpp"
#include "ErosionCascade.hpp"
#include "ErosionGpu.hpp"
#include "ErosionGraph.hpp"
#include "ErosionTypes.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "ResourceContext.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numbers>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    // Runs a one-shot graph that reads one float field and writes another, and reads the output back.
    [[nodiscard]] bool RunFieldGraph(HeadlessBoot& boot,
                                     loom::GraphBuilder& builder,
                                     std::string_view label,
                                     loom::PassGroupKey group,
                                     loom::ResourceKey<loom::Buffer> in_key,
                                     std::span<const float> in_field,
                                     loom::ResourceKey<loom::Buffer> out_key,
                                     size_t out_count,
                                     std::vector<float>& out_field);
}

namespace planet::erosion
{
    bool RunGpuPerturbation(HeadlessBoot& boot,
                            const UniformsHost& uniforms,
                            PatchData& patch,
                            double perturb_m,
                            double sea_level_offset_m,
                            double sigma_perturb_px,
                            int32_t perturb_octaves)
    {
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

        std::unique_ptr<loom::Graph> graph = CompileAndRealize(boot, builder, "perturb");

        if (graph == nullptr)
        {
            return false;
        }

        ResourceContext& resources = boot.Gpu.Resources();
        GraphicsResource handles[5]{};
        const std::vector<float> zeroBed(static_cast<size_t>(cellCount), 0.0f);

        const bool uploaded =
            CreateAndSupplyBufferBytes(resources, *graph, Keys::Uniforms,
                                       std::as_bytes(std::span{ &uniforms, 1u }),
                                       BufferUsageBits::ComputeShaderUBO, ResourceDomain::CPUToGPU, "Erosion.Perturb.Uniforms", handles[0]) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::OceanBase,
                                       std::as_bytes(std::span{ patch.OceanBase }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Perturb.OceanBase", handles[1]) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::BedrockH,
                                       std::as_bytes(std::span{ patch.StartH }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Perturb.BedrockIn", handles[2]) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::BedrockB,
                                       std::as_bytes(std::span{ zeroBed }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Perturb.BedrockOut", handles[3]) &&
            CreateReadbackBuffer(resources, static_cast<uint64_t>(cellCount) * sizeof(float), "Erosion.Perturb.Readback", handles[4]);

        const bool ran =
            uploaded &&
            WaitGraphReady(*graph, resources) &&
            TickPassGroup(*graph, resources, Keys::PerturbGroup) &&
            ReadbackBytes(resources, *graph, handles[3], handles[4], std::as_writable_bytes(std::span{ patch.StartH }));

        graph.reset();
        DestroyHandles(resources, handles);
        return ran;
    }

    bool UpsampleCascadeLevel(HeadlessBoot& boot,
                              const PatchData& coarse_patch,
                              const LevelOutputs& coarse_out,
                              int32_t level,
                              int32_t zoom,
                              int32_t fine_size,
                              double roi_x,
                              double roi_y,
                              double fine_u_octave,
                              PatchData& out_fine)
    {
        const int32_t cw = coarse_patch.Width;
        const int32_t ch = coarse_patch.Height;
        const double invZoom = 1.0 / static_cast<double>(zoom);
        const double span = static_cast<double>(fine_size) * invZoom;
        const double maxOriginX = std::max(2.0, static_cast<double>(cw) - 2.0 - span);
        const double maxOriginY = std::max(2.0, static_cast<double>(ch) - 2.0 - span);
        const double x0 = std::clamp((roi_x * static_cast<double>(cw)) - (0.5 * span), 2.0, maxOriginX);
        const double y0 = std::clamp((roi_y * static_cast<double>(ch)) - (0.5 * span), 2.0, maxOriginY);

        // Coastline of the coarse level's last step, so coast that flooded stays ocean.
        std::vector<float> coarseMask = coarse_patch.OceanBase;
        if (coarse_out.Ocean.size() == coarseMask.size())
        {
            for (size_t i = 0u; i < coarseMask.size(); ++i)
            {
                coarseMask[i] = (coarse_out.Ocean[i] > 0.5f) ? 0.0f : k_LandSentinel;
            }
        }

        std::vector<float> coarseSdf;
        {
            loom::GraphBuilder builder{ "ErosionCascadeSdf", "planet_erosion_shaders" };
            BuildCascadeSdfGraph(builder, CascadeSdfConfig{ .Width = cw, .Height = ch });

            if (!RunFieldGraph(boot, builder, "cascade sdf", Keys::CascadeSdfGroup,
                               Keys::CascadeMaskIn, coarseMask,
                               Keys::CascadeSdfOut, coarseMask.size(), coarseSdf))
            {
                return false;
            }
        }

        const auto upsample = [&](std::span<const float> coarse_field, float clamp_min, bool has_clamp, bool interpolate, std::vector<float>& out_field) -> bool
        {
            const CascadeUpsampleConfig cfg
            {
                .CoarseWidth = cw,
                .CoarseHeight = ch,
                .FineWidth = fine_size,
                .FineHeight = fine_size,
                .X0 = x0,
                .Y0 = y0,
                .InvZoom = invZoom,
                .ClampMin = clamp_min,
                .HasClampMin = has_clamp,
                .Interpolate = interpolate,
            };

            loom::GraphBuilder builder{ "ErosionCascadeUpsample", "planet_erosion_shaders" };
            BuildCascadeUpsampleGraph(builder, cfg);
            const size_t fineCount = static_cast<size_t>(fine_size) * static_cast<size_t>(fine_size);
            return RunFieldGraph(boot, builder, "cascade upsample", Keys::CascadeUpsampleGroup,
                                 Keys::CascadeCoarseIn, coarse_field,
                                 Keys::CascadeFineOut, fineCount, out_field);
        };

        const size_t fineCount = static_cast<size_t>(fine_size) * static_cast<size_t>(fine_size);
        PatchData fine{};
        fine.Width = fine_size;
        fine.Height = fine_size;
        fine.DxM = coarse_patch.DxM * invZoom;
        fine.OriginXM = coarse_patch.OriginXM + (x0 * coarse_patch.DxM);
        fine.OriginYM = coarse_patch.OriginYM + (y0 * coarse_patch.DxM);
        fine.WindX = coarse_patch.WindX;
        fine.WindY = coarse_patch.WindY;
        fine.SeaLevelTempC = coarse_patch.SeaLevelTempC;
        fine.HasStrata = coarse_patch.HasStrata;
        fine.StrataGpu = coarse_patch.StrataGpu;
        fine.StartH.resize(fineCount, 0.0f);
        fine.InitialSediment.resize(fineCount, 0.0f);
        fine.CoarseRefH.resize(fineCount, 0.0f);
        fine.SeafloorH.resize(fineCount, 0.0f);
        fine.OceanBase.resize(fineCount, k_LandSentinel);
        fine.EdgeInflow.resize(fineCount, 0.0f);
        fine.OctaveWave.resize(fineCount, 0.0f);
        fine.FoldStrikeEast.resize(fineCount, 1.0f);
        fine.FoldStrikeNorth.resize(fineCount, 0.0f);

        std::vector<float> sdfFine;
        std::vector<float> bedFine;
        std::vector<float> sedFine;
        std::vector<float> strikeEFine;
        std::vector<float> strikeNFine;

        const bool upOk =
            upsample(coarseSdf, 0.0f, false, false, sdfFine) &&
            upsample(coarse_out.BedrockH, 0.0f, false, true, bedFine) &&
            upsample(coarse_out.SedimentH, 0.0f, true, false, sedFine) &&
            upsample(coarse_out.WearH, 0.0f, true, false, fine.InitialWear) &&
            upsample(coarse_patch.UpliftRate, 0.0f, false, false, fine.UpliftRate) &&
            upsample(coarse_patch.SedSupply, 0.0f, true, false, fine.SedSupply) &&
            upsample(coarse_patch.KMult, 0.05f, true, false, fine.KMult) &&
            upsample(coarse_out.PrecipEff.empty() ? coarse_patch.Precip : coarse_out.PrecipEff, 0.0f, true, false, fine.Precip) &&
            upsample(coarse_patch.FoldStrikeEast, 0.0f, false, false, strikeEFine) &&
            upsample(coarse_patch.FoldStrikeNorth, 0.0f, false, false, strikeNFine) &&
            upsample(coarse_patch.BandStrength, 0.0f, true, false, fine.BandStrength) &&
            upsample(coarse_patch.FoldWavelengthKm, 1.0f, true, false, fine.FoldWavelengthKm);

        if (!upOk)
        {
            return false;
        }

        const double fineScale = std::pow(2.0, level);
        for (int32_t fy = 0; fy < fine_size; ++fy)
        {
            const double yM = fine.OriginYM + (static_cast<double>(fy) * fine.DxM);
            for (int32_t fx = 0; fx < fine_size; ++fx)
            {
                const size_t idx = (static_cast<size_t>(fy) * static_cast<size_t>(fine_size)) + static_cast<size_t>(fx);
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

                if (fine_u_octave > 0.0)
                {
                    fine.UpliftRate[idx] += static_cast<float>(fine_u_octave * 1.0e-3 * static_cast<double>(octaveWave));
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
        const float coarseCellArea = static_cast<float>(coarse_patch.DxM * coarse_patch.DxM);
        const auto injectBorderInflow = [&](int32_t fx, int32_t fy, int32_t out_dx, int32_t out_dy)
        {
            const size_t fineIdx = (static_cast<size_t>(fy) * static_cast<size_t>(fine_size)) + static_cast<size_t>(fx);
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
            const float hIn = coarse_out.BedrockH[idxIn] + coarse_out.SedimentH[idxIn];
            const float hOut = coarse_out.BedrockH[idxOut] + coarse_out.SedimentH[idxOut];
            if (hOut > hIn)
            {
                fine.EdgeInflow[fineIdx] += std::max(0.0f, coarse_out.DrainArea[idxOut] - coarseCellArea) * static_cast<float>(invZoom);
            }
        };

        for (int32_t fx = 1; fx + 1 < fine_size; ++fx)
        {
            injectBorderInflow(fx, 1, 0, -1);
            injectBorderInflow(fx, fine_size - 2, 0, 1);
        }
        for (int32_t fy = 1; fy + 1 < fine_size; ++fy)
        {
            injectBorderInflow(1, fy, -1, 0);
            injectBorderInflow(fine_size - 2, fy, 1, 0);
        }

        out_fine = std::move(fine);
        return true;
    }
}

namespace
{
    bool RunFieldGraph(HeadlessBoot& boot,
                       loom::GraphBuilder& builder,
                       std::string_view label,
                       loom::PassGroupKey group,
                       loom::ResourceKey<loom::Buffer> in_key,
                       std::span<const float> in_field,
                       loom::ResourceKey<loom::Buffer> out_key,
                       size_t out_count,
                       std::vector<float>& out_field)
    {
        using namespace planet::erosion;
        out_field.assign(out_count, 0.0f);

        std::unique_ptr<loom::Graph> graph = CompileAndRealize(boot, builder, label);

        if (graph == nullptr)
        {
            return false;
        }

        ResourceContext& resources = boot.Gpu.Resources();
        GraphicsResource handles[3]{};

        const bool uploaded =
            CreateAndSupplyBufferBytes(resources, *graph, in_key, std::as_bytes(in_field),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Field.In", handles[0]) &&
            CreateAndSupplyBufferBytes(resources, *graph, out_key, std::as_bytes(std::span{ out_field }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Field.Out", handles[1]) &&
            CreateReadbackBuffer(resources, static_cast<uint64_t>(out_count) * sizeof(float), "Erosion.Field.Readback", handles[2]);

        const bool ran =
            uploaded &&
            WaitGraphReady(*graph, resources) &&
            TickPassGroup(*graph, resources, group) &&
            ReadbackBytes(resources, *graph, handles[1], handles[2], std::as_writable_bytes(std::span{ out_field }));

        graph.reset();
        DestroyHandles(resources, handles);
        return ran;
    }

}

namespace planet::erosion
{
    void BuildAnchorTarget(const PatchData& coarse_patch,
                           const LevelOutputs& coarse_final,
                           int32_t zoom,
                           int32_t block_coarse,
                           PatchData& fine)
    {
        const size_t fineCount = static_cast<size_t>(fine.Width) * static_cast<size_t>(fine.Height);
        const int32_t x0 = static_cast<int32_t>(std::lround((fine.OriginXM - coarse_patch.OriginXM) / coarse_patch.DxM));
        const int32_t y0 = static_cast<int32_t>(std::lround((fine.OriginYM - coarse_patch.OriginYM) / coarse_patch.DxM));
        fine.AnchorTargetH.assign(fineCount, 0.0f);
        fine.AnchorBlockCells = block_coarse * zoom;

        for (int32_t fy = 0; fy < fine.Height; ++fy)
        {
            const int32_t cy = std::clamp(y0 + (fy / zoom), 0, coarse_patch.Height - 1);
            for (int32_t fx = 0; fx < fine.Width; ++fx)
            {
                const int32_t cx = std::clamp(x0 + (fx / zoom), 0, coarse_patch.Width - 1);
                const size_t c = (static_cast<size_t>(cy) * static_cast<size_t>(coarse_patch.Width)) + static_cast<size_t>(cx);
                const size_t i = (static_cast<size_t>(fy) * static_cast<size_t>(fine.Width)) + static_cast<size_t>(fx);
                fine.AnchorTargetH[i] = coarse_final.BedrockH[c] + coarse_final.SedimentH[c];
            }
        }
    }
}
