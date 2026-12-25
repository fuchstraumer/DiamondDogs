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
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <limits>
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
    // Where the ground of the fine cells (x, y) to (x + 3, y) comes from (m), x first: the place of each
    // cell, moved as far as the bend moved the ground below it.
    [[nodiscard]] std::array<math::DoubleVector, 2> GroundPlaceM(
        const planet::erosion::PatchData& coarse_patch,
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

    // Fills fine.AnchorFrameH with the coarse level's ground through the fine level's time, less link.AnchorRock of its silt
    // (constant over each coarse cell, the same cell map that drift.py uses), fine.AnchorEndGroundH with the ground at the end,
    // and sets fine.AnchorBlockCells to link.AnchorBlock x zoom.
    void BuildAnchorTarget(const planet::erosion::PatchData& coarse_patch,
                           const planet::erosion::LevelOutputs& coarse_final,
                           const NodePlace& place,
                           const planet::erosion::ParentLink& link,
                           planet::erosion::PatchData& fine);

    // Returns the share of a cell's flow that goes one way, from its packed weights (Common.slang, UnpackMfdByte).
    [[nodiscard]] double RouteShare(const std::array<uint32_t, 2>& route, int32_t direction) noexcept;

    // Returns the ground without rock_share of the silt on it.
    [[nodiscard]] std::vector<float> WithoutSilt(std::span<const float> ground, std::span<const float> bedrock, double rock_share);

    // Returns a coarse field on the fine cells, constant over each coarse cell. columns = the coarse column of each fine column,
    // a whole number of groups of 8.
    [[nodiscard]] std::vector<float> OnFineCells(std::span<const float> coarse,
                                                 const planet::erosion::PatchData& coarse_patch,
                                                 const NodePlace& place,
                                                 std::span<const int32_t> columns,
                                                 const planet::erosion::PatchData& fine);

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

    // Four places in the coarse level's grid, in cells between cell centres: the index of the cell, and the
    // part of a cell from it to the east and to the south.
    struct CoarsePlaces
    {
        math::Int4 Cell;
        math::Double4 Tx;
        math::Double4 Ty;
    };

    // The places of four points, in cells of the fine level from its corner.
    [[nodiscard]] CoarsePlaces FindCoarsePlaces(const planet::erosion::PatchData& coarse_patch,
                                                const planet::erosion::PatchData& fine,
                                                math::DoubleVector fine_x,
                                                math::DoubleVector fine_y);
    // The places of the centres of fine cells, four in each entry. The count of cells is a multiple of four.
    [[nodiscard]] std::vector<CoarsePlaces> FindCellPlaces(const planet::erosion::PatchData& coarse_patch,
                                                           const planet::erosion::PatchData& fine,
                                                           std::span<const int32_t> cells);
    // Bilinear values of a coarse field.
    [[nodiscard]] math::DoubleVector SampleCoarse(int32_t coarse_width,
                                                  std::span<const float> field,
                                                  const CoarsePlaces& places);
    // The highest lake level among the four coarse cells around each place. The caller compares it with the
    // ground, so the shore follows the fine ground.
    [[nodiscard]] math::DoubleVector LakeLevelNear(int32_t coarse_width,
                                                   std::span<const float> lake_levels,
                                                   const CoarsePlaces& places);
    // Repeats the last value up to a multiple of four.
    [[nodiscard]] std::vector<int32_t> PadToFour(std::vector<int32_t> values);

    // For each fine column or row: the lower coarse cell, and the weight of the upper one. The last entry
    // repeats up to a multiple of eight.
    struct LerpTable
    {
        std::vector<int32_t> First;
        std::vector<float> T;
    };

    [[nodiscard]] LerpTable MakeLerpTable(int32_t count,
                                          int32_t coarse_count,
                                          double origin,
                                          double cell_ratio);
    // Lerps one row of a coarse field to the fine columns.
    void LerpRow(const float* coarse_row, const LerpTable& columns, std::span<float> out);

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
                            double start_relief_m,
                            bool world_noise)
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
            .WorldNoise = world_noise,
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
            const math::FloatVector8 half = math::FloatVector8::Replicate(0.5f);
            const math::FloatVector8 land = math::FloatVector8::Replicate(k_LandSentinel);
            const math::FloatVector8 sea = math::FloatVector8::Zero();

            // a grid has more than eight cells, so the last group can overlap the one before it
            for (size_t i = 0u; i < coarseMask.size(); i += 8u)
            {
                const size_t first = std::min(i, coarseMask.size() - 8u);
                const math::VectorMask8 isOcean =
                    math::FloatVector8::Load(coarse_start.Ocean.data() + first).CompareGreater(half);
                math::Select(isOcean, land, sea).Store(coarseMask.data() + first);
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

        static_assert(sizeof(LavaCell) == 4u * sizeof(float));
        const size_t wideLavaCount = lavaLeft.size() / 8u * 8u;

        for (size_t i = 0u; i < wideLavaCount; i += 8u)
        {
            const math::FloatVector8x4 cells =
                math::LoadInterleaved4(reinterpret_cast<const float*>(coarse_start.Lava.data() + i));
            cells.First.Store(lavaLeft.data() + i);
            cells.Third.Store(lavaWorn.data() + i);
        }

        for (size_t i = wideLavaCount; i < lavaLeft.size(); ++i)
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
            (coarse_patch.FaultFresh.empty() || upsample(coarse_patch.FaultFresh, 0.0f, true, false, fine.FaultFresh)) &&
            (coarse_patch.WornKm.empty() || upsample(coarse_patch.WornKm, 0.0f, true, false, fine.WornKm)) &&
            (coarse_patch.BottomGrade.empty() || upsample(coarse_patch.BottomGrade, 0.0f, true, false, fine.BottomGrade)) &&
            (coarse_patch.CracksLog10.empty() || upsample(coarse_patch.CracksLog10, 0.0f, false, false, fine.CracksLog10)) &&
            (coarse_patch.CoverFillM.empty() || upsample(coarse_patch.CoverFillM, 0.0f, true, false, fine.CoverFillM)) &&
            (coarse_patch.CoverLavaM.empty() || upsample(coarse_patch.CoverLavaM, 0.0f, true, false, fine.CoverLavaM)) &&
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

        // a fine grid has at least eight cells in a row, so a last group can overlap the one before it
        for (size_t i = 0u; i < fineCount; i += 8u)
        {
            const size_t first = std::min(i, fineCount - 8u);
            const math::FloatVector8 kind = math::FloatVector8::Load(lavaKind.data() + first);
            const math::FloatVector8 left =
                math::Select(kind.CompareGreater(math::FloatVector8::Replicate(0.5f)),
                             math::FloatVector8::Zero(),
                             math::FloatVector8::Load(lavaLeftFine.data() + first));
            math::StoreInterleaved4(reinterpret_cast<float*>(fine.InitialLava.data() + first),
                                    left,
                                    math::FloatVector8::Load(fine.InitialWear.data() + first),
                                    math::FloatVector8::Load(lavaWornFine.data() + first),
                                    kind);
        }

        const double fineScale = std::pow(2.0, level);
        const math::FloatVector8 zero = math::FloatVector8::Zero();
        const math::FloatVector8 one = math::FloatVector8::Replicate(1.0f);
        const math::FloatVector8 minusOne = math::FloatVector8::Replicate(-1.0f);
        const math::FloatVector8 minNorm = math::FloatVector8::Replicate(1.0e-6f);
        const math::FloatVector8 minLand = math::FloatVector8::Replicate(k_MinLandGroundM);
        const math::FloatVector8 landSentinel = math::FloatVector8::Replicate(k_LandSentinel);
        const math::DoubleVector laneColumns{ 0.0, 1.0, 2.0, 3.0 };
        const math::DoubleVector originX = math::DoubleVector::Replicate(fine.OriginXM);
        const math::DoubleVector fineDx = math::DoubleVector::Replicate(fine.DxM);
        const math::DoubleVector metresPerKm = math::DoubleVector::Replicate(1000.0);
        const math::DoubleVector octaveScale = math::DoubleVector::Replicate(fineScale);
        const math::DoubleVector turn = math::DoubleVector::Replicate(2.0 * std::numbers::pi);
        const math::DoubleVector upliftScale = math::DoubleVector::Replicate(fine_u_octave * 1.0e-3);
        const math::Int32x8 laneNumbers{ { 0, 1, 2, 3, 4, 5, 6, 7 } };
        const math::IntVector8 lanes = math::IntVector8::Load(laneNumbers);

        for (int32_t fy = 0; fy < fine_size; ++fy)
        {
            const math::DoubleVector yM =
                math::DoubleVector::Replicate(fine.OriginYM + (static_cast<double>(fy) * fine.DxM));

            // the last group of a row can overlap the one before it
            for (int32_t step = 0; step < fine_size; step += 8)
            {
                const int32_t fx = std::min(step, fine_size - 8);
                const size_t idx = (static_cast<size_t>(fy) * static_cast<size_t>(fine_size)) + static_cast<size_t>(fx);
                math::Float32x8 norms;

                for (size_t lane = 0u; lane < 8u; ++lane)
                {
                    norms[lane] = std::hypot(strikeEFine[idx + lane], strikeNFine[idx + lane]);
                }

                const math::FloatVector8 norm = math::FloatVector8::Load(norms);
                const math::VectorMask8 hasStrike = norm.CompareGreater(minNorm);
                math::Select(hasStrike, one, math::FloatVector8::Load(strikeEFine.data() + idx) / norm)
                    .Store(fine.FoldStrikeEast.data() + idx);
                math::Select(hasStrike, zero, math::FloatVector8::Load(strikeNFine.data() + idx) / norm)
                    .Store(fine.FoldStrikeNorth.data() + idx);
                math::Float32x8 waves;

                for (int32_t half = 0; half < 8; half += 4)
                {
                    const size_t first = idx + static_cast<size_t>(half);
                    const math::DoubleVector column =
                        math::DoubleVector::Replicate(static_cast<double>(fx + half)) + laneColumns;
                    const math::DoubleVector xM = column.MultiplyAdd(fineDx, originX);
                    const math::DoubleVector east =
                        math::DoubleVector::LoadFloat(fine.FoldStrikeEast.data() + first);
                    const math::DoubleVector north =
                        math::DoubleVector::LoadFloat(fine.FoldStrikeNorth.data() + first);
                    // y points south
                    const math::DoubleVector acrossM = xM.MultiplyAdd(north, yM * east);
                    const math::DoubleVector wavelengthKm =
                        math::DoubleVector::LoadFloat(fine.FoldWavelengthKm.data() + first);
                    const math::DoubleVector wavelengthM = wavelengthKm * metresPerKm / octaveScale;
                    math::Double4 phases;
                    (turn * acrossM / wavelengthM).Store(phases);

                    for (size_t lane = 0u; lane < 4u; ++lane)
                    {
                        phases[lane] = std::cos(phases[lane]);
                    }

                    math::DoubleVector::Load(phases).StoreFloat(&waves[static_cast<size_t>(half)]);
                }

                const math::FloatVector8 octaveWave =
                    math::FloatVector8::Load(fine.BandStrength.data() + idx) *
                    math::FloatVector8::Load(waves);
                octaveWave.Store(fine.OctaveWave.data() + idx);

                if (fine_u_octave > 0.0)
                {
                    math::Float32x8 added;

                    for (size_t half = 0u; half < 8u; half += 4u)
                    {
                        (upliftScale * math::DoubleVector::LoadFloat(fine.OctaveWave.data() + idx + half))
                            .StoreFloat(&added[half]);
                    }

                    // a lane that the group before did already must not add again
                    const math::VectorMask8 isNew =
                        lanes.CompareGreater(math::IntVector8::Replicate(step - fx - 1));
                    const math::FloatVector8 uplift = math::FloatVector8::Load(fine.UpliftRate.data() + idx);
                    math::Select(isNew, uplift, uplift + math::FloatVector8::Load(added))
                        .Store(fine.UpliftRate.data() + idx);
                }

                const math::VectorMask8 isOcean =
                    math::FloatVector8::Load(sdfFine.data() + idx).CompareLess(zero);
                const math::FloatVector8 bed = math::FloatVector8::Load(bedFine.data() + idx);
                const math::FloatVector8 sediment = math::FloatVector8::Load(sedFine.data() + idx);
                const math::FloatVector8 floorM = (bed + sediment).Min(minusOne);
                // Keep the ground above the sea, not the bedrock: under a deep basin fill the bedrock top is
                // kilometres below it, and a floor on the bedrock lifted the whole ground by that depth.
                const math::FloatVector8 landM = bed.Max(minLand - sediment);
                math::Select(isOcean, landSentinel, zero).Store(fine.OceanBase.data() + idx);
                math::Select(isOcean, landM, floorM).Store(fine.StartH.data() + idx);
                math::Select(isOcean, sediment, zero).Store(fine.InitialSediment.data() + idx);
                math::Select(isOcean, math::FloatVector8::Load(fine.InitialIce.data() + idx), zero)
                    .Store(fine.InitialIce.data() + idx);
                math::Select(isOcean, landM + sediment, floorM).Store(fine.CoarseRefH.data() + idx);
                math::Select(isOcean, zero, floorM).Store(fine.SeafloorH.data() + idx);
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
            BuildAnchorTarget(parent, parent_state, place, link, io_node);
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

    std::array<math::DoubleVector, 2> GroundPlaceM(const planet::erosion::PatchData& coarse_patch,
                                                   const planet::erosion::PatchData& fine,
                                                   const BentPlaces& places,
                                                   int32_t x,
                                                   int32_t y)
    {
        const math::DoubleVector column =
            math::DoubleVector::Replicate(static_cast<double>(x)) + math::DoubleVector{ 0.0, 1.0, 2.0, 3.0 };
        const math::DoubleVector originX = math::DoubleVector::Replicate(fine.OriginXM);
        const math::DoubleVector fineDx = math::DoubleVector::Replicate(fine.DxM);
        math::DoubleVector shiftX = math::DoubleVector::Zero();
        math::DoubleVector shiftY = math::DoubleVector::Zero();

        if (!places.Column.empty())
        {
            const size_t idx =
                (static_cast<size_t>(y) * static_cast<size_t>(fine.Width)) + static_cast<size_t>(x);
            const math::DoubleVector half = math::DoubleVector::Replicate(0.5);
            const math::DoubleVector coarseDx = math::DoubleVector::Replicate(coarse_patch.DxM);
            const math::DoubleVector belowX = (column + half).MultiplyAdd(fineDx, originX);
            const math::DoubleVector belowY =
                math::DoubleVector::Replicate(fine.OriginYM + ((static_cast<double>(y) + 0.5) * fine.DxM));
            const math::DoubleVector groundX =
                (math::DoubleVector::LoadFloat(places.Column.data() + idx) + half)
                    .MultiplyAdd(coarseDx, math::DoubleVector::Replicate(coarse_patch.OriginXM));
            const math::DoubleVector groundY =
                (math::DoubleVector::LoadFloat(places.Row.data() + idx) + half)
                    .MultiplyAdd(coarseDx, math::DoubleVector::Replicate(coarse_patch.OriginYM));
            shiftX = groundX - belowX;
            shiftY = groundY - belowY;
        }

        const math::DoubleVector rowM =
            math::DoubleVector::Replicate(fine.OriginYM + (static_cast<double>(y) * fine.DxM));
        return { column.MultiplyAdd(fineDx, originX) + shiftX, rowM + shiftY };
    }

    std::vector<uint32_t> RefineStrataIndex(const planet::erosion::PatchData& coarse_patch,
                                            const planet::erosion::PatchData& fine,
                                            const BentPlaces& places)
    {
        std::vector<uint32_t> index(static_cast<size_t>(fine.Width) * static_cast<size_t>(fine.Height));
        const int32_t* coarseIndex = reinterpret_cast<const int32_t*>(coarse_patch.StrataIndex.data());
        const math::DoubleVector coarseX = math::DoubleVector::Replicate(coarse_patch.OriginXM);
        const math::DoubleVector coarseY = math::DoubleVector::Replicate(coarse_patch.OriginYM);
        const math::DoubleVector coarseDx = math::DoubleVector::Replicate(coarse_patch.DxM);
        const math::IntVector4 first = math::IntVector4::Zero();
        const math::IntVector4 lastX = math::IntVector4::Replicate(coarse_patch.Width - 1);
        const math::IntVector4 lastY = math::IntVector4::Replicate(coarse_patch.Height - 1);
        const math::IntVector4 stride = math::IntVector4::Replicate(coarse_patch.Width);

        for (int32_t y = 0; y < fine.Height; ++y)
        {
            // the last group of a row can overlap the one before it
            for (int32_t step = 0; step < fine.Width; step += 4)
            {
                const int32_t x = std::min(step, fine.Width - 4);
                const std::array<math::DoubleVector, 2> bent =
                    geo::BendStrataEdge4(GroundPlaceM(coarse_patch, fine, places, x, y),
                                         k_BendCells * coarse_patch.DxM,
                                         k_BendCells * fine.DxM);
                const math::IntVector4 cx =
                    ((bent[0] - coarseX) / coarseDx).RoundHalfAway().ToInt().Max(first).Min(lastX);
                const math::IntVector4 cy =
                    ((bent[1] - coarseY) / coarseDx).RoundHalfAway().ToInt().Max(first).Min(lastY);
                const size_t idx =
                    (static_cast<size_t>(y) * static_cast<size_t>(fine.Width)) + static_cast<size_t>(x);
                math::IntVector4::Gather(coarseIndex, (cy * stride) + cx)
                    .Store(reinterpret_cast<int32_t*>(index.data() + idx));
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
        // LeftM is the first of the four floats of a cell
        const float* lavaLeft = reinterpret_cast<const float*>(lava.data());
        const math::DoubleVector coarseX = math::DoubleVector::Replicate(coarse_patch.OriginXM);
        const math::DoubleVector coarseY = math::DoubleVector::Replicate(coarse_patch.OriginYM);
        const math::DoubleVector coarseDx = math::DoubleVector::Replicate(coarse_patch.DxM);
        const math::DoubleVector noLava = math::DoubleVector::Zero();
        const math::IntVector4 first = math::IntVector4::Zero();
        const math::IntVector4 beforeFirst = math::IntVector4::Replicate(-1);
        const math::IntVector4 width = math::IntVector4::Replicate(coarse_patch.Width);
        const math::IntVector4 height = math::IntVector4::Replicate(coarse_patch.Height);
        const math::IntVector4 lastX = math::IntVector4::Replicate(coarse_patch.Width - 1);
        const math::IntVector4 lastY = math::IntVector4::Replicate(coarse_patch.Height - 1);

        for (int32_t y = 0; y < fine.Height; ++y)
        {
            // the last group of a row can overlap the one before it
            for (int32_t step = 0; step < fine.Width; step += 4)
            {
                const int32_t x = std::min(step, fine.Width - 4);
                const size_t idx =
                    (static_cast<size_t>(y) * static_cast<size_t>(fine.Width)) + static_cast<size_t>(x);
                const std::array<math::DoubleVector, 2> place =
                    GroundPlaceM(coarse_patch, fine, places, x, y);
                const math::DoubleVector column = (place[0] - coarseX) / coarseDx;
                const math::DoubleVector row = (place[1] - coarseY) / coarseDx;
                const math::IntVector4 nearX = column.RoundHalfAway().ToInt();
                const math::IntVector4 nearY = row.RoundHalfAway().ToInt();
                math::Double4 columns;
                math::Double4 rows;
                column.Store(columns);
                row.Store(rows);
                constexpr double k_Far = std::numeric_limits<double>::infinity();
                math::Double4 nearest{ k_Far, k_Far, k_Far, k_Far };

                for (int32_t dy = -1; dy <= 1; ++dy)
                {
                    const math::IntVector4 cellY = nearY + math::IntVector4::Replicate(dy);
                    const math::VectorMaskD rowInside =
                        cellY.CompareGreater(beforeFirst) & cellY.CompareLess(height);
                    const math::IntVector4 rowStart = cellY.Max(first).Min(lastY) * width;

                    for (int32_t dx = -1; dx <= 1; ++dx)
                    {
                        const math::IntVector4 cellX = nearX + math::IntVector4::Replicate(dx);
                        const math::VectorMaskD inside =
                            rowInside & cellX.CompareGreater(beforeFirst) & cellX.CompareLess(width);
                        const math::IntVector4 cell = rowStart + cellX.Max(first).Min(lastX);
                        const math::DoubleVector leftM =
                            math::DoubleVector::GatherFloat(lavaLeft, cell.ShiftLeft(2));
                        uint32_t bits = (inside & leftM.CompareGreater(noLava)).LaneBits();

                        // most ground has no lava, so most groups need no distance
                        if (bits == 0u)
                        {
                            continue;
                        }

                        math::Int4 cellsX;
                        math::Int4 cellsY;
                        cellX.Store(cellsX);
                        cellY.Store(cellsY);

                        for (; bits != 0u; bits &= bits - 1u)
                        {
                            const size_t lane = static_cast<size_t>(std::countr_zero(bits));
                            const double distance =
                                std::hypot(static_cast<double>(cellsX[lane]) - columns[lane],
                                           static_cast<double>(cellsY[lane]) - rows[lane]);

                            if (distance < nearest[lane])
                            {
                                const size_t at = (static_cast<size_t>(cellsY[lane]) *
                                                   static_cast<size_t>(coarse_patch.Width)) +
                                                  static_cast<size_t>(cellsX[lane]);
                                nearest[lane] = distance;
                                kinds[idx + lane] = lava[at].Kind;
                            }
                        }
                    }
                }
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
                           const ParentLink& link,
                           PatchData& fine)
    {
        const std::vector<double>& coarseYr = coarse_final.GroundFrameYr;
        const double startYr = coarse_final.NextStartYr;
        const double replayYr = coarseYr.empty() ? 1.0 : std::max(coarseYr.back() - startYr, 1.0);
        fine.AnchorBlockCells = link.AnchorBlock * place.Zoom;
        fine.AnchorFrameYr.clear();
        fine.AnchorFrameH.clear();
        fine.AnchorEndGroundH.clear();

        // Every frame reads the same coarse column for each fine column. The last column fills the last
        // group.
        std::vector<int32_t> columns((static_cast<size_t>(fine.Width) + 7u) / 8u * 8u);

        for (size_t i = 0u; i < columns.size(); ++i)
        {
            const int32_t fx = std::min(static_cast<int32_t>(i), fine.Width - 1);
            columns[i] = std::clamp(place.X0 + (fx / place.Zoom), 0, coarse_patch.Width - 1);
        }

        const bool leavesSilt = link.AnchorRock > 0.0;

        for (size_t frame = 0u; frame < coarseYr.size(); ++frame)
        {
            const std::vector<float>& ground = coarse_final.GroundFrames[frame];
            const std::vector<float> followed =
                leavesSilt ? WithoutSilt(ground, coarse_final.BedrockFrames[frame], link.AnchorRock) : std::vector<float>{};
            const std::span<const float> target = leavesSilt ? std::span<const float>{ followed } : std::span<const float>{ ground };
            fine.AnchorFrameYr.push_back((coarseYr[frame] - startYr) * (link.SpanYr / replayYr));
            fine.AnchorFrameH.push_back(OnFineCells(target, coarse_patch, place, columns, fine));
        }

        if (!coarseYr.empty())
        {
            fine.AnchorEndGroundH = OnFineCells(coarse_final.GroundFrames.back(), coarse_patch, place, columns, fine);
        }
    }

    double RouteShare(const std::array<uint32_t, 2>& route, int32_t direction) noexcept
    {
        const uint32_t packedShare = (route[static_cast<size_t>(direction / 4)] >> ((direction % 4) * 8)) & 0xFFu;
        return static_cast<double>(packedShare) / 255.0;
    }

    std::vector<float> WithoutSilt(std::span<const float> ground, std::span<const float> bedrock, double rock_share)
    {
        const math::FloatVector8 share = math::FloatVector8::Replicate(static_cast<float>(rock_share));
        std::vector<float> out(ground.size());

        for (size_t i = 0u; i < out.size(); i += 8u)
        {
            const size_t first = std::min(i, out.size() - 8u);
            const math::FloatVector8 top = math::FloatVector8::Load(ground.data() + first);
            const math::FloatVector8 silt = top - math::FloatVector8::Load(bedrock.data() + first);
            (top - (silt * share)).Store(out.data() + first);
        }

        return out;
    }

    std::vector<float> OnFineCells(std::span<const float> coarse,
                                   const PatchData& coarse_patch,
                                   const NodePlace& place,
                                   std::span<const int32_t> columns,
                                   const PatchData& fine)
    {
        std::vector<float> row(columns.size());
        std::vector<float> onFine;
        onFine.reserve(static_cast<size_t>(fine.Width) * static_cast<size_t>(fine.Height));
        int32_t gatheredRow = -1;

        for (int32_t fy = 0; fy < fine.Height; ++fy)
        {
            const int32_t cy = std::clamp(place.Y0 + (fy / place.Zoom), 0, coarse_patch.Height - 1);

            // the fine rows of one coarse cell are equal
            if (cy != gatheredRow)
            {
                const float* coarseRow = coarse.data() + (static_cast<size_t>(cy) * static_cast<size_t>(coarse_patch.Width));

                for (size_t fx = 0u; fx < columns.size(); fx += 8u)
                {
                    math::FloatVector8::Gather(coarseRow, math::IntVector8::Load(columns.data() + fx))
                        .Store(row.data() + fx);
                }

                gatheredRow = cy;
            }

            onFine.insert(onFine.end(), row.begin(), row.begin() + fine.Width);
        }

        return onFine;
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
            const int32_t rowStart = y * fine.Width;

            if ((y == 0) || (y + 1 == fine.Height))
            {
                for (int32_t x = 0; x < fine.Width; ++x)
                {
                    fine.EdgeCells.push_back(rowStart + x);
                }
            }
            else
            {
                fine.EdgeCells.push_back(rowStart);
                fine.EdgeCells.push_back(rowStart + fine.Width - 1);
            }
        }

        // Both levels end at the same time. The replay is a whole number of coarse steps, so its length differs a little
        // from the fine level's.
        const double startYr = coarse_final.NextStartYr;
        const double replayYr = std::max(coarseYr.back() - startYr, 1.0);
        const std::vector<int32_t> cells = PadToFour(fine.EdgeCells);
        const std::vector<CoarsePlaces> places = FindCellPlaces(coarse_patch, fine, cells);
        // The start height differs a little from the coarse ground (another interpolation, the floor). That
        // difference fades out, so the border ends on the coarse ground.
        std::vector<math::Double4> offsets(places.size());

        for (size_t group = 0u; group < places.size(); ++group)
        {
            const math::IntVector4 cell = math::IntVector4::Load(cells.data() + (group * 4u));
            const math::DoubleVector start =
                math::DoubleVector::GatherFloat(fine.StartH.data(), cell) +
                math::DoubleVector::GatherFloat(fine.InitialSediment.data(), cell);
            (start - SampleCoarse(coarse_patch.Width, coarse_final.GroundFrames.front(), places[group]))
                .Store(offsets[group]);
        }

        // The border stays above the sea: the ocean update floods a border cell below it, and lets the sea
        // into a dry inland basin.
        const math::DoubleVector minLand = math::DoubleVector::Replicate(k_MinLandGroundM);
        std::vector<float> heights(cells.size());
        fine.EdgeFrameH.reserve(coarseYr.size() * fine.EdgeCells.size());

        for (size_t frame = 0u; frame < coarseYr.size(); ++frame)
        {
            const std::vector<float>& ground = coarse_final.GroundFrames[frame];
            const double part = (coarseYr[frame] - startYr) / replayYr;
            const math::DoubleVector remaining = math::DoubleVector::Replicate(1.0 - part);
            fine.EdgeFrameYr.push_back(part * fine_span_yr);

            for (size_t group = 0u; group < places.size(); ++group)
            {
                const math::DoubleVector offset = math::DoubleVector::Load(offsets[group]);
                const math::DoubleVector h =
                    offset.MultiplyAdd(remaining, SampleCoarse(coarse_patch.Width, ground, places[group]));
                minLand.Max(h).StoreFloat(heights.data() + (group * 4u));
            }

            fine.EdgeFrameH.insert(fine.EdgeFrameH.end(),
                                   heights.begin(),
                                   heights.begin() + std::ssize(fine.EdgeCells));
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
        const double cellRatio = fine.DxM / coarse_patch.DxM;
        const LerpTable columns = MakeLerpTable(fine.Width,
                                                coarse_patch.Width,
                                                (fine.OriginXM - coarse_patch.OriginXM) / coarse_patch.DxM,
                                                cellRatio);
        const LerpTable rows = MakeLerpTable(fine.Height,
                                             coarse_patch.Height,
                                             (fine.OriginYM - coarse_patch.OriginYM) / coarse_patch.DxM,
                                             cellRatio);
        const double startYr = coarse_final.NextStartYr;
        const double replayYr = std::max(coarseYr.back() - startYr, 1.0);
        // the two coarse rows around a fine row, lerped to the fine columns
        std::vector<float> top(columns.First.size());
        std::vector<float> bottom(columns.First.size());
        std::vector<float> blended(columns.First.size());

        for (size_t frame = 0u; frame < coarseYr.size(); ++frame)
        {
            out_yr.push_back((coarseYr[frame] - startYr) / replayYr * fine_span_yr);
            const std::vector<float>& field = coarse_frames[frame];
            std::vector<float>& out = out_frames.emplace_back();
            out.reserve(static_cast<size_t>(fine.Width) * static_cast<size_t>(fine.Height));
            int32_t lerpedRow = -1;

            for (int32_t y = 0; y < fine.Height; ++y)
            {
                const int32_t first = rows.First[static_cast<size_t>(y)];

                // the fine rows of one coarse cell share the lerps along x
                if (first != lerpedRow)
                {
                    const float* above =
                        field.data() + (static_cast<size_t>(first) * static_cast<size_t>(coarse_patch.Width));
                    LerpRow(above, columns, top);
                    LerpRow(above + coarse_patch.Width, columns, bottom);
                    lerpedRow = first;
                }

                const math::FloatVector8 rowT = math::FloatVector8::Replicate(rows.T[static_cast<size_t>(y)]);

                for (size_t x = 0u; x < blended.size(); x += 8u)
                {
                    math::Lerp(math::FloatVector8::Load(top.data() + x),
                               math::FloatVector8::Load(bottom.data() + x),
                               rowT)
                        .Store(blended.data() + x);
                }

                out.insert(out.end(), blended.begin(), blended.begin() + fine.Width);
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
        fine.InflowFrameIceM3Yr.clear();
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

        // The land cells one in from the border, by the coarse cell that contains them. They share what
        // enters it. The tables of these coarse cells have a rim of zeros, so that the search for a nearby
        // inflow stays inside them.
        const int32_t stride = insideX1 - insideX0 + 1 + (2 * k_InletReachCells);
        const int32_t tableRows = insideY1 - insideY0 + 1 + (2 * k_InletReachCells);
        const auto insideIndex = [&](int32_t cx, int32_t cy) -> int32_t
        {
            return ((cy - insideY0 + k_InletReachCells) * stride) + (cx - insideX0 + k_InletReachCells);
        };
        std::vector<int32_t> cellParent;
        std::vector<int32_t> outletParent;
        std::vector<int32_t> sharers(static_cast<size_t>(stride) * static_cast<size_t>(tableRows), 0);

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
                const int32_t parent = insideIndex(coarseIndex(x0, innerX), coarseIndex(y0, innerY));

                if (edgeDistance == 0)
                {
                    fine.OutletCells.push_back(cell);
                    outletParent.push_back(parent);
                }
                else
                {
                    fine.InflowCells.push_back(cell);
                    cellParent.push_back(parent);
                    ++sharers[static_cast<size_t>(parent)];
                }
            }
        }

        const double startYr = coarse_final.NextStartYr;
        const double replayYr = std::max(coarseYr.back() - startYr, 1.0);
        std::vector<double> waterIn(sharers.size(), 0.0);
        std::vector<double> sedimentIn(sharers.size(), 0.0);
        std::vector<double> iceIn(sharers.size(), 0.0);
        std::vector<double> waterOut(sharers.size(), 0.0);
        const bool hasIce = coarse_final.IceFluxFrames.size() == coarseYr.size();
        // Only the D8 steps that cross the edge of the inside cells carry water in or out, and they are the
        // same in every frame.
        struct Crossing
        {
            int32_t From;
            int32_t Direction;
            int32_t Parent;
            bool Leaves;
        };

        std::vector<Crossing> crossings;

        for (int32_t cy = std::max(insideY0 - 1, 0); cy <= std::min(insideY1 + 1, coarse_patch.Height - 1);
             ++cy)
        {
            for (int32_t cx = std::max(insideX0 - 1, 0); cx <= std::min(insideX1 + 1, coarse_patch.Width - 1);
                 ++cx)
            {
                const bool fromInside = isInside(cx, cy);

                for (int32_t dir = 0; dir < static_cast<int32_t>(k_FlowDirs.size()); ++dir)
                {
                    const int32_t toX = cx + k_FlowDirs[static_cast<size_t>(dir)][0];
                    const int32_t toY = cy + k_FlowDirs[static_cast<size_t>(dir)][1];

                    if (isInside(toX, toY) != fromInside)
                    {
                        crossings.push_back(Crossing
                        {
                            .From = (cy * coarse_patch.Width) + cx,
                            .Direction = dir,
                            .Parent = fromInside ? insideIndex(cx, cy) : insideIndex(toX, toY),
                            .Leaves = fromInside,
                        });
                    }
                }
            }
        }

        const std::vector<int32_t> cellParents = PadToFour(cellParent);
        const std::vector<int32_t> outletParents = PadToFour(outletParent);
        // many border cells share a parent, so each parent's nearby inflow is found once a frame
        std::vector<int32_t> nearParents = outletParent;
        std::ranges::sort(nearParents);
        nearParents.erase(std::ranges::unique(nearParents).begin(), nearParents.end());
        std::vector<double> cellSharers(cellParents.size());

        for (size_t i = 0u; i < cellParents.size(); ++i)
        {
            cellSharers[i] = static_cast<double>(sharers[static_cast<size_t>(cellParents[i])]);
        }

        std::vector<double> mostNear(sharers.size(), 0.0);
        std::vector<float> water4(cellParents.size());
        std::vector<float> sediment4(cellParents.size());
        std::vector<float> ice4(cellParents.size());
        std::vector<float> outlet4(outletParents.size());

        for (size_t frame = 0u; frame < coarseYr.size(); ++frame)
        {
            const std::vector<float>& water = coarse_final.WaterFrames[frame];
            const std::vector<float>& sedFlux = coarse_final.SedFluxFrames[frame];
            const std::vector<std::array<uint32_t, 2>>& route = coarse_final.RouteFrames[frame];
            std::fill(waterIn.begin(), waterIn.end(), 0.0);
            std::fill(sedimentIn.begin(), sedimentIn.end(), 0.0);
            std::fill(waterOut.begin(), waterOut.end(), 0.0);

            // scalar: several steps add to one parent
            for (const Crossing& crossing : crossings)
            {
                const size_t from = static_cast<size_t>(crossing.From);
                const size_t parent = static_cast<size_t>(crossing.Parent);
                const int32_t dir = crossing.Direction;
                const double share = RouteShare(route[from], dir);

                if (crossing.Leaves)
                {
                    waterOut[parent] += static_cast<double>(water[from]) * share;
                }
                else
                {
                    waterIn[parent] += static_cast<double>(water[from]) * share;
                    sedimentIn[parent] += static_cast<double>(sedFlux[from]) * share;
                }
            }

            if (hasIce)
            {
                const std::vector<float>& iceFlux = coarse_final.IceFluxFrames[frame];
                const std::vector<std::array<uint32_t, 2>>& iceRoute = coarse_final.IceRouteFrames[frame];
                std::fill(iceIn.begin(), iceIn.end(), 0.0);

                // scalar: several steps add to one parent
                for (const Crossing& crossing : crossings)
                {
                    if (!crossing.Leaves)
                    {
                        const size_t from = static_cast<size_t>(crossing.From);
                        iceIn[static_cast<size_t>(crossing.Parent)] +=
                            static_cast<double>(iceFlux[from]) * RouteShare(iceRoute[from], crossing.Direction);
                    }
                }

                for (size_t i = 0u; i < cellParents.size(); i += 4u)
                {
                    const math::IntVector4 parents = math::IntVector4::Load(cellParents.data() + i);
                    const math::DoubleVector cells = math::DoubleVector::Load(cellSharers.data() + i);
                    (math::DoubleVector::Gather(iceIn.data(), parents) / cells).StoreFloat(ice4.data() + i);
                }

                fine.InflowFrameIceM3Yr.insert(fine.InflowFrameIceM3Yr.end(), ice4.begin(), ice4.begin() + std::ssize(cellParent));
            }

            fine.InflowFrameYr.push_back((coarseYr[frame] - startYr) * (fine_span_yr / replayYr));

            for (size_t i = 0u; i < cellParents.size(); i += 4u)
            {
                const math::IntVector4 parents = math::IntVector4::Load(cellParents.data() + i);
                const math::DoubleVector cells = math::DoubleVector::Load(cellSharers.data() + i);
                (math::DoubleVector::Gather(waterIn.data(), parents) / cells).StoreFloat(water4.data() + i);
                (math::DoubleVector::Gather(sedimentIn.data(), parents) / cells)
                    .StoreFloat(sediment4.data() + i);
            }

            fine.InflowFrameM2.insert(fine.InflowFrameM2.end(),
                                      water4.begin(),
                                      water4.begin() + std::ssize(cellParent));
            fine.InflowFrameSedM3Yr.insert(fine.InflowFrameSedM3Yr.end(),
                                           sediment4.begin(),
                                           sediment4.begin() + std::ssize(cellParent));

            // the largest inflow in the square of parents around a parent: nine values in a row
            static_assert(k_InletReachCells == 4);

            for (const int32_t parent : nearParents)
            {
                const double* row =
                    waterIn.data() + parent - (k_InletReachCells * stride) - k_InletReachCells;
                math::DoubleVector most = math::DoubleVector::Zero();

                for (int32_t y = 0; y <= 2 * k_InletReachCells; ++y, row += stride)
                {
                    most = math::DoubleVector::Load(row).Max(most);
                    most = math::DoubleVector::Load(row + 4).Max(most);
                    most = math::DoubleVector::Load(row + 5).Max(most);
                }

                mostNear[static_cast<size_t>(parent)] = most.HorizontalMax();
            }

            for (size_t i = 0u; i < outletParents.size(); i += 4u)
            {
                const math::IntVector4 parents = math::IntVector4::Load(outletParents.data() + i);
                const math::DoubleVector out = math::DoubleVector::Gather(waterOut.data(), parents);
                (out - math::DoubleVector::Gather(mostNear.data(), parents)).StoreFloat(outlet4.data() + i);
            }

            fine.OutletFrameM2.insert(fine.OutletFrameM2.end(),
                                      outlet4.begin(),
                                      outlet4.begin() + std::ssize(outletParent));
        }

        for (size_t e = 0u; e < fine.InflowCells.size(); ++e)
        {
            fine.EdgeInflow[static_cast<size_t>(fine.InflowCells[e])] = fine.InflowFrameM2[e];
        }
    }

    CoarsePlaces FindCoarsePlaces(const PatchData& coarse_patch,
                                  const PatchData& fine,
                                  math::DoubleVector fine_x,
                                  math::DoubleVector fine_y)
    {
        const double cellRatio = fine.DxM / coarse_patch.DxM;
        const double x0 = (fine.OriginXM - coarse_patch.OriginXM) / coarse_patch.DxM;
        const double y0 = (fine.OriginYM - coarse_patch.OriginYM) / coarse_patch.DxM;
        const math::DoubleVector ratio = math::DoubleVector::Replicate(cellRatio);
        const math::DoubleVector half = math::DoubleVector::Replicate(0.5);
        const math::DoubleVector zero = math::DoubleVector::Zero();
        const math::DoubleVector lastX =
            math::DoubleVector::Replicate(static_cast<double>(coarse_patch.Width - 1));
        const math::DoubleVector lastY =
            math::DoubleVector::Replicate(static_cast<double>(coarse_patch.Height - 1));
        // std::clamp, with its choice between equal values
        const math::DoubleVector sx =
            lastX.Min(zero.Max(fine_x.MultiplyAdd(ratio, math::DoubleVector::Replicate(x0)) - half));
        const math::DoubleVector sy =
            lastY.Min(zero.Max(fine_y.MultiplyAdd(ratio, math::DoubleVector::Replicate(y0)) - half));
        const math::IntVector4 cx = sx.ToInt().Min(math::IntVector4::Replicate(coarse_patch.Width - 2));
        const math::IntVector4 cy = sy.ToInt().Min(math::IntVector4::Replicate(coarse_patch.Height - 2));
        CoarsePlaces places;
        ((cy * math::IntVector4::Replicate(coarse_patch.Width)) + cx).Store(places.Cell);
        (sx - math::DoubleVector::FromInt(cx)).Store(places.Tx);
        (sy - math::DoubleVector::FromInt(cy)).Store(places.Ty);
        return places;
    }

    std::vector<CoarsePlaces> FindCellPlaces(const PatchData& coarse_patch,
                                             const PatchData& fine,
                                             std::span<const int32_t> cells)
    {
        std::vector<CoarsePlaces> places(cells.size() / 4u);

        for (size_t group = 0u; group < places.size(); ++group)
        {
            math::Double4 x;
            math::Double4 y;

            for (size_t lane = 0u; lane < 4u; ++lane)
            {
                const int32_t cell = cells[(group * 4u) + lane];
                x[lane] = static_cast<double>(cell % fine.Width) + 0.5;
                y[lane] = static_cast<double>(cell / fine.Width) + 0.5;
            }

            places[group] = FindCoarsePlaces(coarse_patch,
                                             fine,
                                             math::DoubleVector::Load(x),
                                             math::DoubleVector::Load(y));
        }

        return places;
    }

    math::DoubleVector SampleCoarse(int32_t coarse_width,
                                    std::span<const float> field,
                                    const CoarsePlaces& places)
    {
        const math::IntVector4 cell = math::IntVector4::Load(places.Cell);
        const math::IntVector4 below = cell + math::IntVector4::Replicate(coarse_width);
        const math::IntVector4 east = math::IntVector4::Replicate(1);
        const math::DoubleVector one = math::DoubleVector::Replicate(1.0);
        const math::DoubleVector tx = math::DoubleVector::Load(places.Tx);
        const math::DoubleVector ty = math::DoubleVector::Load(places.Ty);
        const math::DoubleVector fromEast = one - tx;
        const math::DoubleVector top =
            math::DoubleVector::GatherFloat(field.data(), cell)
                .MultiplyAdd(fromEast, math::DoubleVector::GatherFloat(field.data(), cell + east) * tx);
        const math::DoubleVector bottom =
            math::DoubleVector::GatherFloat(field.data(), below)
                .MultiplyAdd(fromEast, math::DoubleVector::GatherFloat(field.data(), below + east) * tx);
        return top.MultiplyAdd(one - ty, bottom * ty);
    }

    math::DoubleVector LakeLevelNear(int32_t coarse_width,
                                     std::span<const float> lake_levels,
                                     const CoarsePlaces& places)
    {
        const math::IntVector4 cell = math::IntVector4::Load(places.Cell);
        const math::IntVector4 below = cell + math::IntVector4::Replicate(coarse_width);
        const math::IntVector4 east = math::IntVector4::Replicate(1);
        math::DoubleVector highest = math::DoubleVector::GatherFloat(lake_levels.data(), cell);
        highest = math::DoubleVector::GatherFloat(lake_levels.data(), cell + east).Max(highest);
        highest = math::DoubleVector::GatherFloat(lake_levels.data(), below).Max(highest);
        return math::DoubleVector::GatherFloat(lake_levels.data(), below + east).Max(highest);
    }

    std::vector<int32_t> PadToFour(std::vector<int32_t> values)
    {
        while ((values.size() % 4u) != 0u)
        {
            values.push_back(values.back());
        }

        return values;
    }

    LerpTable MakeLerpTable(int32_t count, int32_t coarse_count, double origin, double cell_ratio)
    {
        const size_t padded = (static_cast<size_t>(count) + 7u) / 8u * 8u;
        LerpTable table{ .First = std::vector<int32_t>(padded), .T = std::vector<float>(padded) };
        const math::DoubleVector lanes{ 0.0, 1.0, 2.0, 3.0 };
        const math::DoubleVector lastIndex = math::DoubleVector::Replicate(static_cast<double>(count - 1));
        const math::DoubleVector ratio = math::DoubleVector::Replicate(cell_ratio);
        const math::DoubleVector from = math::DoubleVector::Replicate(origin);
        const math::DoubleVector half = math::DoubleVector::Replicate(0.5);
        const math::DoubleVector zero = math::DoubleVector::Zero();
        const math::DoubleVector lastCoarse =
            math::DoubleVector::Replicate(static_cast<double>(coarse_count - 1));
        const math::IntVector4 lastFirst = math::IntVector4::Replicate(coarse_count - 2);

        for (size_t i = 0u; i < padded; i += 4u)
        {
            const math::DoubleVector index =
                lastIndex.Min(math::DoubleVector::Replicate(static_cast<double>(i)) + lanes);
            const math::DoubleVector s =
                lastCoarse.Min(zero.Max((index + half).MultiplyAdd(ratio, from) - half));
            const math::IntVector4 first = s.ToInt().Min(lastFirst);
            first.Store(table.First.data() + i);
            (s - math::DoubleVector::FromInt(first)).StoreFloat(table.T.data() + i);
        }

        return table;
    }

    void LerpRow(const float* coarse_row, const LerpTable& columns, std::span<float> out)
    {
        for (size_t x = 0u; x < out.size(); x += 8u)
        {
            const math::IntVector8 first = math::IntVector8::Load(columns.First.data() + x);
            math::Lerp(math::FloatVector8::Gather(coarse_row, first),
                       math::FloatVector8::Gather(coarse_row + 1, first),
                       math::FloatVector8::Load(columns.T.data() + x))
                .Store(out.data() + x);
        }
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
        const size_t blocksX = static_cast<size_t>(lakes.BlocksX);
        const size_t blockCount = blocksX * static_cast<size_t>(lakes.BlocksY);
        bool touches = false;

        // the places of the block centres and of the outlets serve every frame
        const size_t groupsX = (blocksX + 3u) / 4u;
        std::vector<CoarsePlaces> blockPlaces;
        blockPlaces.reserve(groupsX * static_cast<size_t>(lakes.BlocksY));
        const math::DoubleVector lanes{ 0.0, 1.0, 2.0, 3.0 };
        const math::DoubleVector lastBlockX =
            math::DoubleVector::Replicate(static_cast<double>(lakes.BlocksX - 1));
        const math::DoubleVector half = math::DoubleVector::Replicate(0.5);
        const math::DoubleVector zoom = math::DoubleVector::Replicate(static_cast<double>(place.Zoom));

        for (int32_t by = 0; by < lakes.BlocksY; ++by)
        {
            const math::DoubleVector centreY =
                (math::DoubleVector::Replicate(static_cast<double>(by)) + half) * zoom;

            for (size_t group = 0u; group < groupsX; ++group)
            {
                const math::DoubleVector bx =
                    lastBlockX.Min(math::DoubleVector::Replicate(static_cast<double>(group * 4u)) + lanes);
                blockPlaces.push_back(FindCoarsePlaces(coarse_patch, fine, (bx + half) * zoom, centreY));
            }
        }

        const std::vector<int32_t> outlets = PadToFour(fine.OutletCells);
        const std::vector<CoarsePlaces> outletPlaces = FindCellPlaces(coarse_patch, fine, outlets);
        std::vector<float> outletLakeM(outlets.size());
        std::vector<float> bedrockRow(groupsX * 4u);
        // 1 where coarse column X0 - 1 + i has a lake in the three rows around a row of blocks
        std::vector<uint8_t> lakeColumn(blocksX + 2u);
        const int32_t firstColumn = std::max(1 - place.X0, 0);
        const int32_t endColumn = std::min(lakes.BlocksX + 2, coarse_patch.Width - place.X0 + 1);
        const math::FloatVector8 noLake = math::FloatVector8::Replicate(k_NoLakeM);

        for (size_t frame = 0u; frame < coarseYr.size(); ++frame)
        {
            const std::vector<float>& levels = coarse_final.LakeFrames[frame];
            std::vector<float>& bedrock = lakes.BedrockM.emplace_back(blockCount, 0.0f);
            std::vector<uint8_t>& hold = lakes.Hold.emplace_back(blockCount, uint8_t{ 0u });
            lakes.FrameYr.push_back((coarseYr[frame] - startYr) * (fine_span_yr / replayYr));

            for (int32_t by = 0; by < lakes.BlocksY; ++by)
            {
                const size_t rowStart = static_cast<size_t>(by) * blocksX;

                for (size_t group = 0u; group < groupsX; ++group)
                {
                    const CoarsePlaces& centres = blockPlaces[(static_cast<size_t>(by) * groupsX) + group];
                    SampleCoarse(coarse_patch.Width, coarse_final.BedrockFrames[frame], centres)
                        .StoreFloat(bedrockRow.data() + (group * 4u));
                }

                std::copy_n(bedrockRow.begin(),
                            blocksX,
                            bedrock.begin() + static_cast<std::ptrdiff_t>(rowStart));

                // A block is held when its cell of the coarse level or a neighbour of that cell has a lake:
                // the lake and its rim.
                const int32_t cy = place.Y0 + by;
                std::ranges::fill(lakeColumn, uint8_t{ 0u });

                for (int32_t y = std::max(cy - 1, 0); y <= std::min(cy + 1, coarse_patch.Height - 1); ++y)
                {
                    const float* levelRow =
                        levels.data() + (static_cast<size_t>(y) * static_cast<size_t>(coarse_patch.Width));
                    int32_t i = firstColumn;

                    for (; i + 8 <= endColumn; i += 8)
                    {
                        uint8_t* bytes = lakeColumn.data() + i;
                        const math::VectorMask8 isLake =
                            math::FloatVector8::Load(levelRow + (place.X0 - 1 + i)).CompareNotEqual(noLake);
                        (isLake | math::VectorMask8::LoadBytes(bytes)).StoreBytes(bytes);
                    }

                    for (; i < endColumn; ++i)
                    {
                        lakeColumn[static_cast<size_t>(i)] |=
                            (levelRow[place.X0 - 1 + i] != k_NoLakeM) ? 1u : 0u;
                    }
                }

                for (size_t bx = 0u; bx < blocksX; ++bx)
                {
                    hold[rowStart + bx] =
                        static_cast<uint8_t>(lakeColumn[bx] | lakeColumn[bx + 1u] | lakeColumn[bx + 2u]);
                }
            }

            touches = touches || std::ranges::contains(hold, uint8_t{ 1u });

            for (size_t group = 0u; group < outletPlaces.size(); ++group)
            {
                LakeLevelNear(coarse_patch.Width, levels, outletPlaces[group])
                    .StoreFloat(outletLakeM.data() + (group * 4u));
            }

            fine.OutletFrameLakeM.insert(fine.OutletFrameLakeM.end(),
                                         outletLakeM.begin(),
                                         outletLakeM.begin() + std::ssize(fine.OutletCells));
        }

        if (!touches)
        {
            lakes.FrameYr.clear();
            lakes.BedrockM.clear();
            lakes.Hold.clear();
        }
    }
}
