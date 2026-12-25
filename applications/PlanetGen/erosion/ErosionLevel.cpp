#include "ErosionLevel.hpp"
#include "ErosionAmplifyPrep.hpp"
#include "ErosionAnchor.hpp"
#include "ErosionCascade.hpp"
#include "ErosionFlood.hpp"
#include "ErosionCascadeGpu.hpp"
#include "ErosionGpu.hpp"
#include "ErosionGraph.hpp"
#include "ErosionInheritedLakes.hpp"
#include "ErosionIo.hpp"
#include "ErosionLakes.hpp"
#include "ErosionLedger.hpp"
#include "ErosionPlanet.hpp"
#include "ErosionRebound.hpp"
#include "ErosionTimers.hpp"
#include "ErosionTypes.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoomGraph.hpp"
#include "ResourceContext.hpp"
#include "ResourceTypes.hpp"
#include "ResourceFuture.hpp"
#include "RhiResourceFlags.hpp"
#include "containers/SmallVector.hpp"
#include "geo/Strata.hpp"
#include "math/Math.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <ratio>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
    struct SimBuffers
    {
        GraphicsResource Uniforms;
        GraphicsResource StrataModel;
        GraphicsResource StrataIndex;
        GraphicsResource RockStructure;
        GraphicsResource UpliftRate;
        GraphicsResource SedSupply;
        planet::erosion::MappedBuffer AnchorU;
        planet::erosion::MappedBuffer LakeWater;
        planet::erosion::MappedBuffer LakeState;
        planet::erosion::MappedBuffer LakeRecv;
        planet::erosion::MappedBuffer LakeLoss;
        planet::erosion::MappedBuffer LakeEpoch;
        planet::erosion::MappedBuffer BareWater;
        GraphicsResource LakeSed;
        planet::erosion::MappedBuffer LakeFill;
        GraphicsResource KMult;
        GraphicsResource Precip;
        planet::erosion::MappedBuffer PrecipBase;
        GraphicsResource OceanBase;
        planet::erosion::MappedBuffer EdgeInflow;
        planet::erosion::MappedBuffer IceInflow;
        GraphicsResource CoarseRefH;
        GraphicsResource BedrockH;
        GraphicsResource SedimentH;
        GraphicsResource IceH;
        GraphicsResource WearH;
        GraphicsResource RockRise;
        GraphicsResource CoverThickness;
        GraphicsResource RockDepth;
        GraphicsResource RockCracks;
        planet::erosion::MappedBuffer LavaFlux;
        GraphicsResource Lava;
        GraphicsResource SedProvenance;
        GraphicsResource TransportDist;
        GraphicsResource WaterH;
        GraphicsResource DrainArea;
        GraphicsResource MfdWeights;
        GraphicsResource IceFlux;
        GraphicsResource IceMfdWeights;
        GraphicsResource SedFlux;
        GraphicsResource RockLayer;
        GraphicsResource StepState;
        // The state that the lakes read back each step. A field that cannot change is copied once.
        planet::erosion::MappedBuffer StepStateOut;
        planet::erosion::MappedBuffer BedrockOut;
        planet::erosion::MappedBuffer SedimentOut;
        planet::erosion::MappedBuffer OceanBaseOut;
        planet::erosion::MappedBuffer LakeSedOut;
        planet::erosion::MappedBuffer IceOut;
        planet::erosion::MappedBuffer PrecipOut;
        planet::erosion::MappedBuffer RockLayerOut;
        planet::erosion::MappedBuffer UpliftOut;
        GraphicsResource AmpUniforms;
        GraphicsResource AmpBandStrength;
        GraphicsResource AmpFoldGrowth;
        GraphicsResource AmpBasinFill;
        GraphicsResource Readback;
        GraphicsResource AuditPrev;
        GraphicsResource AuditPartial;
        GraphicsResource AuditLedger;
        GraphicsResource AuditReadback;
    };

    // An element of the EdgeInflow buffer: water (m2 of drainage area) and sediment (m3/yr) that enter. A border cell takes
    // nothing in: negative water closes it, and the second value is the water level of the coarse level's lake that stands
    // there, or k_NoLakeM (PinnedWater in Drainage.slang).
    struct EdgeFlux
    {
        float WaterM2;
        float SedimentOrLake;
    };

    void DestroyBuffers(ResourceContext& resources, const SimBuffers& bufs);

    // One per-cell term of the host U. A load reads at Data + (i & IndexMask). A field has all mask bits
    // set. A term whose feature is off has mask 0, so each load reads the same block of eight zeros.
    struct FloatColumn
    {
        const float* Data;
        size_t IndexMask;
    };

    struct HostUTerms
    {
        FloatColumn AnchorU;
        FloatColumn LakeRate;
        FloatColumn LakeShare;
        FloatColumn ReboundRate;
        FloatColumn SinkRate;
        float PerScale;
    };

    // A grid here has at least eight cells (LakeInputs: 10 or more on each side), so the last group of a
    // loop over its cells can overlap the group before it.

    // The numbers of the land cells, for the last log line.
    struct LandTotals
    {
        double HeightSum;
        double HeightMax;
        double SedimentMax;
        double WearMax;
        int64_t Count;
    };

    // A cell is ocean where its ocean base is under the sea level.
    [[nodiscard]] LandTotals WriteHeightAndOcean(std::span<const float> bed_h,
                                                 std::span<const float> sediment_h,
                                                 std::span<const float> wear_h,
                                                 std::span<const float> ocean_base,
                                                 float sea_level_m,
                                                 std::span<float> out_height,
                                                 std::span<float> out_ocean);
    [[nodiscard]] FloatColumn ColumnOrZeros(std::span<const float> values) noexcept;
    void ComposeHostU(const HostUTerms& terms, std::span<float> out_u);
    void AddLavaRate(std::span<const float> host_u,
                     std::span<const planet::erosion::LavaFlux> flux,
                     float per_scale,
                     std::span<float> out_u);
    void PlanLavaAndSink(std::span<const planet::erosion::LavaFlux> flux,
                         std::span<const float> sink_rate,
                         float window_yr,
                         std::span<float> out_planned);
    // Calls visit(cell) once for every cell on the edge of the grid.
    template<typename Visit>
    void ForEachBorderCell(int32_t width, int32_t height, Visit visit);
    void InitEdgeInflow(const planet::erosion::PatchData& patch, std::span<EdgeFlux> out_inflow);
    void FillStartGround(const planet::erosion::PatchData& patch,
                         std::span<const EdgeFlux> edge_inflow,
                         float sea_start,
                         std::span<float> out_ground,
                         std::span<uint8_t> out_is_seed);
    [[nodiscard]] float MaxMagnitudeOrOne(std::span<const float> values) noexcept;
    // Closed land cells on the border become walls, and the surface gets the ice.
    void RaiseBorderWalls(std::span<const float> spill,
                          std::span<const EdgeFlux> edge_inflow,
                          std::span<const float> ice,
                          float sea_start,
                          std::span<float> io_ground,
                          std::span<float> out_surface);
    void FillStartArea(const planet::erosion::PatchData& patch,
                       float cell_area_m2,
                       float precip_scale,
                       float sea_start,
                       std::span<float> out_area);
    void MarkLakeKinds(std::span<const float> levels,
                       std::span<const float> state,
                       std::span<float> out_kind);
    void SeedEndFlood(const planet::erosion::PatchData& patch,
                      std::span<const float> height,
                      std::span<const float> ocean,
                      std::span<const EdgeFlux> edge_inflow,
                      float sea_level_m,
                      std::span<float> out_seed_height,
                      std::span<uint8_t> out_is_seed);
    void KeepLakeDepth(std::span<const float> spill,
                       std::span<const float> height,
                       std::span<const float> ice,
                       std::span<const uint8_t> is_seed,
                       std::span<float> out_depth);
    // Writes start ground, sediment, ice and a zero for each cell.
    // Returns the uplift sum of the inner land cells.
    [[nodiscard]] double FillAuditSnapshot(const planet::erosion::PatchData& patch,
                                           std::span<const float> ice,
                                           float sea_start,
                                           std::span<float> out_prev);
    [[nodiscard]] double MaxAbsHeight(std::span<const float> height,
                                      std::span<const float> start,
                                      std::span<const float> sediment) noexcept;

    // S1 convergence check of the last step: the residual |Qs_out - (Qs_in + E a) keep| that the deposit pass stored,
    // against the flux, over the cells that carry at least 0.1 % of the largest flux.
    void PrintSedFluxConvergence(std::span<const float> flux, std::span<const float> residual)
    {
        math::FloatVector8 maxLanes = math::FloatVector8::Zero();

        for (size_t wide = 0u; wide < flux.size(); wide += 8u)
        {
            const size_t first = std::min(wide, flux.size() - 8u);
            maxLanes = maxLanes.Max(math::FloatVector8::Load(flux.data() + first));
        }

        float maxFlux = maxLanes.HorizontalMax();

        const float floor = 1.0e-3f * maxFlux;
        double sumFlux = 0.0;
        double sumResidual = 0.0;
        std::vector<float> relative;

        for (size_t i = 0u; i < flux.size(); ++i)
        {
            if (flux[i] > floor && floor > 0.0f)
            {
                sumFlux += flux[i];
                sumResidual += residual[i];
                relative.push_back(residual[i] / flux[i]);
            }
        }

        if (relative.empty())
        {
            std::cout << "PlanetErosionPatch: sediment flux convergence: no flux\n";
            return;
        }

        const size_t p99 = (relative.size() * 99u) / 100u;
        std::nth_element(relative.begin(), relative.begin() + static_cast<std::ptrdiff_t>(p99), relative.end());
        std::cout << std::format("PlanetErosionPatch: sediment flux convergence (last step, {} cells over 0.1 % of max "
                                 "{:.4g} m3/yr): residual {:.3f} % of the flux, p99 cell {:.2f} %\n",
                                 relative.size(), maxFlux, 100.0 * sumResidual / sumFlux, 100.0 * relative[p99]);
    }

    constexpr int32_t k_AnchorWindowSteps = 25;
    // The way out of a hollow changes slowly, and its flood costs as much as two lake floods.
    constexpr int32_t k_BareFloodPeriod = 5;

    void AppendGroundFrame(std::span<const float> bed, std::span<const float> sed, double time_yr, planet::erosion::LevelOutputs& io_state)
    {
        std::vector<float> ground(bed.size(), 0.0f);

        for (size_t i = 0u; i < ground.size(); i += 8u)
        {
            const size_t first = std::min(i, ground.size() - 8u);
            const math::FloatVector8 sediment = math::FloatVector8::Load(sed.data() + first);
            (math::FloatVector8::Load(bed.data() + first) + sediment).Store(ground.data() + first);
        }

        io_state.GroundFrameYr.push_back(time_yr);
        io_state.GroundFrames.push_back(std::move(ground));
    }

    // Writes the U of the border cells into io_u: the rate that brings each one from its current ground to the coarse
    // level's path at end_yr. 0 when the border does not follow. The uplift pass adds it to the bedrock.
    void SetEdgeUplift(const planet::erosion::PatchData& patch,
                       std::span<const float> bed,
                       std::span<const float> sed,
                       double now_yr,
                       double end_yr,
                       double uplift_scale,
                       std::span<float> io_u)
    {
        const std::vector<double>& frameYr = patch.EdgeFrameYr;
        const size_t cells = patch.EdgeCells.size();

        if (frameYr.empty())
        {
            const auto clearRate = [io_u](size_t cell)
            {
                io_u[cell] = 0.0f;
            };
            ForEachBorderCell(patch.Width, patch.Height, clearRate);

            return;
        }

        const planet::erosion::FrameBlend at = planet::erosion::BlendAt(frameYr, end_yr);

        for (size_t e = 0u; e < cells; ++e)
        {
            const size_t i = static_cast<size_t>(patch.EdgeCells[e]);
            const double target = (static_cast<double>(patch.EdgeFrameH[(at.Before * cells) + e]) * (1.0 - at.T)) +
                                  (static_cast<double>(patch.EdgeFrameH[(at.Next * cells) + e]) * at.T);
            const double ground = static_cast<double>(bed[i]) + static_cast<double>(sed[i]);
            io_u[i] = static_cast<float>((target - ground) / ((end_yr - now_yr) * uplift_scale));
        }
    }

    // Sets what enters a fine level across its border to the coarse level's flux at time_yr, and closes the border cells
    // where the coarse level sends no water out. The others stand at the level of a large lake that the coarse level has there.
    void SetEdgeInflow(const planet::erosion::PatchData& patch, double time_yr, std::span<EdgeFlux> io_inflow)
    {
        const planet::erosion::FrameBlend at = planet::erosion::BlendAt(patch.InflowFrameYr, time_yr);
        const auto valueAt = [&](const std::vector<float>& frames, size_t cells, size_t cell) -> float
        {
            const double before = static_cast<double>(frames[(at.Before * cells) + cell]);
            const double next = static_cast<double>(frames[(at.Next * cells) + cell]);
            return static_cast<float>((before * (1.0 - at.T)) + (next * at.T));
        };

        const size_t inflowCells = patch.InflowCells.size();
        const size_t outletCells = patch.OutletCells.size();

        const math::DoubleVector beforeShare = math::DoubleVector::Replicate(1.0 - at.T);
        const math::DoubleVector nextShare = math::DoubleVector::Replicate(at.T);
        const auto blendAt = [&](const std::vector<float>& frames, size_t cell) -> math::DoubleVector
        {
            const float* const before = frames.data() + (at.Before * inflowCells) + cell;
            const float* const next = frames.data() + (at.Next * inflowCells) + cell;
            return math::DoubleVector::LoadFloat(before)
                .MultiplyAdd(beforeShare, math::DoubleVector::LoadFloat(next) * nextShare);
        };
        size_t wide = 0u;

        for (; wide + 4u <= inflowCells; wide += 4u)
        {
            // an EdgeFlux is two floats
            const math::IntVector4 cell = math::IntVector4::Load(patch.InflowCells.data() + wide);
            const math::IntVector4 slot = cell + cell;
            blendAt(patch.InflowFrameM2, wide).ScatterFloat(&io_inflow[0].WaterM2, slot);
            blendAt(patch.InflowFrameSedM3Yr, wide).ScatterFloat(&io_inflow[0].SedimentOrLake, slot);
        }

        for (size_t e = wide; e < inflowCells; ++e)
        {
            io_inflow[static_cast<size_t>(patch.InflowCells[e])] = EdgeFlux
            {
                valueAt(patch.InflowFrameM2, inflowCells, e),
                valueAt(patch.InflowFrameSedM3Yr, inflowCells, e),
            };
        }

        // The largest outlet always stays open.
        float mostOut = -std::numeric_limits<float>::infinity();

        for (size_t e = 0u; e < outletCells; ++e)
        {
            mostOut = std::max(mostOut, valueAt(patch.OutletFrameM2, outletCells, e));
        }

        for (size_t e = 0u; e < outletCells; ++e)
        {
            const float out = valueAt(patch.OutletFrameM2, outletCells, e);
            const bool open = (out > 0.0f) || (out >= mostOut);
            const float lakeM = patch.OutletFrameLakeM.empty() ? planet::erosion::k_NoLakeM :
                planet::erosion::BlendLakeLevel(patch.OutletFrameLakeM[(at.Before * outletCells) + e], patch.OutletFrameLakeM[(at.Next * outletCells) + e], at.T);
            io_inflow[static_cast<size_t>(patch.OutletCells[e])] = EdgeFlux{ open ? 0.0f : -1.0f, lakeM };
        }
    }

    // Sets the ice (m3/yr) that enters a fine level across its border to share of the coarse level's flux at time_yr.
    void SetIceInflow(const planet::erosion::PatchData& patch, double time_yr, double share, std::span<float> io_inflow)
    {
        const planet::erosion::FrameBlend at = planet::erosion::BlendAt(patch.InflowFrameYr, time_yr);
        const size_t cells = patch.InflowCells.size();
        const float* const before = patch.InflowFrameIceM3Yr.data() + (at.Before * cells);
        const float* const next = patch.InflowFrameIceM3Yr.data() + (at.Next * cells);
        const math::DoubleVector beforeShare = math::DoubleVector::Replicate((1.0 - at.T) * share);
        const math::DoubleVector nextShare = math::DoubleVector::Replicate(at.T * share);

        // the last group overlaps the one before it and sets the same values
        for (size_t i = 0u; i < cells; i += 4u)
        {
            const size_t first = std::min(i, cells - 4u);
            const math::DoubleVector ice =
                math::DoubleVector::LoadFloat(before + first).MultiplyAdd(beforeShare, math::DoubleVector::LoadFloat(next + first) * nextShare);
            ice.ScatterFloat(io_inflow.data(), math::IntVector4::Load(patch.InflowCells.data() + first));
        }
    }

    // The base rain at a time between two frames of the level above.
    void SetBaseRain(const planet::erosion::PatchData& patch, double time_yr, std::span<float> out_rain)
    {
        const planet::erosion::FrameBlend at = planet::erosion::BlendAt(patch.RainFrameYr, time_yr);
        const std::vector<float>& before = patch.RainFrames[at.Before];
        const std::vector<float>& next = patch.RainFrames[at.Next];
        const float t = static_cast<float>(at.T);
        const math::Vector tV{ t };
        size_t i = 0u;

        for (; i + 4u <= out_rain.size(); i += 4u)
        {
            const math::Vector a = math::Vector::Load(before.data() + i);
            (a + ((math::Vector::Load(next.data() + i) - a) * tV)).Store(out_rain.data() + i);
        }

        for (; i < out_rain.size(); ++i)
        {
            out_rain[i] = before[i] + ((next[i] - before[i]) * t);
        }
    }

    // Appends the drainage area, sediment flux and flow directions of the last step to the frames for the next level, and those of
    // the ice with read_ice.
    [[nodiscard]] bool AppendWaterFrame(ResourceContext& resources,
                                        const loom::Graph& graph,
                                        const SimBuffers& bufs,
                                        size_t cell_count,
                                        bool read_rain,
                                        bool read_ice,
                                        planet::erosion::LevelOutputs& io_state)
    {
        using planet::erosion::ReadbackBytes;

        if (read_rain &&
            !ReadbackBytes(resources, graph, bufs.Precip, bufs.Readback,
                           std::as_writable_bytes(std::span{ io_state.RainFrames.emplace_back(cell_count, 0.0f) })))
        {
            return false;
        }

        if (read_ice &&
            (!ReadbackBytes(resources, graph, bufs.IceFlux, bufs.Readback,
                            std::as_writable_bytes(std::span{ io_state.IceFluxFrames.emplace_back(cell_count, 0.0f) })) ||
             !ReadbackBytes(resources, graph, bufs.IceMfdWeights, bufs.Readback,
                            std::as_writable_bytes(std::span{ io_state.IceRouteFrames.emplace_back(cell_count) }))))
        {
            return false;
        }

        std::vector<float>& water = io_state.WaterFrames.emplace_back(cell_count, 0.0f);
        std::vector<float>& sedFlux = io_state.SedFluxFrames.emplace_back(cell_count, 0.0f);
        std::vector<std::array<uint32_t, 2>>& route = io_state.RouteFrames.emplace_back(cell_count);
        return ReadbackBytes(resources, graph, bufs.DrainArea, bufs.Readback, std::as_writable_bytes(std::span{ water })) &&
               ReadbackBytes(resources, graph, bufs.SedFlux, bufs.Readback, std::as_writable_bytes(std::span{ sedFlux })) &&
               ReadbackBytes(resources, graph, bufs.MfdWeights, bufs.Readback, std::as_writable_bytes(std::span{ route }));
    }

    // Fills out_counted with a share of the silt. An empty out_counted stays empty.
    void CountSilt(std::span<const float> sed, double share, std::span<float> out_counted)
    {
        const math::FloatVector8 shareLanes = math::FloatVector8::Replicate(static_cast<float>(share));

        for (size_t i = 0u; i < out_counted.size(); i += 8u)
        {
            const size_t first = std::min(i, out_counted.size() - 8u);
            (math::FloatVector8::Load(sed.data() + first) * shareLanes).Store(out_counted.data() + first);
        }
    }

    // A held lake takes a whole anchor block out when it covers at least this share of it.
    constexpr float k_LakeBlockShare = 0.25f;

    // Copies the ocean base for the anchor, and marks what the anchor leaves alone as ocean: the cells of a held lake, and all of a
    // block that a lake covers in large part. In a block with a few land cells beside a lake, those cells took the whole correction
    // and grew into a lumpy bank along the shore. A block with a small lake stays in: without the anchor, a low coast
    // sank below the sea there and left a square bay.
    void LeaveOutLakeBlocks(const planet::erosion::PatchData& patch, std::span<const float> lake_share, std::span<float> out_base)
    {
        const int32_t block = std::max(patch.AnchorBlockCells, 1);
        const int32_t blocksX = (patch.Width + block - 1) / block;
        const int32_t blocksY = (patch.Height + block - 1) / block;
        std::vector<float> lakeCells(static_cast<size_t>(blocksX) * static_cast<size_t>(blocksY), 0.0f);
        const float mostLakeCells = k_LakeBlockShare * static_cast<float>(block * block);
        const auto blockOf = [&patch, block, blocksX](size_t cell) -> size_t
        {
            const int32_t x = static_cast<int32_t>(cell) % patch.Width;
            const int32_t y = static_cast<int32_t>(cell) / patch.Width;
            return (static_cast<size_t>(y / block) * static_cast<size_t>(blocksX)) + static_cast<size_t>(x / block);
        };

        for (size_t i = 0u; i < lake_share.size(); ++i)
        {
            lakeCells[blockOf(i)] += lake_share[i];
        }

        for (size_t i = 0u; i < out_base.size(); ++i)
        {
            const bool leftOut = (lake_share[i] > 0.0f) || (lakeCells[blockOf(i)] >= mostLakeCells);
            out_base[i] = leftOut ? std::numeric_limits<float>::infinity() : patch.OceanBase[i];
        }
    }

    // The sea level of a step, as CurrentSeaLevelM computes it on the GPU.
    [[nodiscard]] float SeaLevelAtStep(const planet::erosion::RunOptions& options, int32_t step)
    {
        const double stepYr = static_cast<double>(step) * options.DtYr;
        const double phase = 2.0 * std::numbers::pi * stepYr / std::max(options.SeaPeriodYr, 1.0);
        return static_cast<float>(options.SeaLevelOffsetM + (options.SeaSwingM * std::sin(phase)));
    }

    // Keeps the state where the next cascade level starts, and writes it to output_dir. The ground, water and sediment
    // flux are the first recorded frame.
    [[nodiscard]] bool RecordNextStart(ResourceContext& resources,
                                       const loom::Graph& graph,
                                       const SimBuffers& bufs,
                                       const planet::erosion::PatchData& patch,
                                       std::span<const float> bed,
                                       std::span<const float> sed,
                                       bool read_precip,
                                       float sea_level_m,
                                       const std::filesystem::path& output_dir,
                                       planet::erosion::LevelOutputs& io_state)
    {
        using namespace planet::erosion;
        LevelStart& start = io_state.NextStart;
        start.BedrockH.assign(bed.begin(), bed.end());
        start.SedimentH.assign(sed.begin(), sed.end());
        start.WearH.assign(bed.size(), 0.0f);
        start.RockRise.assign(bed.size(), 0.0f);
        start.Lava.assign(bed.size(), LavaCell{ 0.0f, 0.0f, 0.0f, 0.0f });
        start.IceH.assign(bed.size(), 0.0f);
        start.Ocean.assign(bed.size(), 0.0f);
        start.PrecipEff.assign(read_precip ? bed.size() : 0u, 0.0f);
        std::vector<float> oceanBase(bed.size(), 0.0f);

        const bool readOk =
            ReadbackBytes(resources, graph, bufs.WearH, bufs.Readback, std::as_writable_bytes(std::span{ start.WearH })) &&
            ReadbackBytes(resources, graph, bufs.RockRise, bufs.Readback, std::as_writable_bytes(std::span{ start.RockRise })) &&
            ReadbackBytes(resources, graph, bufs.Lava, bufs.Readback, std::as_writable_bytes(std::span{ start.Lava })) &&
            ReadbackBytes(resources, graph, bufs.IceH, bufs.Readback, std::as_writable_bytes(std::span{ start.IceH })) &&
            ReadbackBytes(resources, graph, bufs.OceanBase, bufs.Readback, std::as_writable_bytes(std::span{ oceanBase })) &&
            (!read_precip || ReadbackBytes(resources, graph, bufs.Precip, bufs.Readback, std::as_writable_bytes(std::span{ start.PrecipEff })));

        if (!readOk)
        {
            return false;
        }

        SettleLava(start.WearH, start.Lava);

        const math::FloatVector8 seaLevel = math::FloatVector8::Replicate(sea_level_m);
        const math::FloatVector8 ocean = math::FloatVector8::Replicate(1.0f);

        for (size_t cell = 0u; cell < oceanBase.size(); cell += 8u)
        {
            const size_t first = std::min(cell, oceanBase.size() - 8u);
            const math::FloatVector8 base = math::FloatVector8::Load(oceanBase.data() + first);
            const math::VectorMask8 isLand = base.CompareGreaterOrEqual(seaLevel);
            math::Select(isLand, ocean, math::FloatVector8::Zero()).Store(start.Ocean.data() + first);
        }

        std::error_code ec;
        std::filesystem::create_directories(output_dir, ec);
        return WriteNpyFloat2D(output_dir / "height_m.npy", patch.Height, patch.Width, io_state.GroundFrames.front()) &&
               WriteNpyFloat2D(output_dir / "bedrock_m.npy", patch.Height, patch.Width, start.BedrockH) &&
               WriteNpyFloat2D(output_dir / "sediment_m.npy", patch.Height, patch.Width, start.SedimentH) &&
               WriteNpyFloat2D(output_dir / "wear_m.npy", patch.Height, patch.Width, start.WearH) &&
               WriteNpyFloat2D(output_dir / "ice_m.npy", patch.Height, patch.Width, start.IceH) &&
               WriteNpyFloat2D(output_dir / "ocean.npy", patch.Height, patch.Width, start.Ocean) &&
               WriteNpyFloat2D(output_dir / "area_m2.npy", patch.Height, patch.Width, io_state.WaterFrames.front()) &&
               WriteNpyFloat2D(output_dir / "sed_flux_m3yr.npy", patch.Height, patch.Width, io_state.SedFluxFrames.front());
    }

    // S2: the lake water balance on the host, and its work arrays.
    struct LakeHost
    {
        int32_t Width;
        int32_t Height;
        planet::erosion::LakeSolver Solver;
        planet::erosion::LakeStats Stats{};
        std::vector<float> Ground;
        std::vector<uint8_t> IsSeed;
        std::vector<float> Source;
        std::vector<float> EdgeWater;
        std::vector<float> EdgeLake;
        std::vector<float> Water;
        std::vector<float> State;
        std::vector<int32_t> Receiver;
        std::vector<float> Loss;
        std::vector<float> BasinFill;
        // The flood of the ground without its ice.
        planet::erosion::EpsFlood BareFlood;
        std::vector<float> BareGround;
        std::vector<float> BareWater;
        int32_t UpdatesToBareFlood{ 0 };
        int32_t MudPass{ 0 };
        std::vector<uint8_t> Outlet;
        std::vector<uint8_t> PrevOutlet;
        // The copies of the fields that change rarely.
        bool HaveUplift{ false };
        bool HavePrecip{ false };

        explicit LakeHost(const planet::erosion::PatchData& patch) :
            Width{ patch.Width },
            Height{ patch.Height },
            Solver{ patch.Width, patch.Height }
        {
            const size_t count = static_cast<size_t>(patch.Width) * static_cast<size_t>(patch.Height);
            Ground.assign(count, 0.0f);
            IsSeed.assign(count, 0u);
            Source.assign(count, 0.0f);
            EdgeWater.assign(count, 0.0f);
            EdgeLake.assign(count, planet::erosion::k_NoLakeM);
            Water.assign(count, 0.0f);
            State.assign(count, 0.0f);
            Receiver.assign(count, -1);
            Loss.assign(count, 0.0f);
            BasinFill.assign(count, 0.0f);
            BareGround.assign(count, 0.0f);
            BareWater.assign(count, 0.0f);
            Outlet.assign(count, 0u);
            PrevOutlet.assign(count, 0u);
        }

        void SetEdgeWater(std::span<const EdgeFlux> edge_inflow)
        {
            for (size_t i = 0u; i < edge_inflow.size(); i += 8u)
            {
                const size_t first = std::min(i, edge_inflow.size() - 8u);
                const math::FloatVector8x2 flux = math::LoadInterleaved2(&edge_inflow[first].WaterM2);
                flux.First.Store(EdgeWater.data() + first);
                flux.Second.Store(EdgeLake.data() + first);
            }
        }

        [[nodiscard]] planet::erosion::LakeSurface Surface() const
        {
            return planet::erosion::LakeSurface{ .Width = Width, .Height = Height, .GroundH = Ground, .Water = Water, .State = State };
        }

        // Every border cell is a seed, so the flood needs no ring around the grid.
        void FloodBareGround(std::span<const float> ice, float eps)
        {
            constexpr float k_Unfilled = std::numeric_limits<float>::infinity();
            const math::FloatVector8 unfilled = math::FloatVector8::Replicate(k_Unfilled);

            for (size_t i = 0u; i < BareGround.size(); i += 8u)
            {
                const size_t first = std::min(i, BareGround.size() - 8u);
                const math::FloatVector8 iceH = math::FloatVector8::Load(ice.data() + first);
                const math::FloatVector8 bare = math::FloatVector8::Load(Ground.data() + first) - iceH;
                const math::VectorMask8 seed = math::VectorMask8::LoadBytes(IsSeed.data() + first);
                bare.Store(BareGround.data() + first);
                math::Select(seed, unfilled, bare).Store(BareWater.data() + first);
            }

            BareFlood.Begin(Width, Height, eps, BareGround, BareWater);
            BareFlood.Start();
            planet::erosion::FloodNode node{};

            while (BareFlood.Pop(node))
            {
                BareFlood.Spread(node);
            }
        }

        // Solves the lakes for the ground of the next step, and hands the water surface to the warm fill pass of that step
        // (LakeEpoch = the StepState value it will have). The state is in the mapped readback buffers.
        void Update(const SimBuffers& bufs,
                    const planet::erosion::PatchData& patch,
                    const planet::erosion::RunOptions& options,
                    const planet::erosion::UniformsHost& uniforms,
                    std::span<const float> anchor_u,
                    planet::erosion::StageTimes& io_times)
        {
            using namespace planet::erosion;
            StageTimer timer{ io_times, HostStage::LakeInputs };
            // Before Solve, which replaces the basins.
            const BasinSedimentInputs basinSediment
            {
                .KeptM = bufs.LakeSedOut.As<float>(),
                .BedrockH = bufs.BedrockOut.As<float>(),
                .SedimentH = bufs.SedimentOut.As<float>(),
                .IceH = bufs.IceOut.As<float>(),
            };
            Solver.SpreadBasinSediment(basinSediment, BasinFill);

            if (options.LakeTrap && (options.LakeMud > 0.0))
            {
                const double sinceYr = options.DtYr * static_cast<double>(options.LakeEvery);
                const int32_t passes = MudPasses(options.LakeMud, sinceYr);

                for (int32_t pass = 0; pass < passes; ++pass)
                {
                    const MudSpread spread = MakeMudSpread(options.LakeMud, patch.DxM, sinceYr / static_cast<double>(passes), MudPass++);
                    Solver.SpreadLakeMud(basinSediment, spread, BasinFill);
                }
            }

            // The GPU's sea level of this step (ErosionStepAdvanceCS), so the seeds match IsOceanCell cell for cell.
            const std::span<const uint32_t> stepState = bufs.StepStateOut.As<uint32_t>();
            const float seaM = std::bit_cast<float>(stepState[1]);
            const NextGroundInputs next
            {
                .Width = patch.Width,
                .Height = patch.Height,
                .BedrockH = bufs.BedrockOut.As<float>(),
                .SedimentH = bufs.SedimentOut.As<float>(),
                .IceH = bufs.IceOut.As<float>(),
                .UpliftRate = bufs.UpliftOut.As<float>(),
                .AnchorU = anchor_u,
                .SedSupply = patch.SedSupply,
                .BasinFill = BasinFill,
                .Precip = bufs.PrecipOut.As<float>(),
                .OceanBase = bufs.OceanBaseOut.As<float>(),
                .EdgeWaterM2 = EdgeWater,
                .EdgeLakeM = EdgeLake,
                .SeaLevelM = seaM,
                .UpliftScale = uniforms.UpliftScale,
                .DtYr = uniforms.DtYr,
                .CellAreaM2 = uniforms.CellAreaM2,
                .PrecipScale = uniforms.PrecipScale,
                .BorderWallM = k_BorderWallM,
            };
            BuildLakeGround(next, Ground, IsSeed, Source);
            timer.Pause();

            const LakeInputs in
            {
                .Width = patch.Width,
                .Height = patch.Height,
                .GroundH = Ground,
                .SedimentH = next.SedimentH,
                .IceH = next.IceH,
                .IsSeed = IsSeed,
                .WaterSource = Source,
                .RockLayer = bufs.RockLayerOut.As<uint32_t>(),
                .Strata = patch.HasStrata ? std::span<const geo::StrataGpuModel>{ patch.StrataModels } : std::span<const geo::StrataGpuModel>{},
                .StrataIndex = patch.StrataIndex,
                .PrevOutlet = PrevOutlet,
            };
            const LakeParams params
            {
                .EvapM0 = options.LakeEvapM,
                .SeepScale = options.LakeSeepScale,
                .SeaLevelTempC = static_cast<double>(uniforms.SeaLevelTempC),
                .LapseKPerM = options.World.LapseRateKPerKm / 1000.0,
                .SeaLevelM = seaM,
                .CellAreaM2 = patch.DxM * patch.DxM,
                .FillEpsM = uniforms.FillEpsM,
            };
            const LakeOutputs out{ .Water = Water, .State = State, .Outlet = Outlet, .Receiver = Receiver, .Loss = Loss };
            Stats = Solver.Solve(in, params, out, io_times);
            std::swap(Outlet, PrevOutlet);

            if (!in.IceH.empty() && (UpdatesToBareFlood == 0))
            {
                timer.Begin(HostStage::BareFlood);
                FloodBareGround(in.IceH, params.FillEpsM);
                WriteMapped(bufs.BareWater, std::as_bytes(std::span{ BareWater }));
                UpdatesToBareFlood = k_BareFloodPeriod;
            }

            UpdatesToBareFlood = std::max(UpdatesToBareFlood - 1, 0);
            timer.Begin(HostStage::Upload);
            const std::array<uint32_t, 1> epoch{ stepState[0] + 1u };
            WriteMapped(bufs.LakeWater, std::as_bytes(std::span{ Water }));
            WriteMapped(bufs.LakeState, std::as_bytes(std::span{ State }));
            WriteMapped(bufs.LakeRecv, std::as_bytes(std::span{ Receiver }));
            WriteMapped(bufs.LakeLoss, std::as_bytes(std::span{ Loss }));
            WriteMapped(bufs.LakeFill, std::as_bytes(std::span{ BasinFill }));
            WriteMapped(bufs.LakeEpoch, std::as_bytes(std::span{ epoch }));
        }
    };
}

namespace planet::erosion
{
    bool RunSingleLevel(HeadlessBoot& boot,
                        const RunOptions& options,
                        PatchData& patch,
                        const std::filesystem::path& output_dir,
                        double sigma_perturb_px,
                        int32_t perturb_octaves,
                        LevelOutputs& out_state)
    {
        const int32_t cellCount = patch.Width * patch.Height;
        StageTimes stageTimes{};
        StageTimer timer{ stageTimes, HostStage::Setup };

        double maxDiffusivity = options.BaseDiffusivity;

        if (patch.HasStrata)
        {
            for (const geo::StrataGpuModel& model : patch.StrataModels)
            {
                for (const geo::StrataGpuLayer& layer : model.Layers)
                {
                    // Rock[3] multiplies the base diffusivity in ErosionStrataCS, with the thin beds on top; frost multiplies it by up to 1 + DiffBoost.
                    const double rockD = static_cast<double>(layer.Rock[3]) * std::exp(static_cast<double>(layer.Beds[1]));
                    maxDiffusivity = std::max(maxDiffusivity, (1.0 + static_cast<double>(static_cast<float>(options.FrostDiffBoost))) * options.BaseDiffusivity * rockD);
                }
            }
        }

        for (const std::array<float, 4>& lava : LavaRockProps(options.RockContrast))
        {
            const double rockD = patch.Eruptions.empty() ? 0.0 : static_cast<double>(lava[1]);
            maxDiffusivity = std::max(maxDiffusivity, (1.0 + options.FrostDiffBoost) * options.BaseDiffusivity * rockD);
        }

        if (!patch.CoverFillM.empty())
        {
            const double fillD = static_cast<double>(FillRockProps(options.RockContrast)[1]);
            maxDiffusivity = std::max(maxDiffusivity, (1.0 + options.FrostDiffBoost) * options.BaseDiffusivity * fillD);
        }

        // Roering creep is stiff near S_c: the explicit limit follows the flux Jacobian dq/dS = D (1 + r^2) / (1 - r^2)^2,
        // not D / (1 - r^2). The shader caps r = S / S_c at 0.95 (k_RoeringMaxR), so the bound uses r = 0.95 (x 200).
        constexpr double k_RoeringMaxR = 0.95;
        constexpr double k_RoeringMaxR2 = k_RoeringMaxR * k_RoeringMaxR;
        constexpr double k_RoeringSubstepFactor = (1.0 + k_RoeringMaxR2) / ((1.0 - k_RoeringMaxR2) * (1.0 - k_RoeringMaxR2));
        const double maxDiffuseCfl = (k_RoeringSubstepFactor * maxDiffusivity * options.DtYr) / (patch.DxM * patch.DxM);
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

        const bool layerUplift = (options.LayerMask & k_LayerUplift) != 0u;
        const bool layerFluvial = (options.LayerMask & k_LayerFluvial) != 0u;
        const bool layerDiffuse = (options.LayerMask & k_LayerDiffuse) != 0u;
        const bool layerTalus = (options.LayerMask & k_LayerTalus) != 0u;
        const bool layerLateral = (options.LayerMask & k_LayerLateral) != 0u;
        const bool layerCoastal = (options.LayerMask & k_LayerCoastal) != 0u;
        const bool layerGlacial = (options.LayerMask & k_LayerGlacial) != 0u;
        const bool layerOrographic = (options.LayerMask & k_LayerOrographic) != 0u;
        const bool layerRebound = (options.LayerMask & k_LayerRebound) != 0u;
        const bool layerAmplify = (options.LayerMask & k_LayerAmplify) != 0u;

        const bool enableAmplify = options.GpuAmplify && layerAmplify;
        const bool enableOrographic = (options.OrographicStrength > 0.0) && layerOrographic;

        if (enableAmplify)
        {
            PrepareAmplifyInputs(options, patch, ampUniforms);
        }
        const int32_t oroFftSize = 1024;
        const float windRawX = static_cast<float>(options.HasWindOverride ? options.WindX : patch.WindX);
        const float windRawY = static_cast<float>(options.HasWindOverride ? options.WindY : patch.WindY);
        const float windLen = std::hypot(windRawX, windRawY);
        const float oroWindDirX = (windLen > 1.0e-6f) ? (windRawX / windLen) : 1.0f;
        const float oroWindDirY = (windLen > 1.0e-6f) ? (windRawY / windLen) : 0.0f;
        // A patch larger than the FFT on either axis is resampled to N x N (ErosionOrographicPackCS), each axis by
        // its own factor.
        const bool oroResample = (patch.Width > oroFftSize) || (patch.Height > oroFftSize);
        const float oroDxEffXM = oroResample
            ? static_cast<float>(patch.DxM * (static_cast<double>(patch.Width) / static_cast<double>(oroFftSize)))
            : static_cast<float>(patch.DxM);
        const float oroDxEffYM = oroResample
            ? static_cast<float>(patch.DxM * (static_cast<double>(patch.Height) / static_cast<double>(oroFftSize)))
            : static_cast<float>(patch.DxM);

        if (enableOrographic && windLen <= 1.0e-6f)
        {
            std::cerr << "PlanetErosionPatch: warning: the wind is zero; orographic precipitation uses a wind toward +x\n";
        }

        double oroPadSum = 0.0;
        int64_t oroPadCount = 0;

        if (enableOrographic && patch.Width > 0 && patch.Height > 0)
        {
            const float seaStart = static_cast<float>(options.SeaLevelOffsetM);

            for (int32_t x = 0; x < patch.Width; ++x)
            {
                const size_t topIdx = static_cast<size_t>(x);
                const size_t botIdx = (static_cast<size_t>(patch.Height - 1) * static_cast<size_t>(patch.Width)) + static_cast<size_t>(x);
                oroPadSum += static_cast<double>(std::max(0.0f, (patch.StartH[topIdx] + patch.InitialSediment[topIdx]) - seaStart));
                oroPadSum += static_cast<double>(std::max(0.0f, (patch.StartH[botIdx] + patch.InitialSediment[botIdx]) - seaStart));
                oroPadCount += 2;
            }

            for (int32_t y = 1; y + 1 < patch.Height; ++y)
            {
                const size_t leftIdx = static_cast<size_t>(y) * static_cast<size_t>(patch.Width);
                const size_t rightIdx = leftIdx + static_cast<size_t>(patch.Width - 1);
                oroPadSum += static_cast<double>(std::max(0.0f, (patch.StartH[leftIdx] + patch.InitialSediment[leftIdx]) - seaStart));
                oroPadSum += static_cast<double>(std::max(0.0f, (patch.StartH[rightIdx] + patch.InitialSediment[rightIdx]) - seaStart));
                oroPadCount += 2;
            }
        }

        const float oroPadRefH = (oroPadCount > 0) ? static_cast<float>(oroPadSum / static_cast<double>(oroPadCount)) : 0.0f;

        const GraphConfig graphCfg
        {
            .Width = patch.Width,
            .Height = patch.Height,
            .CellCount = cellCount,
            .FillPasses = options.FillPasses,
            .AreaPasses = options.AreaPasses,
            .StreamPasses = options.StreamPasses,
            .DiffuseSubsteps = layerDiffuse ? diffuseSubsteps : 0,
            .TalusPasses = layerTalus ? options.TalusPasses : 0,
            .LateralPasses = (layerLateral && options.LateralStrength > 0.0) ? 2 : 0,
            .CoastalPasses = (layerCoastal && options.CoastalStrength > 0.0) ? 2 : 0,
            .GlacialPasses = (layerGlacial && options.GlacialStrength > 0.0) ? 2 : 0,
            .EnableAmplify = enableAmplify,
            .StrataModelCount = static_cast<int32_t>(patch.StrataModels.size()),
            .EnableFluvial = layerFluvial,
            .EnableDiffuse = layerDiffuse && (options.BaseDiffusivity > 0.0),
            .EnableTalus = layerTalus && (options.TalusPasses > 0),
            .EnableTransport = layerFluvial && (options.DepositionG > 0.0),
            .EnableOrographic = enableOrographic,
            .OroFftSize = oroFftSize,
            .OroDxEffXM = oroDxEffXM,
            .OroDxEffYM = oroDxEffYM,
            .OroWindMsX = static_cast<float>(options.OrographicWindMs) * oroWindDirX,
            .OroWindMsY = static_cast<float>(options.OrographicWindMs) * oroWindDirY,
            .OroTauS = static_cast<float>(options.OrographicTauS),
            .OroNm = static_cast<float>(options.OrographicNm),
            .OroHwM = static_cast<float>(options.OrographicHwM),
            .OroStrength = static_cast<float>(options.OrographicStrength),
            .OroMinPrecip = static_cast<float>(options.OrographicMinPrecip),
            .OroPadRefH = oroPadRefH,
            .OroParentM = static_cast<float>(patch.ParentDxM),
            .EnableAudit = options.Audit,
            .AuditRows = options.Steps + 1,
        };

        loom::GraphBuilder builder{ "ErosionPatch", "planet_erosion_shaders" };
        BuildGraph(builder, graphCfg);

        std::unique_ptr<loom::Graph> graph = CompileAndRealize(boot, builder, "erosion");

        if (graph == nullptr)
        {
            return false;
        }

        ResourceContext& resources = boot.Gpu.Resources();

        uint32_t flags = 0u;

        if (patch.HasStrata)
        {
            flags |= k_FlagUseStrata;
        }

        const double degToRad = std::numbers::pi / 180.0;
        // Shallow-ice deformation goes as (rho g)^3, and the thickness at a basal stress of 200 kPa as 1 / (rho g).
        constexpr double k_EarthIceDeformC = 2.2e-5;
        constexpr double k_EarthIceStressCapM = 22.2;
        constexpr double k_EarthIceMaxM = 2000.0;
        const double gravityInEarths = GravityInEarths(options.World);
        const float lapseKPerM = static_cast<float>(options.World.LapseRateKPerKm / 1000.0);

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
            .BaseK = static_cast<float>(RiverK(options.BaseK, options.World)),
            .StreamM = static_cast<float>(options.StreamM),
            .StreamN = static_cast<float>(options.StreamN),
            .BaseDiffusivity = static_cast<float>(options.BaseDiffusivity),
            .DefaultTalusTan = static_cast<float>(std::tan(options.DefaultTalusDeg * degToRad)),
            .DefaultScreeTan = static_cast<float>(std::tan(options.DefaultScreeDeg * degToRad)),
            .TalusRelax = static_cast<float>(options.TalusRelax),
            .DepositionG = static_cast<float>(RiverDepositionG(options.DepositionG, options.World)),
            .FillEpsM = static_cast<float>(options.FillEpsM),
            .SeaLevelOffsetM = static_cast<float>(options.SeaLevelOffsetM),
            .UpliftScale = static_cast<float>(layerUplift ? options.UpliftScale : 0.0),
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
            .ChannelHeadCM2 = static_cast<float>(options.ChannelHeadCM2),
            .SeaSwingM = static_cast<float>(options.SeaSwingM),
            .SeaPeriodYr = static_cast<float>(options.SeaPeriodYr),
            .StepDtYr = static_cast<float>(options.DtYr),
            .ChannelHeadAreaM2 = static_cast<float>(options.ChannelHeadKm2 * 1.0e6),
            .GlacialStrength = static_cast<float>(options.GlacialStrength),
            .SeaLevelTempC = static_cast<float>(options.HasTempOverride ? options.SeaLevelTempC : patch.SeaLevelTempC),
            .LateralStrength = static_cast<float>(options.LateralStrength),
            .SedimentKFactor = static_cast<float>(options.SedimentKFactor),
            .FrostKBoost = static_cast<float>(options.FrostKBoost),
            .FrostDiffBoost = static_cast<float>(options.FrostDiffBoost),
            .FrostTalusCut = static_cast<float>(options.FrostTalusCut),
            .LakeTrap = options.LakeTrap ? 1.0f : 0.0f,
            .IceBalanceGradient = static_cast<float>(options.IceBalanceGradient),
            .IceMaxAccumulationMYr = static_cast<float>(options.IceMaxAccumulationMYr),
            .IceMaxAblationMYr = static_cast<float>(options.IceMaxAblationMYr),
            .IceSlidingFraction = static_cast<float>(options.IceSlidingFraction),
            .IceClimbFadeStart = static_cast<float>(options.IceClimbFadeStart),
            .IceClimbMax = static_cast<float>(options.IceClimbMax),
            .HeadwaterM = static_cast<float>(options.HeadwaterM),
            .LapseKPerM = lapseKPerM,
            // the GPU must not divide by the lapse rate: its division can round to another value
            .InvLapseMPerK = static_cast<float>(1.0 / static_cast<double>(lapseKPerM)),
            .IceDeformC = static_cast<float>(k_EarthIceDeformC * gravityInEarths * gravityInEarths * gravityInEarths),
            .IceStressCapM = static_cast<float>(k_EarthIceStressCapM / gravityInEarths),
            .IceMaxM = static_cast<float>(k_EarthIceMaxM / gravityInEarths),
            .LavaRock = LavaRockProps(options.RockContrast),
            .GradedRock = GradedRockProps(options.RockContrast),
            .BasementGrade = patch.BottomGrade.empty() ? 0.0f : static_cast<float>(options.BasementGrade),
            .SoilRateMYr = static_cast<float>(0.001 * options.SoilRateMmYr),
            .Cracks = patch.CracksLog10.empty() ? 0.0f : static_cast<float>(options.Cracks),
            .IceGroundHollows = static_cast<float>(options.IceGroundHollows),
            .FillRock = patch.CoverFillM.empty() ? std::array<float, 4>{ 0.0f, 0.0f, 0.0f, 0.0f } : FillRockProps(options.RockContrast),
        };

        if (options.PerturbM > 0.0 &&
            !RunGpuPerturbation(boot, uniforms, patch, options.PerturbM, options.SeaLevelOffsetM, sigma_perturb_px, perturb_octaves, options.StartReliefM, options.WorldNoise))
        {
            std::cerr << "PlanetErosionPatch: GPU perturbation failed\n";
            return false;
        }

        const std::vector<float> zeroFloats(static_cast<size_t>(cellCount), 0.0f);
        const std::vector<uint32_t> zeroUints(static_cast<size_t>(cellCount), 0u);
        const std::array<uint32_t, 2> zeroStep{ 0u, std::bit_cast<uint32_t>(static_cast<float>(options.SeaLevelOffsetM)) };
        const std::vector<uint32_t> zeroProv(static_cast<size_t>(cellCount) * 4u, 0u);
        std::vector<float> initArea(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> initWater(static_cast<size_t>(cellCount), 0.0f);
        // The same flood without the ice.
        std::vector<float> initBareWater;
        const bool hasIce = graphCfg.GlacialPasses > 0;
        const std::vector<float> initIce = hasIce ? patch.InitialIce : std::vector<float>(static_cast<size_t>(cellCount), 0.0f);

        std::vector<EdgeFlux> edgeInflow(static_cast<size_t>(cellCount), EdgeFlux{ 0.0f, 0.0f });
        InitEdgeInflow(patch, edgeInflow);

        if (!patch.InflowCells.empty())
        {
            SetEdgeInflow(patch, 0.0, edgeInflow);
        }

        // The ice that the level above sends in. All zero where none enters.
        std::vector<float> iceInflow(static_cast<size_t>(cellCount), 0.0f);
        const bool iceEnters = hasIce && (options.IceInflow > 0.0) && !patch.InflowFrameIceM3Yr.empty();

        if (iceEnters)
        {
            SetIceInflow(patch, 0.0, options.IceInflow, iceInflow);
        }

        // Exact Priority-Flood fill (Barnes 2014, with an epsilon gradient) from the ocean and the patch border. The GPU
        // Planchon-Darboux passes only lower water, so they need a start at or above the true fill.
        {
            const float seaStart = static_cast<float>(options.SeaLevelOffsetM);
            const float eps = static_cast<float>(options.FillEpsM);
            std::vector<float> groundH(static_cast<size_t>(cellCount), 0.0f);
            std::vector<uint8_t> isSeed(static_cast<size_t>(cellCount), 0u);

            FillStartGround(patch, edgeInflow, seaStart, groundH, isSeed);

            // The fill gradient is eps per cell step. Under about 4 ulp of the highest ground, float adds round it to
            // whole ulps or to zero, and the fill leaves flats.
            const float maxGroundH = MaxMagnitudeOrOne(groundH);
            const float groundUlp = std::nextafter(maxGroundH, std::numeric_limits<float>::infinity()) - maxGroundH;

            if (eps < 4.0f * groundUlp)
            {
                std::cerr << std::format("PlanetErosionPatch: warning: FillEpsM {:.3g} m is under 4 ulp ({:.3g} m) of the highest ground "
                                         "({:.0f} m); the fill can leave flats\n",
                                         eps, 4.0f * groundUlp, maxGroundH);
            }

            std::vector<float> surfaceH(groundH.size(), 0.0f);

            RaiseBorderWalls(patch.MarineSpillH, edgeInflow, initIce, seaStart, groundH, surfaceH);

            PriorityFlood(patch.Width, patch.Height, surfaceH, surfaceH, isSeed, eps, initWater);
            initBareWater.assign(groundH.size(), 0.0f);
            PriorityFlood(patch.Width, patch.Height, groundH, groundH, isSeed, eps, initBareWater);
        }

        // Land by the same rule as the seeds above and IsOceanCell: the sea at step 0 is below MarineSpillH.
        FillStartArea(patch,
                      uniforms.CellAreaM2,
                      uniforms.PrecipScale,
                      static_cast<float>(options.SeaLevelOffsetM),
                      initArea);

        std::vector<std::array<float, 4>> rockStructure(static_cast<size_t>(cellCount));

        for (size_t i = 0u; i < rockStructure.size(); ++i)
        {
            rockStructure[i] = { patch.BandNoise[i], patch.FaultM[i], patch.LayerLiftM[i], patch.FaultFresh.empty() ? 1.0f : patch.FaultFresh[i] };
        }

        std::vector<std::array<float, 4>> rockDepth(static_cast<size_t>(cellCount), std::array<float, 4>{ 0.0f, 0.0f, 0.0f, 0.0f });

        if (!patch.BottomGrade.empty())
        {
            // SIMD exception (c): two numbers per cell, only packed
            for (size_t i = 0u; i < rockDepth.size(); ++i)
            {
                rockDepth[i][0] = patch.WornKm[i];
                rockDepth[i][1] = patch.BottomGrade[i];
            }
        }

        if (!patch.CoverFillM.empty())
        {
            // SIMD exception (c): two numbers per cell, only packed
            for (size_t i = 0u; i < rockDepth.size(); ++i)
            {
                rockDepth[i][2] = patch.CoverFillM[i];
                rockDepth[i][3] = patch.CoverFillM[i] + patch.CoverLavaM[i];
            }
        }

        SimBuffers bufs{};
        const std::vector<float> anchorZero(static_cast<size_t>(cellCount), 0.0f);
        const std::vector<LavaFlux> noLava(static_cast<size_t>(cellCount), LavaFlux{ .RateMYr = 0.0f, .Kind = 0.0f });
        const std::vector<int32_t> noLakeRecv(static_cast<size_t>(cellCount), -1);
        const std::vector<std::array<uint32_t, 2>> noRoute(static_cast<size_t>(cellCount), std::array<uint32_t, 2>{ 0u, 0u });
        const std::array<uint32_t, 1> k_NoLakeEpoch{ 0xFFFFFFFFu };
        const size_t fieldBytes = static_cast<size_t>(cellCount) * sizeof(float);
        const bool uploaded =
            CreateAndSupplyBufferBytes(resources, *graph, Keys::Uniforms,
                                       std::as_bytes(std::span{ &uniforms, 1u }),
                                       BufferUsageBits::ComputeShaderUBO, ResourceDomain::CPUToGPU, "Erosion.Uniforms", bufs.Uniforms) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::StrataModel,
                                       std::as_bytes(std::span{ patch.StrataModels }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.StrataModel", bufs.StrataModel) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::StrataIndex,
                                       std::as_bytes(std::span{ patch.StrataIndex }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.StrataIndex", bufs.StrataIndex) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::RockStructure,
                                       std::as_bytes(std::span{ rockStructure }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.RockStructure", bufs.RockStructure) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::UpliftRate,
                                       std::as_bytes(std::span{ patch.UpliftRate }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.UpliftRate", bufs.UpliftRate) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::SedSupply,
                                       std::as_bytes(std::span{ patch.SedSupply }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.SedSupply", bufs.SedSupply) &&
            CreateAndSupplyMappedBuffer(resources, *graph, Keys::AnchorU,
                                        std::as_bytes(std::span{ anchorZero }),
                                        "Erosion.AnchorU", bufs.AnchorU) &&
            CreateAndSupplyMappedBuffer(resources, *graph, Keys::LakeWater,
                                        std::as_bytes(std::span{ anchorZero }),
                                        "Erosion.LakeWater", bufs.LakeWater) &&
            CreateAndSupplyMappedBuffer(resources, *graph, Keys::LakeState,
                                        std::as_bytes(std::span{ anchorZero }),
                                        "Erosion.LakeState", bufs.LakeState) &&
            CreateAndSupplyMappedBuffer(resources, *graph, Keys::LakeRecv,
                                        std::as_bytes(std::span{ noLakeRecv }),
                                        "Erosion.LakeRecv", bufs.LakeRecv) &&
            CreateAndSupplyMappedBuffer(resources, *graph, Keys::LakeLoss,
                                        std::as_bytes(std::span{ anchorZero }),
                                        "Erosion.LakeLoss", bufs.LakeLoss) &&
            CreateAndSupplyMappedBuffer(resources, *graph, Keys::LakeEpoch,
                                        std::as_bytes(std::span{ k_NoLakeEpoch }),
                                        "Erosion.LakeEpoch", bufs.LakeEpoch) &&
            CreateAndSupplyMappedBuffer(resources, *graph, Keys::BareWater,
                                        std::as_bytes(std::span{ initBareWater }),
                                        "Erosion.BareWater", bufs.BareWater) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::LakeSed,
                                       std::as_bytes(std::span{ anchorZero }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.LakeSed", bufs.LakeSed) &&
            CreateAndSupplyMappedBuffer(resources, *graph, Keys::LakeFill,
                                        std::as_bytes(std::span{ anchorZero }),
                                        "Erosion.LakeFill", bufs.LakeFill) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::KMult,
                                       std::as_bytes(std::span{ patch.KMult }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.KMult", bufs.KMult) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::Precip,
                                       std::as_bytes(std::span{ patch.Precip }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Precip", bufs.Precip) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::OceanBase,
                                       std::as_bytes(std::span{ patch.MarineSpillH }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.OceanBase", bufs.OceanBase) &&
            CreateAndSupplyMappedBuffer(resources, *graph, Keys::EdgeInflow,
                                        std::as_bytes(std::span{ edgeInflow }),
                                        "Erosion.EdgeInflow", bufs.EdgeInflow) &&
            CreateAndSupplyMappedBuffer(resources, *graph, Keys::IceInflow,
                                        std::as_bytes(std::span{ iceInflow }),
                                        "Erosion.IceInflow", bufs.IceInflow) &&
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
                                       std::as_bytes(std::span{ initIce }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.IceH", bufs.IceH) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::WearH,
                                       std::as_bytes(std::span{ patch.InitialWear }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.WearH", bufs.WearH) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::RockRise,
                                       std::as_bytes(std::span{ patch.InitialRise }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.RockRise", bufs.RockRise) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::CoverThickness,
                                       std::as_bytes(std::span{ patch.CoverM }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.CoverThickness", bufs.CoverThickness) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::RockDepth,
                                       std::as_bytes(std::span{ rockDepth }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.RockDepth", bufs.RockDepth) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::RockCracks,
                                       std::as_bytes(std::span{ patch.CracksLog10.empty() ? zeroFloats : patch.CracksLog10 }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.RockCracks", bufs.RockCracks) &&
            CreateAndSupplyMappedBuffer(resources, *graph, Keys::LavaFlux,
                                        std::as_bytes(std::span{ noLava }),
                                        "Erosion.LavaFlux", bufs.LavaFlux) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::Lava,
                                       std::as_bytes(std::span{ patch.InitialLava }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Lava", bufs.Lava) &&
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
            CreateAndSupplyBufferBytes(resources, *graph, Keys::MfdWeights,
                                       std::as_bytes(std::span{ noRoute }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.MfdWeights", bufs.MfdWeights) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::IceFlux,
                                       std::as_bytes(std::span{ zeroFloats }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.IceFlux", bufs.IceFlux) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::IceMfdWeights,
                                       std::as_bytes(std::span{ noRoute }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.IceMfdWeights", bufs.IceMfdWeights) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::SedFlux,
                                       std::as_bytes(std::span{ zeroFloats }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.SedFlux", bufs.SedFlux) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::RockLayer,
                                       std::as_bytes(std::span{ zeroUints }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.RockLayer", bufs.RockLayer) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::StepState,
                                       std::as_bytes(std::span{ zeroStep }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.StepState", bufs.StepState) &&
            CreateReadbackBuffer(resources, static_cast<uint64_t>(cellCount) * sizeof(LavaCell), "Erosion.Readback", bufs.Readback) &&
            CreateMappedReadback(resources, sizeof(zeroStep), "Erosion.StepStateOut", bufs.StepStateOut) &&
            CreateMappedReadback(resources, fieldBytes, "Erosion.BedrockOut", bufs.BedrockOut) &&
            CreateMappedReadback(resources, fieldBytes, "Erosion.SedimentOut", bufs.SedimentOut) &&
            CreateMappedReadback(resources, fieldBytes, "Erosion.OceanBaseOut", bufs.OceanBaseOut) &&
            CreateMappedReadback(resources, fieldBytes, "Erosion.LakeSedOut", bufs.LakeSedOut) &&
            CreateMappedReadback(resources, fieldBytes, "Erosion.PrecipOut", bufs.PrecipOut) &&
            CreateMappedReadback(resources, fieldBytes, "Erosion.UpliftOut", bufs.UpliftOut) &&
            (!hasIce || CreateMappedReadback(resources, fieldBytes, "Erosion.IceOut", bufs.IceOut)) &&
            (!patch.HasStrata || CreateMappedReadback(resources, fieldBytes, "Erosion.RockLayerOut", bufs.RockLayerOut));

        bool ampUploaded = true;

        if (uploaded && enableAmplify)
        {
            ampUploaded =
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AmpUniforms,
                                           std::as_bytes(std::span{ &ampUniforms, 1u }),
                                           BufferUsageBits::ComputeShaderUBO, ResourceDomain::CPUToGPU, "Erosion.AmpUniforms", bufs.AmpUniforms) &&
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AmpBandStrength,
                                           std::as_bytes(std::span{ patch.BandStrength }),
                                           k_GpuUav, ResourceDomain::GPUOnly, "Erosion.AmpBandStrength", bufs.AmpBandStrength) &&
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AmpFoldGrowth,
                                           std::as_bytes(std::span{ patch.FoldGrowthMPerYr }),
                                           k_GpuUav, ResourceDomain::GPUOnly, "Erosion.AmpFoldGrowth", bufs.AmpFoldGrowth) &&
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AmpBasinFill,
                                           std::as_bytes(std::span{ patch.BasinFillKm }),
                                           k_GpuUav, ResourceDomain::GPUOnly, "Erosion.AmpBasinFill", bufs.AmpBasinFill);
        }

        bool oroUploaded = true;

        if (uploaded && enableOrographic)
        {
            // Host-visible: the rain of the level above changes with time.
            oroUploaded = CreateAndSupplyMappedBuffer(resources, *graph, Keys::PrecipBase,
                                                      std::as_bytes(std::span{ patch.Precip }),
                                                      "Erosion.PrecipBase", bufs.PrecipBase);
        }

        // --audit: the snapshot starts at the uploaded state, so the amplify pre-pass and step 1 compare against it.
        bool auditUploaded = true;
        double initialLandUSum = 0.0;
        std::vector<float> auditLedger;

        if (uploaded && options.Audit)
        {
            std::vector<float> prev(static_cast<size_t>(cellCount) * 4u, 0.0f);
            const float seaStart = static_cast<float>(options.SeaLevelOffsetM);

            initialLandUSum = FillAuditSnapshot(patch, initIce, seaStart, prev);

            const uint32_t groupCount =
                ((static_cast<uint32_t>(patch.Width) + 15u) / 16u) * ((static_cast<uint32_t>(patch.Height) + 15u) / 16u);
            const std::vector<float> partialZeros(static_cast<size_t>(k_AuditSlotCount) * groupCount * k_AuditFieldCount, 0.0f);
            auditLedger.assign(static_cast<size_t>(graphCfg.AuditRows) * k_AuditSlotCount * k_AuditFieldCount, 0.0f);

            auditUploaded =
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AuditPrev, std::as_bytes(std::span{ prev }),
                                           k_GpuUav, ResourceDomain::GPUOnly, "Erosion.AuditPrev", bufs.AuditPrev) &&
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AuditPartial, std::as_bytes(std::span{ partialZeros }),
                                           k_GpuUav, ResourceDomain::GPUOnly, "Erosion.AuditPartial", bufs.AuditPartial) &&
                CreateAndSupplyBufferBytes(resources, *graph, Keys::AuditLedger, std::as_bytes(std::span{ auditLedger }),
                                           k_GpuUav, ResourceDomain::GPUOnly, "Erosion.AuditLedger", bufs.AuditLedger) &&
                CreateReadbackBuffer(resources, static_cast<uint64_t>(auditLedger.size()) * sizeof(float),
                                     "Erosion.AuditReadback", bufs.AuditReadback);
        }

        if (!uploaded || !ampUploaded || !oroUploaded || !auditUploaded)
        {
            std::cerr << "PlanetErosionPatch: buffer upload failed\n";
            graph.reset();
            DestroyBuffers(resources, bufs);
            return false;
        }

        if (!WaitGraphReady(*graph, resources))
        {
            graph.reset();
            DestroyBuffers(resources, bufs);
            return false;
        }

        if (enableAmplify)
        {
            const auto tAmp0 = std::chrono::steady_clock::now();

            if (!TickPassGroup(*graph, resources, Keys::AmplifyGroup))
            {
                graph.reset();
                DestroyBuffers(resources, bufs);
                return false;
            }

            const double ampMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tAmp0).count();
            std::cout << std::format("PlanetErosionPatch: GPU amplify submitted in {:.2f} ms\n", ampMs);
        }

        const bool anchoring = !patch.AnchorFrameYr.empty() && (uniforms.UpliftScale > 0.0f);
        const bool edgeFollowing = !patch.EdgeFrameYr.empty() && (uniforms.UpliftScale > 0.0f);
        // A finer level needs its parent's rebound to start from.
        const bool rebounding = layerRebound && (options.ReboundStrength > 0.0) && (uniforms.UpliftScale > 0.0f) &&
                                ((patch.ParentDxM <= 0.0) || !patch.ReboundFrames.empty());
        const ParentRebound parentRebound{ .FrameYr = patch.ReboundFrameYr, .RiseM = patch.ReboundFrames, .RemovedM = patch.RemovedFrames };
        ReboundController rebound{};
        PlateSolver plate{ patch.Width, patch.Height, patch.DxM, options.PlateKm, options.World };

        if (rebounding)
        {
            rebound.Init(patch.Width, patch.Height, parentRebound, options.World);
        }

        // A parent's lake keeps its bed and its rim.
        const bool holdingLakes = options.Lakes && !patch.ParentLakes.FrameYr.empty() && (uniforms.UpliftScale > 0.0f);
        LakeBedController lakeBeds{};

        if (holdingLakes)
        {
            lakeBeds.Init(patch.Width, patch.Height, patch.ParentLakes, options.AnchorMaxMmYr * 1.0e-3);
        }

        const bool erupting = !patch.Eruptions.empty() && (options.VolcanoStrength > 0.0) && (uniforms.UpliftScale > 0.0f);
        VolcanoController volcanoes{};
        double lavaPlannedYr = 0.0;
        // Lava and sinking ground of the next window, in metres, and all that the uplift pass adds, for the lakes.
        std::vector<float> plannedM(erupting ? static_cast<size_t>(cellCount) : 0u, 0.0f);
        std::vector<float> stepU(erupting ? static_cast<size_t>(cellCount) : 0u, 0.0f);

        if (erupting)
        {
            const VolcanoGrid grid
            {
                .Width = patch.Width,
                .Height = patch.Height,
                .DxM = patch.DxM,
                .OriginXM = patch.OriginXM,
                .OriginYM = patch.OriginYM,
            };
            volcanoes.Init(grid, patch.Eruptions, options.VolcanoStrength);
        }

        // What the AnchorU buffer holds: the anchor's correction, the rebound and the lake beds inside, the edge path on the
        // border.
        std::vector<float> hostU(static_cast<size_t>(cellCount), 0.0f);
        // The land that the anchor counts: not the ocean, and no block with a held lake in it.
        std::vector<float> anchorBase = patch.OceanBase;
        const AnchorTarget anchorTarget
        {
            .Width = patch.Width,
            .Height = patch.Height,
            .BlockCells = std::max(patch.AnchorBlockCells, 1),
            .FrameYr = patch.AnchorFrameYr,
            .FrameH = patch.AnchorFrameH,
            .EndGroundH = patch.AnchorEndGroundH,
            .OceanBase = anchorBase,
            .MaxRateMYr = options.AnchorMaxMmYr * 1.0e-3,
            .PlannedM = plannedM,
        };
        AnchorController anchor{};
        // the silt that the anchor counts; empty = all of it
        std::vector<float> countedSilt((anchoring && (options.AnchorRock > 0.0)) ? static_cast<size_t>(cellCount) : 0u, 0.0f);
        std::vector<float> baseRain(patch.RainFrames.empty() ? 0u : static_cast<size_t>(cellCount), 0.0f);
        // The last readback of the ground.
        const std::span<const float> bedNow = bufs.BedrockOut.As<float>();
        const std::span<const float> sedNow = bufs.SedimentOut.As<float>();
        LakeHost lakes{ patch };
        lakes.SetEdgeWater(edgeInflow);

        if (anchoring)
        {
            anchor.Init(anchorTarget, static_cast<double>(uniforms.UpliftScale));
        }

        out_state.NextStartYr = static_cast<double>(options.RecordFromStep) * options.DtYr;
        out_state.GroundFrameYr.clear();
        out_state.GroundFrames.clear();
        out_state.WaterFrames.clear();
        out_state.SedFluxFrames.clear();
        out_state.RouteFrames.clear();
        out_state.IceFluxFrames.clear();
        out_state.IceRouteFrames.clear();
        out_state.RainFrames.clear();
        out_state.ReboundFrames.clear();
        out_state.RemovedFrames.clear();
        out_state.LakeFrames.clear();
        out_state.BedrockFrames.clear();
        const auto t0 = std::chrono::steady_clock::now();

        for (int32_t step = 0; step < options.Steps; ++step)
        {
            timer.Begin(HostStage::Submit);
            const bool refreshOro = enableOrographic &&
                ((step == 0) || (options.OrographicPeriod > 0 && (step % options.OrographicPeriod) == 0));

            if (refreshOro && !TickPassGroup(*graph, resources, Keys::OrographicGroup))
            {
                graph.reset();
                DestroyBuffers(resources, bufs);
                return false;
            }

            // The orographic passes rewrite the precipitation.
            lakes.HavePrecip = lakes.HavePrecip && !refreshOro;

            if (!TickPassGroup(*graph, resources, Keys::StepGroup))
            {
                graph.reset();
                DestroyBuffers(resources, bufs);
                return false;
            }

            if (step == 0)
            {
                std::vector<float> cardU(static_cast<size_t>(cellCount), 0.0f);
                std::vector<float> cardK(static_cast<size_t>(cellCount), 0.0f);
                std::vector<float> cardP(static_cast<size_t>(cellCount), 0.0f);
                std::vector<uint32_t> cardLayer(static_cast<size_t>(cellCount), 0u);
                const bool cardReadOk =
                    ReadbackBytes(resources, *graph, bufs.UpliftRate, bufs.Readback, std::as_writable_bytes(std::span{ cardU })) &&
                    ReadbackBytes(resources, *graph, bufs.KMult, bufs.Readback, std::as_writable_bytes(std::span{ cardK })) &&
                    ReadbackBytes(resources, *graph, bufs.Precip, bufs.Readback, std::as_writable_bytes(std::span{ cardP })) &&
                    ReadbackBytes(resources, *graph, bufs.RockLayer, bufs.Readback, std::as_writable_bytes(std::span{ cardLayer }));

                if (cardReadOk)
                {
                    std::error_code dirErr;
                    std::filesystem::create_directories(output_dir, dirErr);
                    (void)WriteInputCard(output_dir / "input_card.json", options, patch, cardU, cardK, cardP, cardLayer, graphCfg.DiffuseSubsteps);
                }
            }

            const bool windowEnd = (step + 1 < options.Steps) && ((step == 0) || (((step + 1) % k_AnchorWindowSteps) == 0));
            const bool anchorNow = anchoring && windowEnd;
            const bool hostUNow = (anchoring || edgeFollowing || rebounding || holdingLakes || erupting) && windowEnd;

            const bool recordNow = options.RecordFrames && (step + 1 < options.Steps) &&
                                   ((step + 1 == options.RecordFromStep) || (windowEnd && (step + 1 > options.RecordFromStep)));
            // The erosion of a frame must be up to date when it is recorded.
            const bool reboundNow = rebounding && (windowEnd || recordNow);
            const bool lakesNow = options.Lakes && (step + 1 < options.Steps) &&
                                  ((step == 0) || (((step + 1) % options.LakeEvery) == 0));

            const bool inflowNow = !patch.InflowCells.empty() && windowEnd;
            const bool rainNow = enableOrographic && !patch.RainFrames.empty() && windowEnd;

            if (hostUNow || inflowNow || recordNow || lakesNow || rainNow)
            {
                // All copies start together, and the small one goes first: the wait for it is the wait for the GPU.
                timer.Begin(HostStage::GpuWait);
                foundation::SmallVector<rhi::OperationFuture, 9> copies;
                copies.push_back(StartReadback(resources, *graph, bufs.StepState, bufs.StepStateOut));
                copies.push_back(StartReadback(resources, *graph, bufs.BedrockH, bufs.BedrockOut));
                copies.push_back(StartReadback(resources, *graph, bufs.SedimentH, bufs.SedimentOut));

                if (lakesNow || reboundNow || erupting)
                {
                    copies.push_back(StartReadback(resources, *graph, bufs.OceanBase, bufs.OceanBaseOut));

                    // Read back, not patch.UpliftRate: the GPU amplification rewrites the uplift before the first step.
                    if (!std::exchange(lakes.HaveUplift, true))
                    {
                        copies.push_back(StartReadback(resources, *graph, bufs.UpliftRate, bufs.UpliftOut));
                    }
                }

                if (lakesNow)
                {
                    copies.push_back(StartReadback(resources, *graph, bufs.LakeSed, bufs.LakeSedOut));

                    if (hasIce)
                    {
                        copies.push_back(StartReadback(resources, *graph, bufs.IceH, bufs.IceOut));
                    }

                    if (patch.HasStrata)
                    {
                        copies.push_back(StartReadback(resources, *graph, bufs.RockLayer, bufs.RockLayerOut));
                    }

                    if (!std::exchange(lakes.HavePrecip, true))
                    {
                        copies.push_back(StartReadback(resources, *graph, bufs.Precip, bufs.PrecipOut));
                    }
                }

                bool stateOk = resources.Wait(copies.front(), k_TimeoutNs) == rhi::FutureState::Complete;
                timer.Begin(HostStage::Readback);

                for (rhi::OperationFuture& copy : copies)
                {
                    stateOk = stateOk && (resources.Wait(copy, k_TimeoutNs) == rhi::FutureState::Complete);
                }

                if (!stateOk)
                {
                    std::cerr << "PlanetErosionPatch: window readback failed\n";
                    graph.reset();
                    DestroyBuffers(resources, bufs);
                    return false;
                }
            }

            if (reboundNow)
            {
                const ReboundInputs in
                {
                    .BedrockH = bedNow,
                    .SedimentH = sedNow,
                    .UpliftRate = bufs.UpliftOut.As<float>(),
                    .SedSupply = patch.SedSupply,
                    .HostU = hostU,
                    .OceanBase = bufs.OceanBaseOut.As<float>(),
                    .SeaLevelM = SeaLevelAtStep(options, step),
                    .UpliftScale = static_cast<double>(uniforms.UpliftScale),
                };
                timer.Begin(HostStage::Anchor);
                rebound.Accumulate(in, static_cast<double>(step + 1) * options.DtYr);
            }

            if (recordNow)
            {
                timer.Begin(HostStage::Frames);
                AppendGroundFrame(bedNow, sedNow, static_cast<double>(step + 1) * options.DtYr, out_state);

                if (rebounding)
                {
                    out_state.ReboundFrames.push_back(rebound.RiseAt(static_cast<double>(step + 1) * options.DtYr));
                    out_state.RemovedFrames.push_back(rebound.Removed);
                }

                if (!AppendWaterFrame(resources, *graph, bufs, static_cast<size_t>(cellCount), enableOrographic, hasIce && (options.IceInflow > 0.0), out_state))
                {
                    std::cerr << "PlanetErosionPatch: water readback failed\n";
                    graph.reset();
                    DestroyBuffers(resources, bufs);
                    return false;
                }

                if ((step + 1 == options.RecordFromStep) &&
                    !RecordNextStart(resources, *graph, bufs, patch, bedNow, sedNow, enableOrographic,
                                     SeaLevelAtStep(options, step), output_dir / "snapshot", out_state))
                {
                    std::cerr << "PlanetErosionPatch: the start state of the next level failed\n";
                    graph.reset();
                    DestroyBuffers(resources, bufs);
                    return false;
                }
            }

            timer.Begin(HostStage::Anchor);

            // The correction set now holds until the next window.
            const int32_t nextWindow = std::min((((step + 1) / k_AnchorWindowSteps) + 1) * k_AnchorWindowSteps, options.Steps);
            const double nowYr = static_cast<double>(step + 1) * options.DtYr;
            const double windowEndYr = static_cast<double>(nextWindow) * options.DtYr;

            if (erupting && windowEnd)
            {
                const VolcanoGround ground
                {
                    .BedrockH = bedNow,
                    .SedimentH = sedNow,
                    .OceanBase = bufs.OceanBaseOut.As<float>(),
                    .SeaLevelM = SeaLevelAtStep(options, step),
                };
                volcanoes.PlanWindow(ground, patch.StartYr + lavaPlannedYr, patch.StartYr + windowEndYr, windowEndYr - nowYr);
                lavaPlannedYr = windowEndYr;
                WriteMapped(bufs.LavaFlux, std::as_bytes(std::span{ volcanoes.Flux }));

                const float windowYr = static_cast<float>(windowEndYr - nowYr);
                PlanLavaAndSink(volcanoes.Flux, volcanoes.SinkRate, windowYr, plannedM);
            }

            if (holdingLakes && windowEnd)
            {
                lakeBeds.Update(patch.ParentLakes, bedNow, plannedM, nowYr, windowEndYr);
                LeaveOutLakeBlocks(patch, lakeBeds.Share, anchorBase);
            }

            if (anchorNow)
            {
                CountSilt(sedNow, 1.0 - options.AnchorRock, countedSilt);
                const std::span<const float> counted = countedSilt.empty() ? sedNow : std::span<const float>{ countedSilt };
                anchor.Update(anchorTarget, bedNow, sedNow, counted, nowYr, windowEndYr, static_cast<float>(options.SeaLevelOffsetM));
            }

            if (rebounding && windowEnd)
            {
                rebound.PlanWindow(plate, options.ReboundStrength, nowYr, windowEndYr);
            }

            if (hostUNow)
            {
                const float perScale = 1.0f / uniforms.UpliftScale;

                const std::span<const float> none{};
                const std::span<const float> lakeShare =
                    holdingLakes ? std::span<const float>{ lakeBeds.Share } : none;
                const HostUTerms terms
                {
                    .AnchorU = ColumnOrZeros(anchoring ? std::span<const float>{ anchor.CellU } : none),
                    .LakeRate = ColumnOrZeros(holdingLakes ? std::span<const float>{ lakeBeds.Rate } : none),
                    .LakeShare = ColumnOrZeros(lakeShare),
                    .ReboundRate = ColumnOrZeros(rebounding ? std::span<const float>{ rebound.Rate } : none),
                    .SinkRate = ColumnOrZeros(erupting ? std::span<const float>{ volcanoes.SinkRate } : none),
                    .PerScale = perScale,
                };
                ComposeHostU(terms, hostU);

                SetEdgeUplift(patch, bedNow, sedNow, nowYr, windowEndYr, static_cast<double>(uniforms.UpliftScale), hostU);
                WriteMapped(bufs.AnchorU, std::as_bytes(std::span{ hostU }));

                if (erupting)
                {
                    AddLavaRate(hostU, volcanoes.Flux, perScale, stepU);
                }
            }

            if (inflowNow)
            {
                SetEdgeInflow(patch, 0.5 * (nowYr + windowEndYr), edgeInflow);
                WriteMapped(bufs.EdgeInflow, std::as_bytes(std::span{ edgeInflow }));
                lakes.SetEdgeWater(edgeInflow);
            }

            if (iceEnters && windowEnd)
            {
                SetIceInflow(patch, 0.5 * (nowYr + windowEndYr), options.IceInflow, iceInflow);
                WriteMapped(bufs.IceInflow, std::as_bytes(std::span{ iceInflow }));
            }

            if (rainNow)
            {
                SetBaseRain(patch, 0.5 * (nowYr + windowEndYr), baseRain);
                WriteMapped(bufs.PrecipBase, std::as_bytes(std::span{ baseRain }));
            }

            timer.Pause();

            // After the anchor, so the lakes see the uplift that the next step applies.
            if (lakesNow)
            {
                lakes.Update(bufs, patch, options, uniforms, erupting ? stepU : hostU, stageTimes);
            }

            if (recordNow && options.Lakes)
            {
                out_state.LakeFrames.push_back(LargeLakeLevels(lakes.Surface(), options.LakeMinDepthM));
                out_state.BedrockFrames.emplace_back(bedNow.begin(), bedNow.end());
            }
        }

        timer.Begin(HostStage::Outputs);
        // 0 dry, 1 a pond that can dry out in a season, 2 a lake
        std::vector<float> lakeKind(options.Lakes ? static_cast<size_t>(cellCount) : 0u, 0.0f);

        if (options.Lakes)
        {
            std::vector<float> lakeLevels = LargeLakeLevels(lakes.Surface(), options.LakeMinDepthM);

            MarkLakeKinds(lakeLevels, lakes.State, lakeKind);

            if (options.RecordFrames)
            {
                out_state.LakeFrames.push_back(std::move(lakeLevels));
            }

            std::cout << std::format(
                "PlanetErosionPatch: lakes (last update) {} depressions: {} open ({} cells), {} closed ({} cells, deepest {:.1f} m), {} dry\n",
                lakes.Stats.Depressions, lakes.Stats.OpenLakes, lakes.Stats.OpenCells, lakes.Stats.ClosedLakes, lakes.Stats.ClosedCells,
                lakes.Stats.MaxClosedDepthM, lakes.Stats.DryBasins);
        }

        if (anchoring)
        {
            std::cout << std::format(
                "PlanetErosionPatch: anchor {}x{} blocks of {} cells, {} updates, last block error mean {:+.1f} m rms {:.1f} m, max |dU| {:.3f} mm/yr\n",
                anchor.BlocksX, anchor.BlocksY, anchor.BlockCells, anchor.Updates, anchor.LastMeanError, anchor.LastRmsError,
                anchor.MaxAbsRate * 1.0e3);
        }

        if (erupting)
        {
            std::cout << std::format("PlanetErosionPatch: volcanoes: {} eruptions, {:.0f} km3 of lava and ash on land\n",
                                     volcanoes.Eruptions, volcanoes.VolumeM3 * 1.0e-9);
        }

        out_state.BedrockH.assign(static_cast<size_t>(cellCount), 0.0f);
        out_state.SedimentH.assign(static_cast<size_t>(cellCount), 0.0f);
        out_state.DrainArea.assign(static_cast<size_t>(cellCount), 0.0f);
        out_state.WearH.assign(static_cast<size_t>(cellCount), 0.0f);
        out_state.RockLayer.assign(static_cast<size_t>(cellCount), 0u);

        std::vector<float> iceOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> iceFluxOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> riseOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<LavaCell> lavaOut(static_cast<size_t>(cellCount), LavaCell{ 0.0f, 0.0f, 0.0f, 0.0f });
        std::vector<float> lavaLeftOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> waterOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> oceanBaseOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> precipOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> sedFluxOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> sedResidualOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> basinSedOut(static_cast<size_t>(cellCount), 0.0f);

        const bool readOk =
            (!options.RecordFrames || AppendWaterFrame(resources, *graph, bufs, static_cast<size_t>(cellCount), enableOrographic, hasIce && (options.IceInflow > 0.0), out_state)) &&
            ReadbackBytes(resources, *graph, bufs.BedrockH, bufs.Readback, std::as_writable_bytes(std::span{ out_state.BedrockH })) &&
            ReadbackBytes(resources, *graph, bufs.SedimentH, bufs.Readback, std::as_writable_bytes(std::span{ out_state.SedimentH })) &&
            ReadbackBytes(resources, *graph, bufs.IceH, bufs.Readback, std::as_writable_bytes(std::span{ iceOut })) &&
            ReadbackBytes(resources, *graph, bufs.LakeSed, bufs.Readback, std::as_writable_bytes(std::span{ basinSedOut })) &&
            ReadbackBytes(resources, *graph, bufs.IceFlux, bufs.Readback, std::as_writable_bytes(std::span{ iceFluxOut })) &&
            ReadbackBytes(resources, *graph, bufs.WaterH, bufs.Readback, std::as_writable_bytes(std::span{ waterOut })) &&
            ReadbackBytes(resources, *graph, bufs.OceanBase, bufs.Readback, std::as_writable_bytes(std::span{ oceanBaseOut })) &&
            ReadbackBytes(resources, *graph, bufs.DrainArea, bufs.Readback, std::as_writable_bytes(std::span{ out_state.DrainArea })) &&
            ReadbackBytes(resources, *graph, bufs.WearH, bufs.Readback, std::as_writable_bytes(std::span{ out_state.WearH })) &&
            ReadbackBytes(resources, *graph, bufs.RockRise, bufs.Readback, std::as_writable_bytes(std::span{ riseOut })) &&
            ReadbackBytes(resources, *graph, bufs.Lava, bufs.Readback, std::as_writable_bytes(std::span{ lavaOut })) &&
            ReadbackBytes(resources, *graph, bufs.RockLayer, bufs.Readback, std::as_writable_bytes(std::span{ out_state.RockLayer })) &&
            (!enableOrographic || ReadbackBytes(resources, *graph, bufs.Precip, bufs.Readback, std::as_writable_bytes(std::span{ precipOut }))) &&
            (!graphCfg.EnableTransport ||
             (ReadbackBytes(resources, *graph, bufs.SedFlux, bufs.Readback, std::as_writable_bytes(std::span{ sedFluxOut })) &&
              ReadbackBytes(resources, *graph, bufs.TransportDist, bufs.Readback, std::as_writable_bytes(std::span{ sedResidualOut }))));

        if (readOk && graphCfg.EnableTransport)
        {
            PrintSedFluxConvergence(sedFluxOut, sedResidualOut);
        }

        // No step follows that could add what the closed basins kept in the last one, so the output gets it here.
        if (readOk && options.Lakes)
        {
            const BasinSedimentInputs basinSediment
            {
                .KeptM = basinSedOut,
                .BedrockH = out_state.BedrockH,
                .SedimentH = out_state.SedimentH,
                .IceH = iceOut,
            };
            lakes.Solver.SpreadBasinSediment(basinSediment, lakes.BasinFill);

            size_t i = 0u;

            for (; i + 8u <= lakes.BasinFill.size(); i += 8u)
            {
                float* const sediment = out_state.SedimentH.data() + i;
                const math::FloatVector8 fill = math::FloatVector8::Load(lakes.BasinFill.data() + i);
                (math::FloatVector8::Load(sediment) + fill).Store(sediment);
            }

            for (; i < lakes.BasinFill.size(); ++i)
            {
                out_state.SedimentH[i] += lakes.BasinFill[i];
            }
        }

        const bool auditReadOk = !options.Audit ||
            ReadbackBytes(resources, *graph, bufs.AuditLedger, bufs.AuditReadback, std::as_writable_bytes(std::span{ auditLedger }));

        if (readOk && options.RecordFrames)
        {
            AppendGroundFrame(out_state.BedrockH, out_state.SedimentH, static_cast<double>(options.Steps) * options.DtYr, out_state);

            if (options.Lakes)
            {
                out_state.BedrockFrames.push_back(out_state.BedrockH);
            }

            if (rebounding)
            {
                const ReboundInputs in
                {
                    .BedrockH = out_state.BedrockH,
                    .SedimentH = out_state.SedimentH,
                    .UpliftRate = bufs.UpliftOut.As<float>(),
                    .SedSupply = patch.SedSupply,
                    .HostU = hostU,
                    .OceanBase = oceanBaseOut,
                    .SeaLevelM = SeaLevelAtStep(options, options.Steps - 1),
                    .UpliftScale = static_cast<double>(uniforms.UpliftScale),
                };
                const double endYr = static_cast<double>(options.Steps) * options.DtYr;
                rebound.Accumulate(in, endYr);
                out_state.ReboundFrames.push_back(rebound.RiseAt(endYr));
                out_state.RemovedFrames.push_back(rebound.Removed);
            }
        }

        const auto t1 = std::chrono::steady_clock::now();
        const double wallSec = std::chrono::duration<double>(t1 - t0).count();

        if (!readOk || !auditReadOk)
        {
            std::cerr << "PlanetErosionPatch: readback failed\n";
            graph.reset();
            DestroyBuffers(resources, bufs);
            return false;
        }

        // The files show the ground of a closed border cell, not its wall.
        for (size_t i = 0u; i < waterOut.size(); ++i)
        {
            waterOut[i] = (waterOut[i] >= k_BorderWallM) ? (out_state.BedrockH[i] + out_state.SedimentH[i] + iceOut[i]) : waterOut[i];
        }

        std::vector<float> heightOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> oceanOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> lakeDepthOut(static_cast<size_t>(cellCount), 0.0f);
        const float seaThresh = SeaLevelAtStep(options, std::max(options.Steps, 1) - 1);
        const LandTotals land = WriteHeightAndOcean(out_state.BedrockH,
                                                    out_state.SedimentH,
                                                    out_state.WearH,
                                                    oceanBaseOut,
                                                    seaThresh,
                                                    heightOut,
                                                    oceanOut);

        // Exact Barnes (2014) Priority-Flood on final heightOut for spill-height lake_depth_m.npy
        {
            std::vector<float> seedHeights(static_cast<size_t>(cellCount), 0.0f);
            std::vector<float> spillHeights(static_cast<size_t>(cellCount), 0.0f);
            std::vector<uint8_t> isSeed(static_cast<size_t>(cellCount), 0u);

            SeedEndFlood(patch, heightOut, oceanOut, edgeInflow, seaThresh, seedHeights, isSeed);

            PriorityFlood(patch.Width, patch.Height, heightOut, seedHeights, isSeed, 0.0f, spillHeights);

            KeepLakeDepth(spillHeights, heightOut, iceOut, isSeed, lakeDepthOut);
        }

        SettleLava(out_state.WearH, lavaOut);

        for (size_t lavaCell = 0u; lavaCell < lavaOut.size(); lavaCell += 8u)
        {
            const size_t first = std::min(lavaCell, lavaOut.size() - 8u);
            math::LoadInterleaved4(&lavaOut[first].LeftM).First.Store(lavaLeftOut.data() + first);
        }

        std::error_code ec;
        std::filesystem::create_directories(output_dir, ec);

        bool wroteInflow = true;

        if (!patch.InflowCells.empty())
        {
            std::vector<float> inflowWater(static_cast<size_t>(cellCount), 0.0f);
            std::vector<float> inflowSediment(static_cast<size_t>(cellCount), 0.0f);

            for (const int32_t cell : patch.InflowCells)
            {
                const size_t i = static_cast<size_t>(cell);
                inflowWater[i] = edgeInflow[i].WaterM2;
                inflowSediment[i] = edgeInflow[i].SedimentOrLake;
            }

            wroteInflow = WriteNpyFloat2D(output_dir / "edge_inflow_m2.npy", patch.Height, patch.Width, inflowWater) &&
                          WriteNpyFloat2D(output_dir / "edge_sediment_m3yr.npy", patch.Height, patch.Width, inflowSediment);
        }

        const bool wroteOk =
            WriteNpyFloat2D(output_dir / "height_m.npy", patch.Height, patch.Width, heightOut) &&
            WriteNpyFloat2D(output_dir / "ocean.npy", patch.Height, patch.Width, oceanOut) &&
            WriteNpyFloat2D(output_dir / "bedrock_m.npy", patch.Height, patch.Width, out_state.BedrockH) &&
            WriteNpyFloat2D(output_dir / "sediment_m.npy", patch.Height, patch.Width, out_state.SedimentH) &&
            WriteNpyFloat2D(output_dir / "ice_m.npy", patch.Height, patch.Width, iceOut) &&
            WriteNpyFloat2D(output_dir / "ice_flux_m3yr.npy", patch.Height, patch.Width, iceFluxOut) &&
            WriteNpyFloat2D(output_dir / "water_surface_m.npy", patch.Height, patch.Width, waterOut) &&
            WriteNpyFloat2D(output_dir / "lake_depth_m.npy", patch.Height, patch.Width, lakeDepthOut) &&
            (!options.Lakes || (WriteNpyFloat2D(output_dir / "lake_state.npy", patch.Height, patch.Width, lakes.State) &&
                                WriteNpyFloat2D(output_dir / "lake_kind.npy", patch.Height, patch.Width, lakeKind))) &&
            WriteNpyFloat2D(output_dir / "area_m2.npy", patch.Height, patch.Width, out_state.DrainArea) &&
            wroteInflow &&
            WriteNpyFloat2D(output_dir / "wear_m.npy", patch.Height, patch.Width, out_state.WearH) &&
            WriteNpyFloat2D(output_dir / "rock_rise_m.npy", patch.Height, patch.Width, riseOut) &&
            WriteNpyFloat2D(output_dir / "cover_m.npy", patch.Height, patch.Width, patch.CoverM) &&
            WriteNpyFloat2D(output_dir / "lava_m.npy", patch.Height, patch.Width, lavaLeftOut) &&
            WriteNpyUint2D(output_dir / "rock_layer.npy", patch.Height, patch.Width, out_state.RockLayer) &&
            (!patch.HasStrata || (WriteNpyUint2D(output_dir / "rock_family.npy", patch.Height, patch.Width, RockFamilies(patch, out_state.RockLayer)) &&
                                  WriteNpyUint2D(output_dir / "strata_index.npy", patch.Height, patch.Width, patch.StrataIndex))) &&
            (!enableOrographic || WriteNpyFloat2D(output_dir / "precip_eff.npy", patch.Height, patch.Width, precipOut)) &&
            (!graphCfg.EnableTransport || WriteNpyFloat2D(output_dir / "sed_flux_m3yr.npy", patch.Height, patch.Width, sedFluxOut)) &&
            (!rebounding ||
             WriteNpyFloat2D(output_dir / "rebound_m.npy", patch.Height, patch.Width, rebound.RiseAt(static_cast<double>(options.Steps) * options.DtYr))) &&
            (patch.OctaveWave.empty() || WriteNpyFloat2D(output_dir / "octave_wave.npy", patch.Height, patch.Width, patch.OctaveWave)) &&
            WriteRunJson(output_dir / "run.json", options, patch, diffuseSubsteps, wallSec);

        if (wroteOk && options.Audit)
        {
            const double maxAbsHeightM = MaxAbsHeight(heightOut, patch.StartH, patch.InitialSediment);
            CheckAuditLedger(auditLedger, graphCfg, options, patch, initialLandUSum, maxAbsHeightM, output_dir / "audit.json");
        }

        const double meanLand = (land.Count > 0) ? (land.HeightSum / static_cast<double>(land.Count)) : 0.0;
        std::cout << std::format(
            "PlanetErosionPatch: {}x{} {} steps ({:.2f} My) in {:.3f} s ({:.2f} ms/step) | "
            "land mean={:.1f} m max={:.1f} m | sed_max={:.1f} m wear_max={:.1f} m\n",
            patch.Width,
            patch.Height,
            options.Steps,
            static_cast<double>(options.Steps) * options.DtYr * 1.0e-6,
            wallSec,
            (wallSec * 1000.0) / static_cast<double>(options.Steps),
            meanLand,
            land.HeightMax,
            land.SedimentMax,
            land.WearMax);

        graph.reset();
        DestroyBuffers(resources, bufs);
        timer.Pause();
        stageTimes.Print(output_dir.filename().string(), options.Steps);
        return wroteOk;
    }
}

namespace
{
    LandTotals WriteHeightAndOcean(std::span<const float> bed_h,
                                   std::span<const float> sediment_h,
                                   std::span<const float> wear_h,
                                   std::span<const float> ocean_base,
                                   float sea_level_m,
                                   std::span<float> out_height,
                                   std::span<float> out_ocean)
    {
        using math::Float32x8;
        using math::FloatVector8;

        const FloatVector8 seaLevel = FloatVector8::Replicate(sea_level_m);
        const FloatVector8 noLand = FloatVector8::Replicate(-std::numeric_limits<float>::infinity());
        const FloatVector8 zero = FloatVector8::Zero();
        const FloatVector8 one = FloatVector8::Replicate(1.0f);
        FloatVector8 heightMax = noLand;
        FloatVector8 sedimentMax = zero;
        FloatVector8 wearMax = zero;
        double heightSum = 0.0;
        int64_t count = 0;

        for (size_t i = 0u; i < out_height.size(); i += 8u)
        {
            const size_t first = std::min(i, out_height.size() - 8u);
            const FloatVector8 sediment = FloatVector8::Load(sediment_h.data() + first);
            const FloatVector8 height = FloatVector8::Load(bed_h.data() + first) + sediment;
            const FloatVector8 base = FloatVector8::Load(ocean_base.data() + first);
            const math::VectorMask8 isLand = base.CompareGreaterOrEqual(seaLevel);
            height.Store(out_height.data() + first);
            math::Select(isLand, one, zero).Store(out_ocean.data() + first);
            heightMax = heightMax.Max(math::Select(isLand, noLand, height));
            sedimentMax = sedimentMax.Max(math::Select(isLand, zero, sediment));
            wearMax = wearMax.Max(math::Select(isLand, zero, FloatVector8::Load(wear_h.data() + first)));

            // the sum and the count take each cell once, in cell order; a sea cell adds zero
            const size_t counted = i - first;
            count += std::popcount(isLand.LaneBits() >> counted);
            Float32x8 landHeight{};
            math::Select(isLand, zero, height).Store(landHeight);

            for (size_t lane = counted; lane < 8u; ++lane)
            {
                heightSum += static_cast<double>(landHeight[lane]);
            }
        }

        return LandTotals
        {
            .HeightSum = heightSum,
            .HeightMax = std::max(-1.0e30, static_cast<double>(heightMax.HorizontalMax())),
            .SedimentMax = static_cast<double>(sedimentMax.HorizontalMax()),
            .WearMax = static_cast<double>(wearMax.HorizontalMax()),
            .Count = count,
        };
    }

    FloatColumn ColumnOrZeros(std::span<const float> values) noexcept
    {
        static constexpr math::Float32x8 k_Zeros{};

        if (values.empty())
        {
            return FloatColumn{ .Data = k_Zeros.values.data(), .IndexMask = 0u };
        }

        return FloatColumn{ .Data = values.data(), .IndexMask = ~size_t{ 0u } };
    }

    void ComposeHostU(const HostUTerms& terms, std::span<float> out_u)
    {
        using math::FloatVector8;

        const FloatColumn anchorU = terms.AnchorU;
        const FloatColumn lakeRate = terms.LakeRate;
        const FloatColumn lakeShare = terms.LakeShare;
        const FloatColumn reboundRate = terms.ReboundRate;
        const FloatColumn sinkRate = terms.SinkRate;
        const FloatVector8 perScale = FloatVector8::Replicate(terms.PerScale);
        const FloatVector8 one = FloatVector8::Replicate(1.0f);

        for (size_t i = 0u; i < out_u.size(); i += 8u)
        {
            const size_t first = std::min(i, out_u.size() - 8u);
            const FloatVector8 rate = FloatVector8::Load(reboundRate.Data + (first & reboundRate.IndexMask)) +
                                      FloatVector8::Load(lakeRate.Data + (first & lakeRate.IndexMask)) -
                                      FloatVector8::Load(sinkRate.Data + (first & sinkRate.IndexMask));
            const float* const lake = lakeShare.Data + (first & lakeShare.IndexMask);
            const float* const anchor = anchorU.Data + (first & anchorU.IndexMask);
            const FloatVector8 share = one - FloatVector8::Load(lake);
            const FloatVector8 anchored = FloatVector8::Load(anchor) * share;
            rate.MultiplyAdd(perScale, anchored).Store(out_u.data() + first);
        }
    }

    void AddLavaRate(std::span<const float> host_u,
                     std::span<const planet::erosion::LavaFlux> flux,
                     float per_scale,
                     std::span<float> out_u)
    {
        using math::FloatVector8;

        const FloatVector8 perScale = FloatVector8::Replicate(per_scale);

        for (size_t i = 0u; i < out_u.size(); i += 8u)
        {
            const size_t first = std::min(i, out_u.size() - 8u);
            const FloatVector8 rate = math::LoadInterleaved2(&flux[first].RateMYr).First;
            rate.MultiplyAdd(perScale, FloatVector8::Load(host_u.data() + first)).Store(out_u.data() + first);
        }
    }

    void PlanLavaAndSink(std::span<const planet::erosion::LavaFlux> flux,
                         std::span<const float> sink_rate,
                         float window_yr,
                         std::span<float> out_planned)
    {
        using math::FloatVector8;

        const FloatVector8 windowYr = FloatVector8::Replicate(window_yr);

        for (size_t i = 0u; i < out_planned.size(); i += 8u)
        {
            const size_t first = std::min(i, out_planned.size() - 8u);
            const FloatVector8 rate = math::LoadInterleaved2(&flux[first].RateMYr).First;
            const FloatVector8 sink = FloatVector8::Load(sink_rate.data() + first);
            ((rate - sink) * windowYr).Store(out_planned.data() + first);
        }
    }

    template<typename Visit>
    void ForEachBorderCell(int32_t width, int32_t height, Visit visit)
    {
        const size_t rowCells = static_cast<size_t>(width);
        const size_t lastRow = static_cast<size_t>(height - 1) * rowCells;

        for (size_t x = 0u; x < rowCells; ++x)
        {
            visit(x);

            if (lastRow != 0u)
            {
                visit(lastRow + x);
            }
        }

        for (size_t left = rowCells; left < lastRow; left += rowCells)
        {
            visit(left);

            if (rowCells > 1u)
            {
                visit(left + rowCells - 1u);
            }
        }
    }

    void InitEdgeInflow(const planet::erosion::PatchData& patch, std::span<EdgeFlux> out_inflow)
    {
        for (size_t i = 0u; i < out_inflow.size(); i += 8u)
        {
            const size_t first = std::min(i, out_inflow.size() - 8u);
            math::StoreInterleaved2(&out_inflow[first].WaterM2,
                                    math::FloatVector8::Load(patch.EdgeInflow.data() + first),
                                    math::FloatVector8::Zero());
        }

        const auto clearLake = [out_inflow](size_t cell)
        {
            out_inflow[cell].SedimentOrLake = planet::erosion::k_NoLakeM;
        };
        ForEachBorderCell(patch.Width, patch.Height, clearLake);
    }

    void FillStartGround(const planet::erosion::PatchData& patch,
                         std::span<const EdgeFlux> edge_inflow,
                         float sea_start,
                         std::span<float> out_ground,
                         std::span<uint8_t> out_is_seed)
    {
        using math::FloatVector8;

        const FloatVector8 seaStart = FloatVector8::Replicate(sea_start);

        for (size_t i = 0u; i < out_ground.size(); i += 8u)
        {
            const size_t first = std::min(i, out_ground.size() - 8u);
            const FloatVector8 sediment = FloatVector8::Load(patch.InitialSediment.data() + first);
            const FloatVector8 spill = FloatVector8::Load(patch.MarineSpillH.data() + first);
            (FloatVector8::Load(patch.StartH.data() + first) + sediment).Store(out_ground.data() + first);
            spill.CompareLess(seaStart).StoreBytes(out_is_seed.data() + first);
        }

        const auto seedShore = [edge_inflow, out_ground, out_is_seed](size_t cell)
        {
            out_ground[cell] = std::max(out_ground[cell], edge_inflow[cell].SedimentOrLake);
            out_is_seed[cell] = 1u;
        };
        ForEachBorderCell(patch.Width, patch.Height, seedShore);
    }

    float MaxMagnitudeOrOne(std::span<const float> values) noexcept
    {
        math::FloatVector8 lanes = math::FloatVector8::Replicate(1.0f);

        for (size_t i = 0u; i < values.size(); i += 8u)
        {
            const size_t first = std::min(i, values.size() - 8u);
            lanes = lanes.Max(math::FloatVector8::Load(values.data() + first).Abs());
        }

        float result = lanes.HorizontalMax();

        return result;
    }

    void RaiseBorderWalls(std::span<const float> spill,
                          std::span<const EdgeFlux> edge_inflow,
                          std::span<const float> ice,
                          float sea_start,
                          std::span<float> io_ground,
                          std::span<float> out_surface)
    {
        using math::FloatVector8;

        const FloatVector8 seaStart = FloatVector8::Replicate(sea_start);
        const FloatVector8 wall = FloatVector8::Replicate(planet::erosion::k_BorderWallM);

        for (size_t i = 0u; i < io_ground.size(); i += 8u)
        {
            const size_t first = std::min(i, io_ground.size() - 8u);
            const FloatVector8 water = math::LoadInterleaved2(&edge_inflow[first].WaterM2).First;
            const math::VectorMask8 isWall = ~FloatVector8::Load(spill.data() + first).CompareLess(seaStart) &
                                             water.CompareLess(FloatVector8::Zero());
            const FloatVector8 ground = FloatVector8::Load(io_ground.data() + first);
            math::Select(isWall, ground, wall).Store(io_ground.data() + first);
            const FloatVector8 iced = ground + FloatVector8::Load(ice.data() + first);
            math::Select(isWall, iced, wall).Store(out_surface.data() + first);
        }
    }

    void FillStartArea(const planet::erosion::PatchData& patch,
                       float cell_area_m2,
                       float precip_scale,
                       float sea_start,
                       std::span<float> out_area)
    {
        using math::FloatVector8;

        const FloatVector8 seaStart = FloatVector8::Replicate(sea_start);
        const FloatVector8 cellArea = FloatVector8::Replicate(cell_area_m2);
        const FloatVector8 precipScale = FloatVector8::Replicate(precip_scale);

        for (size_t i = 0u; i < out_area.size(); i += 8u)
        {
            const size_t first = std::min(i, out_area.size() - 8u);
            const FloatVector8 spill = FloatVector8::Load(patch.MarineSpillH.data() + first);
            const math::VectorMask8 isOcean = spill.CompareLess(seaStart);
            const FloatVector8 rain = cellArea * FloatVector8::Load(patch.Precip.data() + first);
            const FloatVector8 inflow = FloatVector8::Load(patch.EdgeInflow.data() + first);
            const FloatVector8 area = rain.MultiplyAdd(precipScale, inflow);
            math::Select(isOcean, area, FloatVector8::Zero()).Store(out_area.data() + first);
        }
    }

    void MarkLakeKinds(std::span<const float> levels, std::span<const float> state, std::span<float> out_kind)
    {
        using math::FloatVector8;

        const FloatVector8 noLake = FloatVector8::Replicate(planet::erosion::k_NoLakeM);
        const FloatVector8 wetAbove = FloatVector8::Replicate(0.5f);
        const FloatVector8 wetBelow = FloatVector8::Replicate(2.5f);
        const FloatVector8 pond = FloatVector8::Replicate(1.0f);
        const FloatVector8 lake = FloatVector8::Replicate(2.0f);

        for (size_t i = 0u; i < out_kind.size(); i += 8u)
        {
            const size_t first = std::min(i, out_kind.size() - 8u);
            const FloatVector8 cellState = FloatVector8::Load(state.data() + first);
            const math::VectorMask8 wet = cellState.CompareGreater(wetAbove) &
                                          cellState.CompareLess(wetBelow);
            const FloatVector8 level = FloatVector8::Load(levels.data() + first);
            const math::VectorMask8 isLake = level.CompareNotEqual(noLake);
            const FloatVector8 pondKind = math::Select(wet, FloatVector8::Zero(), pond);
            math::Select(isLake, pondKind, lake).Store(out_kind.data() + first);
        }
    }

    void SeedEndFlood(const planet::erosion::PatchData& patch,
                      std::span<const float> height,
                      std::span<const float> ocean,
                      std::span<const EdgeFlux> edge_inflow,
                      float sea_level_m,
                      std::span<float> out_seed_height,
                      std::span<uint8_t> out_is_seed)
    {
        using math::FloatVector8;

        const FloatVector8 seaLevel = FloatVector8::Replicate(sea_level_m);
        const FloatVector8 half = FloatVector8::Replicate(0.5f);

        for (size_t i = 0u; i < height.size(); i += 8u)
        {
            const size_t first = std::min(i, height.size() - 8u);
            const math::VectorMask8 isSea = FloatVector8::Load(ocean.data() + first).CompareGreater(half);
            const FloatVector8 cellHeight = FloatVector8::Load(height.data() + first);
            math::Select(isSea, cellHeight, seaLevel).Store(out_seed_height.data() + first);
            isSea.StoreBytes(out_is_seed.data() + first);
        }

        const auto seedShore = [=](size_t cell)
        {
            if (!(ocean[cell] > 0.5f))
            {
                out_seed_height[cell] = std::max(height[cell], edge_inflow[cell].SedimentOrLake);
            }

            out_is_seed[cell] = 1u;
        };
        ForEachBorderCell(patch.Width, patch.Height, seedShore);
    }

    void KeepLakeDepth(std::span<const float> spill,
                       std::span<const float> height,
                       std::span<const float> ice,
                       std::span<const uint8_t> is_seed,
                       std::span<float> out_depth)
    {
        using math::FloatVector8;

        const FloatVector8 leastDepth = FloatVector8::Replicate(0.25f);
        const FloatVector8 glacierIce = FloatVector8::Replicate(1.0f);

        for (size_t i = 0u; i < out_depth.size(); i += 8u)
        {
            const size_t first = std::min(i, out_depth.size() - 8u);
            const FloatVector8 ground = FloatVector8::Load(height.data() + first);
            const FloatVector8 depth = FloatVector8::Load(spill.data() + first) - ground;
            // Ice fills its basin: a hollow under a glacier is not a lake.
            const math::VectorMask8 isLake = ~math::VectorMask8::LoadBytes(is_seed.data() + first) &
                                             depth.CompareGreater(leastDepth) &
                                             FloatVector8::Load(ice.data() + first).CompareLess(glacierIce);
            math::Select(isLake, FloatVector8::Zero(), depth).Store(out_depth.data() + first);
        }
    }

    double FillAuditSnapshot(const planet::erosion::PatchData& patch,
                             std::span<const float> ice,
                             float sea_start,
                             std::span<float> out_prev)
    {
        using math::FloatVector8;

        const size_t cells = ice.size();

        for (size_t i = 0u; i < cells; i += 8u)
        {
            const size_t first = std::min(i, cells - 8u);
            math::StoreInterleaved4(out_prev.data() + (first * 4u),
                                    FloatVector8::Load(patch.StartH.data() + first),
                                    FloatVector8::Load(patch.InitialSediment.data() + first),
                                    FloatVector8::Load(ice.data() + first),
                                    FloatVector8::Zero());
        }

        // one sum over all cells, so it stays in cell order
        double landUpliftSum = 0.0;

        for (int32_t y = 1; y + 1 < patch.Height; ++y)
        {
            for (int32_t x = 1; x + 1 < patch.Width; ++x)
            {
                const size_t rowStart = static_cast<size_t>(y) * static_cast<size_t>(patch.Width);
                const size_t cell = rowStart + static_cast<size_t>(x);

                if (!(patch.MarineSpillH[cell] < sea_start))
                {
                    landUpliftSum += static_cast<double>(patch.UpliftRate[cell]);
                }
            }
        }

        return landUpliftSum;
    }

    double MaxAbsHeight(std::span<const float> height,
                        std::span<const float> start,
                        std::span<const float> sediment) noexcept
    {
        using math::DoubleVector;

        DoubleVector lanes = DoubleVector::Zero();

        for (size_t i = 0u; i < height.size(); i += 4u)
        {
            const size_t first = std::min(i, height.size() - 4u);
            const DoubleVector sedimentH = DoubleVector::LoadFloat(sediment.data() + first);
            const DoubleVector startH = DoubleVector::LoadFloat(start.data() + first) + sedimentH;
            // Max(other) returns this when other is not larger, as std::max(lanes, value) does
            lanes = DoubleVector::LoadFloat(height.data() + first).Abs().Max(lanes);
            lanes = startH.Abs().Max(lanes);
        }

        double result = lanes.HorizontalMax();

        return result;
    }

    void DestroyBuffers(ResourceContext& resources, const SimBuffers& bufs)
    {
        const GraphicsResource handles[]
        {
            bufs.Uniforms,
            bufs.StrataModel,
            bufs.StrataIndex,
            bufs.RockStructure,
            bufs.UpliftRate,
            bufs.SedSupply,
            bufs.AnchorU.Handle,
            bufs.LakeWater.Handle,
            bufs.LakeState.Handle,
            bufs.LakeRecv.Handle,
            bufs.LakeLoss.Handle,
            bufs.LakeEpoch.Handle,
            bufs.BareWater.Handle,
            bufs.LakeSed,
            bufs.LakeFill.Handle,
            bufs.KMult,
            bufs.Precip,
            bufs.PrecipBase.Handle,
            bufs.OceanBase,
            bufs.EdgeInflow.Handle,
            bufs.IceInflow.Handle,
            bufs.CoarseRefH,
            bufs.BedrockH,
            bufs.SedimentH,
            bufs.IceH,
            bufs.WearH,
            bufs.RockRise,
            bufs.CoverThickness,
            bufs.RockDepth,
            bufs.RockCracks,
            bufs.LavaFlux.Handle,
            bufs.Lava,
            bufs.SedProvenance,
            bufs.TransportDist,
            bufs.WaterH,
            bufs.DrainArea,
            bufs.MfdWeights,
            bufs.IceFlux,
            bufs.IceMfdWeights,
            bufs.SedFlux,
            bufs.RockLayer,
            bufs.StepState,
            bufs.StepStateOut.Handle,
            bufs.BedrockOut.Handle,
            bufs.SedimentOut.Handle,
            bufs.OceanBaseOut.Handle,
            bufs.LakeSedOut.Handle,
            bufs.IceOut.Handle,
            bufs.PrecipOut.Handle,
            bufs.RockLayerOut.Handle,
            bufs.UpliftOut.Handle,
            bufs.AmpUniforms,
            bufs.AmpBandStrength,
            bufs.AmpFoldGrowth,
            bufs.AmpBasinFill,
            bufs.Readback,
            bufs.AuditPrev,
            bufs.AuditPartial,
            bufs.AuditLedger,
            bufs.AuditReadback,
        };

        planet::erosion::DestroyHandles(resources, handles);
    }
}
