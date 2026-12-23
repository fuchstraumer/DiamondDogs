#include "ErosionCascadeGpu.hpp"
#include "ErosionCascade.hpp"
#include "ErosionGpu.hpp"
#include "ErosionGraph.hpp"
#include "ErosionInheritedLakes.hpp"
#include "ErosionTypes.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "ResourceContext.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <memory>
#include <numbers>
#include <numeric>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    // Land of a fine level starts, and its border stays, at least this high above the datum.
    constexpr float k_MinLandGroundM = 0.5f;
    // A river that enters the patch closes the border on each side of its inlet, up to this many coarse cells away.
    constexpr int32_t k_InletReachCells = 4;
    // An edge detail needs this many cells, as in the patch tool.
    constexpr double k_BendCells = 2.5;
    // The longest wave that bends the ground of a fine level, in coarse cells.
    constexpr double k_LongestBendCells = 8.0;
    // The D8 neighbours in the order of the packed MFD weights (k_D8Offset in Common.slang).
    constexpr std::array<std::array<int32_t, 2>, 8> k_FlowDirs
    {{
        { 1, 0 },
        { 1, -1 },
        { 0, -1 },
        { -1, -1 },
        { -1, 0 },
        { -1, 1 },
        { 0, 1 },
        { 1, 1 },
    }};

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

    // The place of a node in its parent's grid, in cells of the parent, and how many of its cells fit along one of them.
    struct NodePlace
    {
        int32_t X0;
        int32_t Y0;
        int32_t Zoom;
    };

    [[nodiscard]] bool FindNodePlace(const planet::erosion::PatchData& parent, const planet::erosion::PatchData& node, NodePlace& out_place);

    // The place in the coarse grid that each fine cell reads its ground from. Empty = straight below it.
    struct BentPlaces
    {
        std::vector<float> Column;
        std::vector<float> Row;
    };

    // The column and the row of each cell of a grid, as fields. The upsample of them is the place that a fine cell reads.
    [[nodiscard]] BentPlaces OwnPlaces(int32_t width, int32_t height);
    // How far (m) the ground of fine cell (x, y) comes from beside the place straight below it.
    [[nodiscard]] std::array<double, 2> GroundShiftM(const planet::erosion::PatchData& coarse_patch,
                                                     const planet::erosion::PatchData& fine,
                                                     const BentPlaces& places,
                                                     int32_t x,
                                                     int32_t y);

    // The rock model of each cell of the fine level. The edges between terranes move with the ground, and get the bends that only
    // this level resolves.
    [[nodiscard]] std::vector<uint32_t> RefineStrataIndex(const planet::erosion::PatchData& coarse_patch,
                                                          const planet::erosion::PatchData& fine,
                                                          const BentPlaces& places);
    // The kind of lava of each fine cell: that of its coarse cell, or of the nearest one with lava beside it. 0 = none.
    [[nodiscard]] std::vector<float> RefineLavaKind(const planet::erosion::PatchData& coarse_patch,
                                                    std::span<const planet::erosion::LavaCell> lava,
                                                    const planet::erosion::PatchData& fine,
                                                    const BentPlaces& places);

    // Fills fine.AnchorFrameH with the coarse level's ground through the fine level's time (constant over each coarse
    // cell, the same cell map that drift.py uses) and sets fine.AnchorBlockCells to block_coarse x zoom.
    void BuildAnchorTarget(const planet::erosion::PatchData& coarse_patch,
                           const planet::erosion::LevelOutputs& coarse_final,
                           const NodePlace& place,
                           int32_t block_coarse,
                           double fine_span_yr,
                           planet::erosion::PatchData& fine);

    // Fills fine.EdgeCells, EdgeFrameYr and EdgeFrameH: the path of each border cell from its start height to the coarse
    // level's final ground, through the coarse frames. Both levels end at the same time.
    void BuildEdgeHistory(const planet::erosion::PatchData& coarse_patch,
                          const planet::erosion::LevelOutputs& coarse_final,
                          double fine_span_yr,
                          planet::erosion::PatchData& fine);

    // Bilinear values of the coarse level's frames of one field at the cells of the fine level, and their times since the
    // fine level started. Leaves both empty when the coarse level has no such field.
    void ResampleFrames(const planet::erosion::PatchData& coarse_patch,
                        const planet::erosion::LevelOutputs& coarse_final,
                        const std::vector<std::vector<float>>& coarse_frames,
                        double fine_span_yr,
                        const planet::erosion::PatchData& fine,
                        std::vector<double>& out_yr,
                        std::vector<std::vector<float>>& out_frames);

    // Fills fine.InflowCells and the inflow frames, and sets EdgeInflow to the first frame: the water and sediment that the
    // coarse level routes from a cell outside the fine patch into a cell inside it, through the coarse frames. Also fills
    // OutletCells and OutletFrameM2, which close the border where a river comes in.
    void BuildEdgeInflow(const planet::erosion::PatchData& coarse_patch,
                         const planet::erosion::LevelOutputs& coarse_final,
                         double fine_span_yr,
                         planet::erosion::PatchData& fine);

    // A place in the coarse level's grid, in cells between cell centres.
    struct CoarsePlace
    {
        int32_t X;
        int32_t Y;
        double Tx;
        double Ty;
    };

    // The place of (fine_x, fine_y), in cells of the fine level from its corner.
    [[nodiscard]] CoarsePlace FindCoarsePlace(const planet::erosion::PatchData& coarse_patch, const planet::erosion::PatchData& fine, double fine_x, double fine_y);
    // Bilinear value of a coarse field.
    [[nodiscard]] double SampleCoarse(const planet::erosion::PatchData& coarse_patch, std::span<const float> field, const CoarsePlace& place);
    // The highest lake level among the four coarse cells around a place. The caller compares it with the ground, so the shore
    // follows the fine ground.
    [[nodiscard]] float LakeLevelNear(const planet::erosion::PatchData& coarse_patch, std::span<const float> lake_levels, const CoarsePlace& place);

    // Fills fine.ParentLakes and OutletFrameLakeM. Leaves both empty when no large lake of the coarse level touches the patch.
    void BuildParentLakes(const planet::erosion::PatchData& coarse_patch,
                          const planet::erosion::LevelOutputs& coarse_final,
                          const NodePlace& place,
                          double fine_span_yr,
                          planet::erosion::PatchData& fine);
}

namespace planet::erosion
{
    bool RunGpuPerturbation(HeadlessBoot& boot,
                            const UniformsHost& uniforms,
                            PatchData& patch,
                            double perturb_m,
                            double sea_level_offset_m,
                            double sigma_perturb_px,
                            int32_t perturb_octaves,
                            double start_relief_m)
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
            .OriginXM = patch.OriginXM,
            .OriginYM = patch.OriginYM,
            .StartReliefM = start_relief_m,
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
                              const LevelStart& coarse_start,
                              int32_t level,
                              int32_t zoom,
                              int32_t fine_size,
                              double roi_x,
                              double roi_y,
                              double fine_u_octave,
                              double level_bend,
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

        // Coastline of the coarse level at the start time, so coast that flooded stays ocean.
        std::vector<float> coarseMask = coarse_patch.OceanBase;
        if (coarse_start.Ocean.size() == coarseMask.size())
        {
            for (size_t i = 0u; i < coarseMask.size(); ++i)
            {
                coarseMask[i] = (coarse_start.Ocean[i] > 0.5f) ? 0.0f : k_LandSentinel;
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
                .OriginXM = coarse_patch.OriginXM + (x0 * coarse_patch.DxM),
                .OriginYM = coarse_patch.OriginYM + (y0 * coarse_patch.DxM),
                .FineDxM = coarse_patch.DxM * invZoom,
                .CoarsestBendM = k_LongestBendCells * coarse_patch.DxM,
                .FinestBendM = k_BendCells * coarse_patch.DxM * invZoom,
                .BendStrength = level_bend,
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
        fine.StrataModels = coarse_patch.StrataModels;
        fine.Eruptions = coarse_patch.Eruptions;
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

        std::vector<float> lavaLeft(coarse_start.Lava.size());
        std::vector<float> lavaWorn(coarse_start.Lava.size());

        for (size_t i = 0u; i < lavaLeft.size(); ++i)
        {
            lavaLeft[i] = coarse_start.Lava[i].LeftM;
            lavaWorn[i] = coarse_start.Lava[i].WornM;
        }

        std::vector<float> lavaLeftFine;
        std::vector<float> lavaWornFine;

        const bool upOk =
            upsample(lavaLeft, 0.0f, true, false, lavaLeftFine) &&
            upsample(lavaWorn, 0.0f, true, false, lavaWornFine) &&
            upsample(coarseSdf, 0.0f, false, false, sdfFine) &&
            upsample(coarse_start.BedrockH, 0.0f, false, true, bedFine) &&
            upsample(coarse_start.SedimentH, 0.0f, true, false, sedFine) &&
            upsample(coarse_start.WearH, 0.0f, true, false, fine.InitialWear) &&
            upsample(coarse_start.RockRise, 0.0f, false, false, fine.InitialRise) &&
            upsample(coarse_patch.CoverM, 0.0f, true, false, fine.CoverM) &&
            upsample(coarse_patch.BandNoise, 0.0f, false, true, fine.BandNoise) &&
            upsample(coarse_patch.FaultM, 0.0f, true, true, fine.FaultM) &&
            upsample(coarse_patch.LayerLiftM, 0.0f, false, true, fine.LayerLiftM) &&
            upsample(coarse_start.IceH, 0.0f, true, false, fine.InitialIce) &&
            upsample(coarse_patch.UpliftRate, 0.0f, false, false, fine.UpliftRate) &&
            upsample(coarse_patch.SedSupply, 0.0f, true, false, fine.SedSupply) &&
            upsample(coarse_patch.KMult, 0.05f, true, false, fine.KMult) &&
            upsample(coarse_start.PrecipEff.empty() ? coarse_patch.Precip : coarse_start.PrecipEff, 0.0f, true, false, fine.Precip) &&
            upsample(coarse_patch.FoldStrikeEast, 0.0f, false, false, strikeEFine) &&
            upsample(coarse_patch.FoldStrikeNorth, 0.0f, false, false, strikeNFine) &&
            upsample(coarse_patch.BandStrength, 0.0f, true, false, fine.BandStrength) &&
            upsample(coarse_patch.FoldWavelengthKm, 1.0f, true, false, fine.FoldWavelengthKm);

        if (!upOk)
        {
            return false;
        }

        BentPlaces places{};

        if (level_bend > 0.0)
        {
            const BentPlaces own = OwnPlaces(cw, ch);

            if (!upsample(own.Column, 0.0f, false, true, places.Column) || !upsample(own.Row, 0.0f, false, true, places.Row))
            {
                return false;
            }
        }

        fine.StrataIndex = RefineStrataIndex(coarse_patch, fine, places);
        const std::vector<float> lavaKind = RefineLavaKind(coarse_patch, coarse_start.Lava, fine, places);
        fine.InitialLava.resize(fineCount);

        for (size_t i = 0u; i < fineCount; ++i)
        {
            fine.InitialLava[i] = LavaCell
            {
                .LeftM = (lavaKind[i] > 0.5f) ? lavaLeftFine[i] : 0.0f,
                .WearMarkM = fine.InitialWear[i],
                .WornM = lavaWornFine[i],
                .Kind = lavaKind[i],
            };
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
                // y points south
                const double acrossM = (xM * static_cast<double>(sN)) + (yM * static_cast<double>(sE));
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
                    fine.InitialIce[idx] = 0.0f;
                    fine.CoarseRefH[idx] = floorM;
                    fine.SeafloorH[idx] = floorM;
                }
                else
                {
                    fine.OceanBase[idx] = k_LandSentinel;
                    // Keep the ground above the sea, not the bedrock: under a deep basin fill the bedrock top is
                    // kilometres below it, and a floor on the bedrock lifted the whole ground by that depth.
                    fine.StartH[idx] = std::max(bedFine[idx], k_MinLandGroundM - sedFine[idx]);
                    fine.InitialSediment[idx] = sedFine[idx];
                    fine.CoarseRefH[idx] = fine.StartH[idx] + fine.InitialSediment[idx];
                    fine.SeafloorH[idx] = 0.0f;
                }
            }
        }

        out_fine = std::move(fine);
        return true;
    }

    bool ConnectToParent(const PatchData& parent, const LevelOutputs& parent_state, const ParentLink& link, PatchData& io_node)
    {
        NodePlace place{};

        if (!FindNodePlace(parent, io_node, place))
        {
            return false;
        }

        io_node.ParentDxM = parent.DxM;

        if (link.AnchorBlock > 0)
        {
            BuildAnchorTarget(parent, parent_state, place, link.AnchorBlock, link.SpanYr, io_node);
        }

        BuildEdgeInflow(parent, parent_state, link.SpanYr, io_node);
        BuildParentLakes(parent, parent_state, place, link.SpanYr, io_node);
        ResampleFrames(parent, parent_state, parent_state.RainFrames, link.SpanYr, io_node, io_node.RainFrameYr, io_node.RainFrames);
        ResampleFrames(parent, parent_state, parent_state.ReboundFrames, link.SpanYr, io_node, io_node.ReboundFrameYr, io_node.ReboundFrames);
        ResampleFrames(parent, parent_state, parent_state.RemovedFrames, link.SpanYr, io_node, io_node.ReboundFrameYr, io_node.RemovedFrames);

        if (!io_node.RainFrames.empty())
        {
            io_node.Precip = io_node.RainFrames.front();
        }

        if (link.EdgeFollow)
        {
            BuildEdgeHistory(parent, parent_state, link.SpanYr, io_node);
        }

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

    using namespace planet::erosion;

    BentPlaces OwnPlaces(int32_t width, int32_t height)
    {
        const size_t rowCells = static_cast<size_t>(width);
        const size_t cellCount = rowCells * static_cast<size_t>(height);
        BentPlaces places{ .Column = std::vector<float>(cellCount), .Row = std::vector<float>(cellCount) };
        const std::span<float> columns{ places.Column };
        const std::span<float> rows{ places.Row };
        std::iota(columns.begin(), columns.begin() + width, 0.0f);

        for (int32_t y = 0; y < height; ++y)
        {
            const size_t first = static_cast<size_t>(y) * rowCells;
            std::ranges::fill(rows.subspan(first, rowCells), static_cast<float>(y));

            if (y > 0)
            {
                std::ranges::copy(columns.first(rowCells), columns.subspan(first, rowCells).begin());
            }
        }

        return places;
    }

    std::array<double, 2> GroundShiftM(const planet::erosion::PatchData& coarse_patch,
                                       const planet::erosion::PatchData& fine,
                                       const BentPlaces& places,
                                       int32_t x,
                                       int32_t y)
    {
        if (places.Column.empty())
        {
            return { 0.0, 0.0 };
        }

        const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(fine.Width)) + static_cast<size_t>(x);
        const double belowX = fine.OriginXM + ((static_cast<double>(x) + 0.5) * fine.DxM);
        const double belowY = fine.OriginYM + ((static_cast<double>(y) + 0.5) * fine.DxM);
        const double groundX = coarse_patch.OriginXM + ((static_cast<double>(places.Column[idx]) + 0.5) * coarse_patch.DxM);
        const double groundY = coarse_patch.OriginYM + ((static_cast<double>(places.Row[idx]) + 0.5) * coarse_patch.DxM);
        return { groundX - belowX, groundY - belowY };
    }

    // SIMD exception (b): the bend noise and the lookups below have no wide form in geo:: yet.
    std::vector<uint32_t> RefineStrataIndex(const planet::erosion::PatchData& coarse_patch,
                                            const planet::erosion::PatchData& fine,
                                            const BentPlaces& places)
    {
        std::vector<uint32_t> index(static_cast<size_t>(fine.Width) * static_cast<size_t>(fine.Height));

        for (int32_t y = 0; y < fine.Height; ++y)
        {
            for (int32_t x = 0; x < fine.Width; ++x)
            {
                const std::array<double, 2> shift = GroundShiftM(coarse_patch, fine, places, x, y);
                const std::array<double, 2> place{ fine.OriginXM + (static_cast<double>(x) * fine.DxM) + shift[0], fine.OriginYM + (static_cast<double>(y) * fine.DxM) + shift[1] };
                const std::array<double, 2> bent = geo::BendStrataEdge(place, k_BendCells * coarse_patch.DxM, k_BendCells * fine.DxM);
                const int32_t cx = std::clamp(static_cast<int32_t>(std::lround((bent[0] - coarse_patch.OriginXM) / coarse_patch.DxM)), 0, coarse_patch.Width - 1);
                const int32_t cy = std::clamp(static_cast<int32_t>(std::lround((bent[1] - coarse_patch.OriginYM) / coarse_patch.DxM)), 0, coarse_patch.Height - 1);
                index[(static_cast<size_t>(y) * static_cast<size_t>(fine.Width)) + static_cast<size_t>(x)] =
                    coarse_patch.StrataIndex[(static_cast<size_t>(cy) * static_cast<size_t>(coarse_patch.Width)) + static_cast<size_t>(cx)];
            }
        }

        return index;
    }

    std::vector<float> RefineLavaKind(const planet::erosion::PatchData& coarse_patch,
                                      std::span<const planet::erosion::LavaCell> lava,
                                      const planet::erosion::PatchData& fine,
                                      const BentPlaces& places)
    {
        std::vector<float> kinds(static_cast<size_t>(fine.Width) * static_cast<size_t>(fine.Height), 0.0f);

        for (int32_t y = 0; y < fine.Height; ++y)
        {
            for (int32_t x = 0; x < fine.Width; ++x)
            {
                const std::array<double, 2> shift = GroundShiftM(coarse_patch, fine, places, x, y);
                const double column = (fine.OriginXM + (static_cast<double>(x) * fine.DxM) + shift[0] - coarse_patch.OriginXM) / coarse_patch.DxM;
                const double row = (fine.OriginYM + (static_cast<double>(y) * fine.DxM) + shift[1] - coarse_patch.OriginYM) / coarse_patch.DxM;
                const int32_t nearX = static_cast<int32_t>(std::lround(column));
                const int32_t nearY = static_cast<int32_t>(std::lround(row));
                double nearest = std::numeric_limits<double>::infinity();
                float kind = 0.0f;

                for (int32_t cy = std::max(nearY - 1, 0); cy <= std::min(nearY + 1, coarse_patch.Height - 1); ++cy)
                {
                    for (int32_t cx = std::max(nearX - 1, 0); cx <= std::min(nearX + 1, coarse_patch.Width - 1); ++cx)
                    {
                        const planet::erosion::LavaCell& cell = lava[(static_cast<size_t>(cy) * static_cast<size_t>(coarse_patch.Width)) + static_cast<size_t>(cx)];
                        const double distance = std::hypot(static_cast<double>(cx) - column, static_cast<double>(cy) - row);

                        if (cell.LeftM > 0.0f && distance < nearest)
                        {
                            nearest = distance;
                            kind = cell.Kind;
                        }
                    }
                }

                kinds[(static_cast<size_t>(y) * static_cast<size_t>(fine.Width)) + static_cast<size_t>(x)] = kind;
            }
        }

        return kinds;
    }

    bool FindNodePlace(const PatchData& parent, const PatchData& node, NodePlace& out_place)
    {
        const double zoom = parent.DxM / node.DxM;
        const double x0 = (node.OriginXM - parent.OriginXM) / parent.DxM;
        const double y0 = (node.OriginYM - parent.OriginYM) / parent.DxM;
        out_place = NodePlace
        {
            .X0 = static_cast<int32_t>(std::lround(x0)),
            .Y0 = static_cast<int32_t>(std::lround(y0)),
            .Zoom = static_cast<int32_t>(std::lround(zoom)),
        };

        // One cell of the parent stays on each side, because the water comes in from there.
        const bool fits =
            (std::abs(zoom - std::round(zoom)) < 1.0e-3) && (zoom > 1.5) && (x0 >= 1.0) && (y0 >= 1.0) &&
            (x0 + (static_cast<double>(node.Width) / zoom) <= static_cast<double>(parent.Width - 1)) &&
            (y0 + (static_cast<double>(node.Height) / zoom) <= static_cast<double>(parent.Height - 1));

        if (!fits)
        {
            std::cerr << std::format("PlanetErosionPatch: a patch of {}x{} cells of {:.1f} m at ({:.0f}, {:.0f}) m does not lie inside its parent "
                                     "of {}x{} cells of {:.1f} m at ({:.0f}, {:.0f}) m (origin_x_m, origin_y_m in patch_meta.json)\n",
                                     node.Width, node.Height, node.DxM, node.OriginXM, node.OriginYM,
                                     parent.Width, parent.Height, parent.DxM, parent.OriginXM, parent.OriginYM);
        }

        return fits;
    }

    void BuildAnchorTarget(const PatchData& coarse_patch,
                           const LevelOutputs& coarse_final,
                           const NodePlace& place,
                           int32_t block_coarse,
                           double fine_span_yr,
                           PatchData& fine)
    {
        const size_t fineCount = static_cast<size_t>(fine.Width) * static_cast<size_t>(fine.Height);
        const std::vector<double>& coarseYr = coarse_final.GroundFrameYr;
        const double startYr = coarse_final.NextStartYr;
        const double replayYr = coarseYr.empty() ? 1.0 : std::max(coarseYr.back() - startYr, 1.0);
        fine.AnchorBlockCells = block_coarse * place.Zoom;
        fine.AnchorFrameYr.clear();
        fine.AnchorFrameH.clear();

        for (size_t frame = 0u; frame < coarseYr.size(); ++frame)
        {
            const std::vector<float>& ground = coarse_final.GroundFrames[frame];
            std::vector<float> onFine(fineCount, 0.0f);

            for (int32_t fy = 0; fy < fine.Height; ++fy)
            {
                const int32_t cy = std::clamp(place.Y0 + (fy / place.Zoom), 0, coarse_patch.Height - 1);

                for (int32_t fx = 0; fx < fine.Width; ++fx)
                {
                    const int32_t cx = std::clamp(place.X0 + (fx / place.Zoom), 0, coarse_patch.Width - 1);
                    const size_t c = (static_cast<size_t>(cy) * static_cast<size_t>(coarse_patch.Width)) + static_cast<size_t>(cx);
                    const size_t i = (static_cast<size_t>(fy) * static_cast<size_t>(fine.Width)) + static_cast<size_t>(fx);
                    onFine[i] = ground[c];
                }
            }

            fine.AnchorFrameYr.push_back((coarseYr[frame] - startYr) * (fine_span_yr / replayYr));
            fine.AnchorFrameH.push_back(std::move(onFine));
        }
    }

    void BuildEdgeHistory(const PatchData& coarse_patch,
                          const LevelOutputs& coarse_final,
                          double fine_span_yr,
                          PatchData& fine)
    {
        const std::vector<double>& coarseYr = coarse_final.GroundFrameYr;
        fine.EdgeCells.clear();
        fine.EdgeFrameYr.clear();
        fine.EdgeFrameH.clear();

        if (coarseYr.empty())
        {
            return;
        }

        for (int32_t y = 0; y < fine.Height; ++y)
        {
            for (int32_t x = 0; x < fine.Width; ++x)
            {
                if ((x == 0) || (y == 0) || (x + 1 == fine.Width) || (y + 1 == fine.Height))
                {
                    fine.EdgeCells.push_back((y * fine.Width) + x);
                }
            }
        }

        // Bilinear value of a coarse field at the centre of a fine cell.
        const auto coarseAt = [&](const std::vector<float>& field, int32_t cell) -> double
        {
            const double x = static_cast<double>(cell % fine.Width) + 0.5;
            const double y = static_cast<double>(cell / fine.Width) + 0.5;
            return SampleCoarse(coarse_patch, field, FindCoarsePlace(coarse_patch, fine, x, y));
        };

        // Both levels end at the same time. The replay is a whole number of coarse steps, so its length differs a little
        // from the fine level's.
        const double startYr = coarse_final.NextStartYr;
        const double replayYr = std::max(coarseYr.back() - startYr, 1.0);

        for (size_t frame = 0u; frame < coarseYr.size(); ++frame)
        {
            const std::vector<float>& ground = coarse_final.GroundFrames[frame];
            const double part = (coarseYr[frame] - startYr) / replayYr;
            fine.EdgeFrameYr.push_back(part * fine_span_yr);

            for (const int32_t cell : fine.EdgeCells)
            {
                // The start height differs a little from the coarse ground (another interpolation, the floor). That
                // difference fades out, so the border ends on the coarse ground. It stays above the sea: the ocean
                // update floods a border cell below it, and lets the sea into a dry inland basin.
                const size_t i = static_cast<size_t>(cell);
                const double start = static_cast<double>(fine.StartH[i]) + static_cast<double>(fine.InitialSediment[i]);
                const double offset = start - coarseAt(coarse_final.GroundFrames.front(), cell);
                const float h = static_cast<float>(coarseAt(ground, cell) + (offset * (1.0 - part)));
                fine.EdgeFrameH.push_back(std::max(h, k_MinLandGroundM));
            }
        }
    }

    void ResampleFrames(const PatchData& coarse_patch,
                        const LevelOutputs& coarse_final,
                        const std::vector<std::vector<float>>& coarse_frames,
                        double fine_span_yr,
                        const PatchData& fine,
                        std::vector<double>& out_yr,
                        std::vector<std::vector<float>>& out_frames)
    {
        const std::vector<double>& coarseYr = coarse_final.GroundFrameYr;
        out_yr.clear();
        out_frames.clear();

        if (coarseYr.empty() || coarse_frames.size() != coarseYr.size())
        {
            return;
        }

        // The same bilinear weights serve every frame: one column table and one row table.
        struct Lerp
        {
            int32_t First;
            float T;
        };

        const auto lerpTable = [&fine, &coarse_patch](int32_t count, int32_t coarse_count, double origin) -> std::vector<Lerp>
        {
            const double cellRatio = fine.DxM / coarse_patch.DxM;
            std::vector<Lerp> table(static_cast<size_t>(count));

            for (int32_t i = 0; i < count; ++i)
            {
                const double s = std::clamp(origin + ((static_cast<double>(i) + 0.5) * cellRatio) - 0.5, 0.0, static_cast<double>(coarse_count - 1));
                const int32_t first = std::min(static_cast<int32_t>(s), coarse_count - 2);
                table[static_cast<size_t>(i)] = Lerp{ .First = first, .T = static_cast<float>(s - static_cast<double>(first)) };
            }

            return table;
        };

        const std::vector<Lerp> columns = lerpTable(fine.Width, coarse_patch.Width, (fine.OriginXM - coarse_patch.OriginXM) / coarse_patch.DxM);
        const std::vector<Lerp> rows = lerpTable(fine.Height, coarse_patch.Height, (fine.OriginYM - coarse_patch.OriginYM) / coarse_patch.DxM);
        const double startYr = coarse_final.NextStartYr;
        const double replayYr = std::max(coarseYr.back() - startYr, 1.0);

        for (size_t frame = 0u; frame < coarseYr.size(); ++frame)
        {
            out_yr.push_back((coarseYr[frame] - startYr) / replayYr * fine_span_yr);
            const std::vector<float>& field = coarse_frames[frame];
            std::vector<float>& out = out_frames.emplace_back(static_cast<size_t>(fine.Width) * static_cast<size_t>(fine.Height));

            for (int32_t y = 0; y < fine.Height; ++y)
            {
                const Lerp row = rows[static_cast<size_t>(y)];
                const float* above = field.data() + (static_cast<size_t>(row.First) * static_cast<size_t>(coarse_patch.Width));
                const float* below = above + coarse_patch.Width;
                float* outRow = out.data() + (static_cast<size_t>(y) * static_cast<size_t>(fine.Width));

                for (int32_t x = 0; x < fine.Width; ++x)
                {
                    const Lerp column = columns[static_cast<size_t>(x)];
                    const float top = std::lerp(above[column.First], above[column.First + 1], column.T);
                    const float bottom = std::lerp(below[column.First], below[column.First + 1], column.T);
                    outRow[x] = std::lerp(top, bottom, row.T);
                }
            }
        }
    }

    void BuildEdgeInflow(const PatchData& coarse_patch,
                         const LevelOutputs& coarse_final,
                         double fine_span_yr,
                         PatchData& fine)
    {
        const std::vector<double>& coarseYr = coarse_final.GroundFrameYr;
        const size_t fineCount = static_cast<size_t>(fine.Width) * static_cast<size_t>(fine.Height);
        fine.InflowCells.clear();
        fine.InflowFrameYr.clear();
        fine.InflowFrameM2.clear();
        fine.InflowFrameSedM3Yr.clear();
        fine.OutletCells.clear();
        fine.OutletFrameM2.clear();
        fine.EdgeInflow.assign(fineCount, 0.0f);

        if (coarseYr.empty())
        {
            return;
        }

        const double cellRatio = fine.DxM / coarse_patch.DxM;
        const double x0 = (fine.OriginXM - coarse_patch.OriginXM) / coarse_patch.DxM;
        const double y0 = (fine.OriginYM - coarse_patch.OriginYM) / coarse_patch.DxM;
        const auto coarseIndex = [cellRatio](double origin, int32_t fine_index) -> int32_t
        {
            return static_cast<int32_t>(std::lround(origin + ((static_cast<double>(fine_index) + 0.5) * cellRatio) - 0.5));
        };

        // The coarse cells inside the fine patch.
        const int32_t insideX0 = coarseIndex(x0, 1);
        const int32_t insideX1 = coarseIndex(x0, fine.Width - 2);
        const int32_t insideY0 = coarseIndex(y0, 1);
        const int32_t insideY1 = coarseIndex(y0, fine.Height - 2);
        const auto isInside = [&](int32_t cx, int32_t cy) -> bool
        {
            return (cx >= insideX0) && (cx <= insideX1) && (cy >= insideY0) && (cy <= insideY1);
        };

        // The land cells one in from the border, by the coarse cell that contains them. They share what enters it.
        const int32_t insideWidth = insideX1 - insideX0 + 1;
        const int32_t insideHeight = insideY1 - insideY0 + 1;
        const auto insideIndex = [&](int32_t cx, int32_t cy) -> size_t
        {
            return (static_cast<size_t>(cy - insideY0) * static_cast<size_t>(insideWidth)) + static_cast<size_t>(cx - insideX0);
        };
        std::vector<size_t> cellParent;
        std::vector<size_t> outletParent;
        std::vector<int32_t> sharers(static_cast<size_t>(insideWidth) * static_cast<size_t>(insideHeight), 0);

        for (int32_t y = 0; y < fine.Height; ++y)
        {
            for (int32_t x = 0; x < fine.Width; ++x)
            {
                const int32_t cell = (y * fine.Width) + x;
                const int32_t edgeDistance = std::min({ x, y, fine.Width - 1 - x, fine.Height - 1 - y });

                if ((edgeDistance > 1) || (fine.OceanBase[static_cast<size_t>(cell)] > k_LandSentinel * 0.5f))
                {
                    continue;
                }

                // A border cell belongs to the coarse cell of its neighbour inside.
                const int32_t innerX = std::clamp(x, 1, fine.Width - 2);
                const int32_t innerY = std::clamp(y, 1, fine.Height - 2);
                const size_t parent = insideIndex(coarseIndex(x0, innerX), coarseIndex(y0, innerY));

                if (edgeDistance == 0)
                {
                    fine.OutletCells.push_back(cell);
                    outletParent.push_back(parent);
                }
                else
                {
                    fine.InflowCells.push_back(cell);
                    cellParent.push_back(parent);
                    ++sharers[parent];
                }
            }
        }

        const double startYr = coarse_final.NextStartYr;
        const double replayYr = std::max(coarseYr.back() - startYr, 1.0);
        std::vector<double> waterIn(sharers.size(), 0.0);
        std::vector<double> sedimentIn(sharers.size(), 0.0);
        std::vector<double> waterOut(sharers.size(), 0.0);
        const auto nearbyInflow = [&](size_t parent) -> double
        {
            const int32_t px = static_cast<int32_t>(parent % static_cast<size_t>(insideWidth));
            const int32_t py = static_cast<int32_t>(parent / static_cast<size_t>(insideWidth));
            double most = 0.0;

            for (int32_t y = std::max(py - k_InletReachCells, 0); y <= std::min(py + k_InletReachCells, insideHeight - 1); ++y)
            {
                for (int32_t x = std::max(px - k_InletReachCells, 0); x <= std::min(px + k_InletReachCells, insideWidth - 1); ++x)
                {
                    most = std::max(most, waterIn[(static_cast<size_t>(y) * static_cast<size_t>(insideWidth)) + static_cast<size_t>(x)]);
                }
            }

            return most;
        };

        for (size_t frame = 0u; frame < coarseYr.size(); ++frame)
        {
            const std::vector<float>& water = coarse_final.WaterFrames[frame];
            const std::vector<float>& sedFlux = coarse_final.SedFluxFrames[frame];
            const std::vector<std::array<uint32_t, 2>>& route = coarse_final.RouteFrames[frame];
            std::fill(waterIn.begin(), waterIn.end(), 0.0);
            std::fill(sedimentIn.begin(), sedimentIn.end(), 0.0);
            std::fill(waterOut.begin(), waterOut.end(), 0.0);

            for (int32_t cy = insideY0 - 1; cy <= insideY1 + 1; ++cy)
            {
                for (int32_t cx = insideX0 - 1; cx <= insideX1 + 1; ++cx)
                {
                    const bool inPatch = (cx >= 0) && (cy >= 0) && (cx < coarse_patch.Width) && (cy < coarse_patch.Height);

                    if (!inPatch)
                    {
                        continue;
                    }

                    const bool fromInside = isInside(cx, cy);
                    const size_t from = (static_cast<size_t>(cy) * static_cast<size_t>(coarse_patch.Width)) + static_cast<size_t>(cx);

                    for (size_t dir = 0u; dir < k_FlowDirs.size(); ++dir)
                    {
                        const int32_t toX = cx + k_FlowDirs[dir][0];
                        const int32_t toY = cy + k_FlowDirs[dir][1];

                        if (isInside(toX, toY) == fromInside)
                        {
                            continue;
                        }

                        const uint32_t packedShare = (route[from][dir / 4u] >> ((dir % 4u) * 8u)) & 0xFFu;
                        const double share = static_cast<double>(packedShare) / 255.0;

                        if (fromInside)
                        {
                            waterOut[insideIndex(cx, cy)] += static_cast<double>(water[from]) * share;
                        }
                        else
                        {
                            const size_t to = insideIndex(toX, toY);
                            waterIn[to] += static_cast<double>(water[from]) * share;
                            sedimentIn[to] += static_cast<double>(sedFlux[from]) * share;
                        }
                    }
                }
            }

            fine.InflowFrameYr.push_back((coarseYr[frame] - startYr) * (fine_span_yr / replayYr));

            for (const size_t parent : cellParent)
            {
                const double cells = static_cast<double>(sharers[parent]);
                fine.InflowFrameM2.push_back(static_cast<float>(waterIn[parent] / cells));
                fine.InflowFrameSedM3Yr.push_back(static_cast<float>(sedimentIn[parent] / cells));
            }

            for (const size_t parent : outletParent)
            {
                fine.OutletFrameM2.push_back(static_cast<float>(waterOut[parent] - nearbyInflow(parent)));
            }
        }

        for (size_t e = 0u; e < fine.InflowCells.size(); ++e)
        {
            fine.EdgeInflow[static_cast<size_t>(fine.InflowCells[e])] = fine.InflowFrameM2[e];
        }
    }

    CoarsePlace FindCoarsePlace(const PatchData& coarse_patch, const PatchData& fine, double fine_x, double fine_y)
    {
        const double cellRatio = fine.DxM / coarse_patch.DxM;
        const double x0 = (fine.OriginXM - coarse_patch.OriginXM) / coarse_patch.DxM;
        const double y0 = (fine.OriginYM - coarse_patch.OriginYM) / coarse_patch.DxM;
        const double sx = std::clamp(x0 + (fine_x * cellRatio) - 0.5, 0.0, static_cast<double>(coarse_patch.Width - 1));
        const double sy = std::clamp(y0 + (fine_y * cellRatio) - 0.5, 0.0, static_cast<double>(coarse_patch.Height - 1));
        const int32_t cx = std::min(static_cast<int32_t>(sx), coarse_patch.Width - 2);
        const int32_t cy = std::min(static_cast<int32_t>(sy), coarse_patch.Height - 2);
        return CoarsePlace{ .X = cx, .Y = cy, .Tx = sx - static_cast<double>(cx), .Ty = sy - static_cast<double>(cy) };
    }

    double SampleCoarse(const PatchData& coarse_patch, std::span<const float> field, const CoarsePlace& place)
    {
        const size_t i = (static_cast<size_t>(place.Y) * static_cast<size_t>(coarse_patch.Width)) + static_cast<size_t>(place.X);
        const size_t below = i + static_cast<size_t>(coarse_patch.Width);
        const double top = (static_cast<double>(field[i]) * (1.0 - place.Tx)) + (static_cast<double>(field[i + 1u]) * place.Tx);
        const double bottom = (static_cast<double>(field[below]) * (1.0 - place.Tx)) + (static_cast<double>(field[below + 1u]) * place.Tx);
        return (top * (1.0 - place.Ty)) + (bottom * place.Ty);
    }

    float LakeLevelNear(const PatchData& coarse_patch, std::span<const float> lake_levels, const CoarsePlace& place)
    {
        const size_t i = (static_cast<size_t>(place.Y) * static_cast<size_t>(coarse_patch.Width)) + static_cast<size_t>(place.X);
        const size_t below = i + static_cast<size_t>(coarse_patch.Width);
        return std::max({ lake_levels[i], lake_levels[i + 1u], lake_levels[below], lake_levels[below + 1u] });
    }

    void BuildParentLakes(const PatchData& coarse_patch,
                          const LevelOutputs& coarse_final,
                          const NodePlace& place,
                          double fine_span_yr,
                          PatchData& fine)
    {
        const std::vector<double>& coarseYr = coarse_final.GroundFrameYr;
        InheritedLakes& lakes = fine.ParentLakes;
        lakes = InheritedLakes
        {
            .BlockCells = place.Zoom,
            .BlocksX = (fine.Width + place.Zoom - 1) / place.Zoom,
            .BlocksY = (fine.Height + place.Zoom - 1) / place.Zoom,
            .FrameYr = {},
            .BedrockM = {},
            .Hold = {},
        };
        fine.OutletFrameLakeM.clear();

        if (coarseYr.empty() || coarse_final.LakeFrames.size() != coarseYr.size())
        {
            return;
        }

        const double startYr = coarse_final.NextStartYr;
        const double replayYr = std::max(coarseYr.back() - startYr, 1.0);
        const size_t blockCount = static_cast<size_t>(lakes.BlocksX) * static_cast<size_t>(lakes.BlocksY);
        bool touches = false;
        // A block is held when its cell of the coarse level or a neighbour of that cell has a lake: the lake and its rim.
        const auto besideLake = [&](const std::vector<float>& levels, int32_t bx, int32_t by) -> bool
        {
            const int32_t cx = place.X0 + bx;
            const int32_t cy = place.Y0 + by;

            for (int32_t y = std::max(cy - 1, 0); y <= std::min(cy + 1, coarse_patch.Height - 1); ++y)
            {
                for (int32_t x = std::max(cx - 1, 0); x <= std::min(cx + 1, coarse_patch.Width - 1); ++x)
                {
                    if (levels[(static_cast<size_t>(y) * static_cast<size_t>(coarse_patch.Width)) + static_cast<size_t>(x)] != k_NoLakeM)
                    {
                        return true;
                    }
                }
            }

            return false;
        };

        for (size_t frame = 0u; frame < coarseYr.size(); ++frame)
        {
            const std::vector<float>& levels = coarse_final.LakeFrames[frame];
            std::vector<float>& bedrock = lakes.BedrockM.emplace_back(blockCount, 0.0f);
            std::vector<uint8_t>& hold = lakes.Hold.emplace_back(blockCount, uint8_t{ 0u });
            lakes.FrameYr.push_back((coarseYr[frame] - startYr) * (fine_span_yr / replayYr));

            for (int32_t by = 0; by < lakes.BlocksY; ++by)
            {
                for (int32_t bx = 0; bx < lakes.BlocksX; ++bx)
                {
                    const size_t block = (static_cast<size_t>(by) * static_cast<size_t>(lakes.BlocksX)) + static_cast<size_t>(bx);
                    const double centreX = (static_cast<double>(bx) + 0.5) * static_cast<double>(place.Zoom);
                    const double centreY = (static_cast<double>(by) + 0.5) * static_cast<double>(place.Zoom);
                    bedrock[block] = static_cast<float>(SampleCoarse(coarse_patch, coarse_final.BedrockFrames[frame], FindCoarsePlace(coarse_patch, fine, centreX, centreY)));
                    hold[block] = besideLake(levels, bx, by) ? 1u : 0u;
                    touches = touches || (hold[block] != 0u);
                }
            }

            for (const int32_t cell : fine.OutletCells)
            {
                const double x = static_cast<double>(cell % fine.Width) + 0.5;
                const double y = static_cast<double>(cell / fine.Width) + 0.5;
                fine.OutletFrameLakeM.push_back(LakeLevelNear(coarse_patch, levels, FindCoarsePlace(coarse_patch, fine, x, y)));
            }
        }

        if (!touches)
        {
            lakes.FrameYr.clear();
            lakes.BedrockM.clear();
            lakes.Hold.clear();
        }
    }
}
