#include "ErosionLevel.hpp"
#include "ErosionAmplifyPrep.hpp"
#include "ErosionCascade.hpp"
#include "ErosionFlood.hpp"
#include "ErosionCascadeGpu.hpp"
#include "ErosionGpu.hpp"
#include "ErosionGraph.hpp"
#include "ErosionIo.hpp"
#include "ErosionLakes.hpp"
#include "ErosionLedger.hpp"
#include "ErosionTypes.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoomGraph.hpp"
#include "ResourceContext.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "geo/Strata.hpp"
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
#include <vector>

namespace
{
    struct SimBuffers
    {
        GraphicsResource Uniforms;
        GraphicsResource StrataModel;
        GraphicsResource UpliftRate;
        GraphicsResource SedSupply;
        GraphicsResource AnchorU;
        GraphicsResource LakeWater;
        GraphicsResource LakeState;
        GraphicsResource LakeRecv;
        GraphicsResource LakeLoss;
        GraphicsResource LakeEpoch;
        GraphicsResource KMult;
        GraphicsResource Precip;
        GraphicsResource PrecipBase;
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
        GraphicsResource MfdWeights;
        GraphicsResource IceFlux;
        GraphicsResource SedFlux;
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
        GraphicsResource AuditPrev;
        GraphicsResource AuditPartial;
        GraphicsResource AuditLedger;
        GraphicsResource AuditReadback;
    };

    // An element of the EdgeInflow buffer: water (m2 of drainage area) and sediment (m3/yr). Negative water closes a border
    // cell (PinnedWater in Drainage.slang).
    struct EdgeFlux
    {
        float WaterM2;
        float SedimentM3Yr;
    };

    void DestroyBuffers(ResourceContext& resources, const SimBuffers& bufs);

    // S1 convergence check of the last step: the residual |Qs_out - (Qs_in + E a) keep| that the deposit pass stored,
    // against the flux, over the cells that carry at least 0.1 % of the largest flux.
    void PrintSedFluxConvergence(std::span<const float> flux, std::span<const float> residual)
    {
        float maxFlux = 0.0f;

        for (const float q : flux)
        {
            maxFlux = std::max(maxFlux, q);
        }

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

    // Block-mean anchoring (erosion README, "Block-mean anchoring"). Every k_AnchorWindowSteps steps the host reads the
    // terrain, takes the land mean height of each block, and sets a U correction per block that brings it to the coarse
    // level's height at the end of the next window, and cancels the drift that it measured in the last window
    // (deadbeat). Bilinear weights between block centres spread the correction over the cells.
    constexpr float k_FrostKBoost = 1.25f;
    constexpr float k_FrostDiffBoost = 0.60f;
    constexpr float k_FrostTalusCut = 0.15f;
    constexpr int32_t k_AnchorWindowSteps = 25;
    constexpr double k_AnchorMaxRateMYr = 2.0e-3;
    constexpr double k_AnchorFloorWeight = 0.1;

    // Two frames of a coarse path and the weight of the second at a time.
    struct FrameBlend
    {
        size_t Before;
        size_t Next;
        double T;
    };

    FrameBlend BlendAt(std::span<const double> frame_yr, double time_yr)
    {
        const auto nextIt = std::upper_bound(frame_yr.begin(), frame_yr.end(), time_yr);
        const size_t next = std::min(static_cast<size_t>(nextIt - frame_yr.begin()), frame_yr.size() - 1u);
        const size_t before = (next > 0u) ? (next - 1u) : 0u;
        const double gapYr = frame_yr[next] - frame_yr[before];
        const double t = (gapYr > 0.0) ? std::clamp((time_yr - frame_yr[before]) / gapYr, 0.0, 1.0) : 1.0;
        return FrameBlend{ .Before = before, .Next = next, .T = t };
    }

    struct AnchorController
    {
        int32_t Width = 0;
        int32_t Height = 0;
        int32_t BlockCells = 0;
        int32_t BlocksX = 0;
        int32_t BlocksY = 0;
        double PrevYr = 0.0;
        double UpliftScale = 0.0;
        bool HavePrevious = false;
        std::vector<double> PrevMean;
        std::vector<double> Rate;
        std::vector<float> CellU;
        double MaxAbsRate = 0.0;
        double LastMeanError = 0.0;
        double LastRmsError = 0.0;
        int32_t Updates = 0;

        void Init(const planet::erosion::PatchData& patch, double uplift_scale)
        {
            Width = patch.Width;
            Height = patch.Height;
            BlockCells = std::max(patch.AnchorBlockCells, 1);
            BlocksX = (Width + BlockCells - 1) / BlockCells;
            BlocksY = (Height + BlockCells - 1) / BlockCells;
            UpliftScale = uplift_scale;
            PrevMean.assign(static_cast<size_t>(BlocksX * BlocksY), 0.0);
            Rate.assign(static_cast<size_t>(BlocksX * BlocksY), 0.0);
            CellU.assign(static_cast<size_t>(Width) * static_cast<size_t>(Height), 0.0f);
        }

        // Fills CellU with the per-cell U correction to upload, in the units of UpliftRate.
        void Update(const planet::erosion::PatchData& patch,
                    std::span<const float> bed,
                    std::span<const float> sed,
                    double now_yr,
                    double end_yr,
                    float sea_level_m)
        {
            // Land of the coarse level's end: the same cells in every update.
            const std::vector<float>& finalH = patch.AnchorFrameH.back();
            const FrameBlend nowT = BlendAt(patch.AnchorFrameYr, now_yr);
            const FrameBlend endT = BlendAt(patch.AnchorFrameYr, end_yr);
            const auto targetAt = [&](const FrameBlend& at, size_t i) -> double
            {
                return (static_cast<double>(patch.AnchorFrameH[at.Before][i]) * (1.0 - at.T)) +
                       (static_cast<double>(patch.AnchorFrameH[at.Next][i]) * at.T);
            };
            const size_t blockCount = static_cast<size_t>(BlocksX * BlocksY);
            std::vector<double> sum(blockCount, 0.0);
            std::vector<double> targetNow(blockCount, 0.0);
            std::vector<double> targetEnd(blockCount, 0.0);
            std::vector<int32_t> count(blockCount, 0);
            std::vector<double> lowH(blockCount, std::numeric_limits<double>::infinity());
            std::vector<double> highH(blockCount, -std::numeric_limits<double>::infinity());

            for (int32_t y = 1; y + 1 < Height; ++y)
            {
                for (int32_t x = 1; x + 1 < Width; ++x)
                {
                    const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(Width)) + static_cast<size_t>(x);
                    if (patch.OceanBase[i] >= sea_level_m || finalH[i] <= sea_level_m)
                    {
                        continue;
                    }

                    const size_t b = (static_cast<size_t>(y / BlockCells) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x / BlockCells);
                    const double hCell = static_cast<double>(bed[i] + sed[i]);
                    sum[b] += hCell;
                    targetNow[b] += targetAt(nowT, i);
                    targetEnd[b] += targetAt(endT, i);
                    ++count[b];
                    lowH[b] = std::min(lowH[b], hCell);
                    highH[b] = std::max(highH[b], hCell);
                }
            }

            const int32_t minCount = (BlockCells * BlockCells) / 4;
            double errSum = 0.0;
            double errSq = 0.0;
            int32_t used = 0;

            for (size_t b = 0u; b < blockCount; ++b)
            {
                if (count[b] < minCount)
                {
                    Rate[b] = 0.0;
                    PrevMean[b] = 0.0;
                    continue;
                }

                const double cells = static_cast<double>(count[b]);
                const double mean = sum[b] / cells;
                const double e = mean - (targetNow[b] / cells);
                const double drift = HavePrevious ? (((mean - PrevMean[b]) / (now_yr - PrevYr)) - Rate[b]) : 0.0;
                Rate[b] = std::clamp((((targetEnd[b] / cells) - mean) / (end_yr - now_yr)) - drift, -k_AnchorMaxRateMYr, k_AnchorMaxRateMYr);
                PrevMean[b] = mean;
                MaxAbsRate = std::max(MaxAbsRate, std::abs(Rate[b]));
                errSum += e;
                errSq += e * e;
                ++used;
            }

            LastMeanError = (used > 0) ? (errSum / used) : 0.0;
            LastRmsError = (used > 0) ? std::sqrt(errSq / used) : 0.0;
            HavePrevious = true;
            PrevYr = now_yr;
            ++Updates;
            const double toU = (UpliftScale > 0.0) ? (1.0 / UpliftScale) : 0.0;

            // Within a block the correction goes mostly to high ground: weight k_AnchorFloorWeight + (h - low) /
            // (high - low), scaled to a block mean of 1. A uniform correction moved valley floors too and dammed
            // valleys. The block low, span and scale are interpolated between block centres like the rate: taken per
            // block, the weight jumped at block edges and printed the blocks into the terrain as flats and square lakes.
            std::vector<double> norm(blockCount, 0.0);
            for (int32_t y = 1; y + 1 < Height; ++y)
            {
                for (int32_t x = 1; x + 1 < Width; ++x)
                {
                    const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(Width)) + static_cast<size_t>(x);
                    const size_t b = (static_cast<size_t>(y / BlockCells) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x / BlockCells);
                    if (count[b] > 0 && patch.OceanBase[i] < sea_level_m && finalH[i] > sea_level_m)
                    {
                        const double span = std::max(highH[b] - lowH[b], 1.0);
                        norm[b] += k_AnchorFloorWeight + ((static_cast<double>(bed[i] + sed[i]) - lowH[b]) / span);
                    }
                }
            }

            for (size_t b = 0u; b < blockCount; ++b)
            {
                norm[b] = (count[b] > 0) ? (static_cast<double>(count[b]) / norm[b]) : 0.0;
            }

            for (int32_t y = 0; y < Height; ++y)
            {
                const double by = std::clamp(((static_cast<double>(y) + 0.5) / static_cast<double>(BlockCells)) - 0.5, 0.0, static_cast<double>(BlocksY - 1));
                const int32_t y0 = std::min(static_cast<int32_t>(by), BlocksY - 1);
                const int32_t y1 = std::min(y0 + 1, BlocksY - 1);
                const double fy = by - static_cast<double>(y0);
                for (int32_t x = 0; x < Width; ++x)
                {
                    const double bx = std::clamp(((static_cast<double>(x) + 0.5) / static_cast<double>(BlockCells)) - 0.5, 0.0, static_cast<double>(BlocksX - 1));
                    const int32_t x0 = std::min(static_cast<int32_t>(bx), BlocksX - 1);
                    const int32_t x1 = std::min(x0 + 1, BlocksX - 1);
                    const double fx = bx - static_cast<double>(x0);
                    const double r00 = Rate[(static_cast<size_t>(y0) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x0)];
                    const double r10 = Rate[(static_cast<size_t>(y0) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x1)];
                    const double r01 = Rate[(static_cast<size_t>(y1) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x0)];
                    const double r11 = Rate[(static_cast<size_t>(y1) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x1)];
                    const double r = ((1.0 - fy) * (((1.0 - fx) * r00) + (fx * r10))) + (fy * (((1.0 - fx) * r01) + (fx * r11)));
                    const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(Width)) + static_cast<size_t>(x);
                    const std::array<size_t, 4> corner{
                        (static_cast<size_t>(y0) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x0),
                        (static_cast<size_t>(y0) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x1),
                        (static_cast<size_t>(y1) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x0),
                        (static_cast<size_t>(y1) * static_cast<size_t>(BlocksX)) + static_cast<size_t>(x1),
                    };
                    const std::array<double, 4> bw{ (1.0 - fy) * (1.0 - fx), (1.0 - fy) * fx, fy * (1.0 - fx), fy * fx };
                    double wSum = 0.0;
                    double low = 0.0;
                    double span = 0.0;
                    double scale = 0.0;
                    for (size_t k = 0u; k < 4u; ++k)
                    {
                        if (count[corner[k]] > 0)
                        {
                            wSum += bw[k];
                            low += bw[k] * lowH[corner[k]];
                            span += bw[k] * std::max(highH[corner[k]] - lowH[corner[k]], 1.0);
                            scale += bw[k] * norm[corner[k]];
                        }
                    }
                    double weight = 1.0;
                    if (wSum > 1.0e-9)
                    {
                        low /= wSum;
                        span /= wSum;
                        scale /= wSum;
                        weight = scale * std::max(k_AnchorFloorWeight + ((static_cast<double>(bed[i] + sed[i]) - low) / span), k_AnchorFloorWeight);
                    }
                    CellU[i] = static_cast<float>(r * weight * toU);
                }
            }
            }
    };

    void AppendGroundFrame(std::span<const float> bed, std::span<const float> sed, double time_yr, planet::erosion::LevelOutputs& io_state)
    {
        std::vector<float> ground(bed.size(), 0.0f);

        for (size_t i = 0u; i < ground.size(); ++i)
        {
            ground[i] = bed[i] + sed[i];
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
            for (int32_t y = 0; y < patch.Height; ++y)
            {
                for (int32_t x = 0; x < patch.Width; ++x)
                {
                    if ((x == 0) || (y == 0) || (x + 1 == patch.Width) || (y + 1 == patch.Height))
                    {
                        io_u[(static_cast<size_t>(y) * static_cast<size_t>(patch.Width)) + static_cast<size_t>(x)] = 0.0f;
                    }
                }
            }
            return;
        }

        const FrameBlend at = BlendAt(frameYr, end_yr);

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
    // where the coarse level sends no water out.
    void SetEdgeInflow(const planet::erosion::PatchData& patch, double time_yr, std::span<EdgeFlux> io_inflow)
    {
        const FrameBlend at = BlendAt(patch.InflowFrameYr, time_yr);
        const auto valueAt = [&](const std::vector<float>& frames, size_t cells, size_t cell) -> float
        {
            const double before = static_cast<double>(frames[(at.Before * cells) + cell]);
            const double next = static_cast<double>(frames[(at.Next * cells) + cell]);
            return static_cast<float>((before * (1.0 - at.T)) + (next * at.T));
        };

        const size_t inflowCells = patch.InflowCells.size();
        const size_t outletCells = patch.OutletCells.size();

        for (size_t e = 0u; e < inflowCells; ++e)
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
            io_inflow[static_cast<size_t>(patch.OutletCells[e])].WaterM2 = open ? 0.0f : -1.0f;
        }
    }

    // Appends the drainage area, sediment flux and flow directions of the last step to the frames for the next level.
    [[nodiscard]] bool AppendWaterFrame(ResourceContext& resources,
                                        const loom::Graph& graph,
                                        const SimBuffers& bufs,
                                        size_t cell_count,
                                        planet::erosion::LevelOutputs& io_state)
    {
        using planet::erosion::ReadbackBytes;
        std::vector<float>& water = io_state.WaterFrames.emplace_back(cell_count, 0.0f);
        std::vector<float>& sedFlux = io_state.SedFluxFrames.emplace_back(cell_count, 0.0f);
        std::vector<std::array<uint32_t, 2>>& route = io_state.RouteFrames.emplace_back(cell_count);
        return ReadbackBytes(resources, graph, bufs.DrainArea, bufs.Readback, std::as_writable_bytes(std::span{ water })) &&
               ReadbackBytes(resources, graph, bufs.SedFlux, bufs.Readback, std::as_writable_bytes(std::span{ sedFlux })) &&
               ReadbackBytes(resources, graph, bufs.MfdWeights, bufs.Readback, std::as_writable_bytes(std::span{ route }));
    }

    [[nodiscard]] bool WriteHostBuffer(ResourceContext& resources, GraphicsResource dst, std::span<const std::byte> src)
    {
        rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(dst, src.size_bytes(), 0u);

        if (resources.Wait(mapReply, planet::erosion::k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }

        std::memcpy(mapReply.Get(), src.data(), src.size_bytes());
        rhi::OperationFuture unmapReply = resources.UnmapBuffer(dst, src.size_bytes(), 0u);
        return resources.Wait(unmapReply, planet::erosion::k_TimeoutNs) == rhi::FutureState::Complete;
    }

    // S2: reads the rest of the state, solves the lake water balance on the host, and hands the water surface to the
    // warm fill pass of the next step (LakeEpoch = the StepState value that step will have).
    [[nodiscard]] bool UpdateLakes(ResourceContext& resources,
                                   const loom::Graph& graph,
                                   const SimBuffers& bufs,
                                   const planet::erosion::PatchData& patch,
                                   const planet::erosion::RunOptions& options,
                                   const planet::erosion::UniformsHost& uniforms,
                                   std::span<const float> bed,
                                   std::span<const float> sed,
                                   std::span<const float> anchor_u,
                                   std::span<const EdgeFlux> edge_inflow,
                                   planet::erosion::LakeStats& out_stats,
                                   std::vector<float>& out_lake_state,
                                   std::vector<uint8_t>& io_outlet)
    {
        using namespace planet::erosion;
        const size_t n = static_cast<size_t>(patch.Width) * static_cast<size_t>(patch.Height);
        std::vector<float> ice(n, 0.0f);
        std::vector<float> precip(n, 0.0f);
        std::vector<float> oceanBase(n, 0.0f);
        std::vector<uint32_t> rockLayer(n, 0u);
        std::array<uint32_t, 2> stepState{ 0u, 0u };

        // Read back, not patch.UpliftRate: the GPU amplification rewrites the uplift.
        std::vector<float> uplift(n, 0.0f);
        const bool readOk =
            ReadbackBytes(resources, graph, bufs.UpliftRate, bufs.Readback, std::as_writable_bytes(std::span{ uplift })) &&
            ReadbackBytes(resources, graph, bufs.IceH, bufs.Readback, std::as_writable_bytes(std::span{ ice })) &&
            ReadbackBytes(resources, graph, bufs.Precip, bufs.Readback, std::as_writable_bytes(std::span{ precip })) &&
            ReadbackBytes(resources, graph, bufs.OceanBase, bufs.Readback, std::as_writable_bytes(std::span{ oceanBase })) &&
            ReadbackBytes(resources, graph, bufs.RockLayer, bufs.Readback, std::as_writable_bytes(std::span{ rockLayer })) &&
            ReadbackBytes(resources, graph, bufs.StepState, bufs.Readback, std::as_writable_bytes(std::span{ stepState }));

        if (!readOk)
        {
            return false;
        }

        // The GPU's sea level of this step (ErosionStepAdvanceCS), so the seeds match IsOceanCell cell for cell.
        const float seaM = std::bit_cast<float>(stepState[1]);
        std::vector<float> ground(n, 0.0f);
        std::vector<uint8_t> isSeed(n, 0u);
        std::vector<float> source(n, 0.0f);

        for (int32_t y = 0; y < patch.Height; ++y)
        {
            for (int32_t x = 0; x < patch.Width; ++x)
            {
                const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(patch.Width)) + static_cast<size_t>(x);
                const bool border = (x == 0) || (y == 0) || (x + 1 == patch.Width) || (y + 1 == patch.Height);
                isSeed[i] = (border || (oceanBase[i] < seaM)) ? 1u : 0u;
                // The ground the next step's fill sees: ErosionUpliftCS in the same float arithmetic. At 15 kyr a step
                // uplift is many meters, so lakes solved on the old ground come out tilted.
                float nextBed = bed[i];
                float nextSed = sed[i];

                if (isSeed[i] == 0u)
                {
                    nextBed += (uplift[i] + anchor_u[i]) * uniforms.UpliftScale * uniforms.DtYr;
                    nextSed += patch.SedSupply[i] * uniforms.UpliftScale * uniforms.DtYr;
                }
                else if (border && !(oceanBase[i] < seaM))
                {
                    nextBed += anchor_u[i] * uniforms.UpliftScale * uniforms.DtYr;
                }

                const bool closed = !(oceanBase[i] < seaM) && (edge_inflow[i].WaterM2 < 0.0f);
                ground[i] = closed ? k_BorderWallM : (nextBed + nextSed + ice[i]);
                source[i] = (uniforms.CellAreaM2 * precip[i] * uniforms.PrecipScale) + std::max(edge_inflow[i].WaterM2, 0.0f);
            }
        }

        const LakeInputs in{
            .Width = patch.Width,
            .Height = patch.Height,
            .GroundH = ground,
            .SedimentH = sed,
            .IceH = ice,
            .IsSeed = isSeed,
            .WaterSource = source,
            .RockLayer = rockLayer,
            .Strata = patch.HasStrata ? &patch.StrataGpu : nullptr,
            .PrevOutlet = io_outlet,
        };
        const LakeParams params{
            .EvapM0 = options.LakeEvapM,
            .SeepScale = options.LakeSeepScale,
            .SeaLevelTempC = static_cast<double>(uniforms.SeaLevelTempC),
            .SeaLevelM = seaM,
            .CellAreaM2 = patch.DxM * patch.DxM,
            .FillEpsM = uniforms.FillEpsM,
        };
        std::vector<float> water(n, 0.0f);
        std::vector<float>& state = out_lake_state;
        state.assign(n, 0.0f);
        std::vector<uint8_t> outlet(n, 0u);
        std::vector<int32_t> receiver(n, -1);
        std::vector<float> loss(n, 0.0f);
        const LakeOutputs out{ .Water = water, .State = state, .Outlet = outlet, .Receiver = receiver, .Loss = loss };
        out_stats = SolveLakes(in, params, out);
        io_outlet = std::move(outlet);
        const std::array<uint32_t, 1> epoch{ stepState[0] + 1u };

        return WriteHostBuffer(resources, bufs.LakeWater, std::as_bytes(std::span{ water })) &&
               WriteHostBuffer(resources, bufs.LakeState, std::as_bytes(std::span{ state })) &&
               WriteHostBuffer(resources, bufs.LakeRecv, std::as_bytes(std::span{ receiver })) &&
               WriteHostBuffer(resources, bufs.LakeLoss, std::as_bytes(std::span{ loss })) &&
               WriteHostBuffer(resources, bufs.LakeEpoch, std::as_bytes(std::span{ epoch }));
    }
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

        double maxDiffusivity = options.BaseDiffusivity;

        if (patch.HasStrata)
        {
            const uint32_t layerCount = std::min(patch.StrataGpu.Counts[1], geo::k_StrataMaxLayers);
            const uint32_t totalLayers = layerCount + ((patch.StrataGpu.Counts[2] != 0u) ? 1u : 0u);

            for (uint32_t i = 0u; i < totalLayers; ++i)
            {
                // Rock[3] multiplies the base diffusivity in ErosionStrataCS; frost multiplies it by up to 1 + DiffBoost.
                maxDiffusivity = std::max(maxDiffusivity, (1.0 + static_cast<double>(k_FrostDiffBoost)) * options.BaseDiffusivity * static_cast<double>(patch.StrataGpu.Layers[i].Rock[3]));
            }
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
        std::vector<VolcanoSiteHost> volcanoSites;
        int32_t stratoCount = 0;
        int32_t scoriaCount = 0;

        const bool layerUplift = (options.LayerMask & k_LayerUplift) != 0u;
        const bool layerFluvial = (options.LayerMask & k_LayerFluvial) != 0u;
        const bool layerDiffuse = (options.LayerMask & k_LayerDiffuse) != 0u;
        const bool layerTalus = (options.LayerMask & k_LayerTalus) != 0u;
        const bool layerLateral = (options.LayerMask & k_LayerLateral) != 0u;
        const bool layerCoastal = (options.LayerMask & k_LayerCoastal) != 0u;
        const bool layerGlacial = (options.LayerMask & k_LayerGlacial) != 0u;
        const bool layerOrographic = (options.LayerMask & k_LayerOrographic) != 0u;
        const bool layerAmplify = (options.LayerMask & k_LayerAmplify) != 0u;

        const bool enableAmplify = options.GpuAmplify && layerAmplify;
        const bool enableOrographic = (options.OrographicStrength > 0.0) && layerOrographic;

        if (enableAmplify)
        {
            PrepareAmplifyInputs(options, patch, ampUniforms, volcanoSites, stratoCount, scoriaCount);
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
            .VolcanoSiteCount = static_cast<int32_t>(volcanoSites.size()),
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
            .FrostKBoost = k_FrostKBoost,
            .FrostDiffBoost = k_FrostDiffBoost,
            .FrostTalusCut = k_FrostTalusCut,
            .LakeTrap = options.LakeTrap ? 1.0f : 0.0f,
        };

        if (options.PerturbM > 0.0 &&
            !RunGpuPerturbation(boot, uniforms, patch, options.PerturbM, options.SeaLevelOffsetM, sigma_perturb_px, perturb_octaves))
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

        std::vector<EdgeFlux> edgeInflow(static_cast<size_t>(cellCount), EdgeFlux{ 0.0f, 0.0f });

        for (size_t i = 0u; i < edgeInflow.size(); ++i)
        {
            edgeInflow[i].WaterM2 = patch.EdgeInflow[i];
        }

        if (!patch.InflowCells.empty())
        {
            SetEdgeInflow(patch, 0.0, edgeInflow);
        }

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

            // The fill gradient is eps per cell step. Under about 4 ulp of the highest ground, float adds round it to
            // whole ulps or to zero, and the fill leaves flats.
            const auto [lowIt, highIt] = std::minmax_element(groundH.begin(), groundH.end());
            const float maxGroundH = std::max({ std::abs(*lowIt), std::abs(*highIt), 1.0f });
            const float groundUlp = std::nextafter(maxGroundH, std::numeric_limits<float>::infinity()) - maxGroundH;

            if (eps < 4.0f * groundUlp)
            {
                std::cerr << std::format("PlanetErosionPatch: warning: FillEpsM {:.3g} m is under 4 ulp ({:.3g} m) of the highest ground "
                                         "({:.0f} m); the fill can leave flats\n",
                                         eps, 4.0f * groundUlp, maxGroundH);
            }

            for (size_t i = 0u; i < groundH.size(); ++i)
            {
                const bool isLand = !(patch.MarineSpillH[i] < seaStart);
                groundH[i] = (isLand && (edgeInflow[i].WaterM2 < 0.0f)) ? k_BorderWallM : groundH[i];
            }

            PriorityFlood<float>(patch.Width, patch.Height, groundH, groundH, isSeed, eps, initWater);
        }

        for (size_t i = 0u; i < static_cast<size_t>(cellCount); ++i)
        {

            // Land by the same rule as the seeds above and IsOceanCell: the sea at step 0 is below MarineSpillH.
            if (!(patch.MarineSpillH[i] < static_cast<float>(options.SeaLevelOffsetM)))
            {
                initArea[i] = (uniforms.CellAreaM2 * patch.Precip[i] * uniforms.PrecipScale) + patch.EdgeInflow[i];
            }
        }

        SimBuffers bufs{};
        const std::vector<float> anchorZero(static_cast<size_t>(cellCount), 0.0f);
        const std::vector<int32_t> noLakeRecv(static_cast<size_t>(cellCount), -1);
        const std::vector<std::array<uint32_t, 2>> noRoute(static_cast<size_t>(cellCount), std::array<uint32_t, 2>{ 0u, 0u });
        const std::array<uint32_t, 1> k_NoLakeEpoch{ 0xFFFFFFFFu };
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
            CreateAndSupplyBufferBytes(resources, *graph, Keys::SedSupply,
                                       std::as_bytes(std::span{ patch.SedSupply }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.SedSupply", bufs.SedSupply) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::AnchorU,
                                       std::as_bytes(std::span{ anchorZero }),
                                       k_GpuUav, ResourceDomain::CPUToGPU, "Erosion.AnchorU", bufs.AnchorU) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::LakeWater,
                                       std::as_bytes(std::span{ anchorZero }),
                                       k_GpuUav, ResourceDomain::CPUToGPU, "Erosion.LakeWater", bufs.LakeWater) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::LakeState,
                                       std::as_bytes(std::span{ anchorZero }),
                                       k_GpuUav, ResourceDomain::CPUToGPU, "Erosion.LakeState", bufs.LakeState) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::LakeRecv,
                                       std::as_bytes(std::span{ noLakeRecv }),
                                       k_GpuUav, ResourceDomain::CPUToGPU, "Erosion.LakeRecv", bufs.LakeRecv) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::LakeLoss,
                                       std::as_bytes(std::span{ anchorZero }),
                                       k_GpuUav, ResourceDomain::CPUToGPU, "Erosion.LakeLoss", bufs.LakeLoss) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::LakeEpoch,
                                       std::as_bytes(std::span{ k_NoLakeEpoch }),
                                       k_GpuUav, ResourceDomain::CPUToGPU, "Erosion.LakeEpoch", bufs.LakeEpoch) &&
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
                                       std::as_bytes(std::span{ edgeInflow }),
                                       k_GpuUav, ResourceDomain::CPUToGPU, "Erosion.EdgeInflow", bufs.EdgeInflow) &&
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
            CreateAndSupplyBufferBytes(resources, *graph, Keys::MfdWeights,
                                       std::as_bytes(std::span{ noRoute }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.MfdWeights", bufs.MfdWeights) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::IceFlux,
                                       std::as_bytes(std::span{ zeroFloats }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.IceFlux", bufs.IceFlux) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::SedFlux,
                                       std::as_bytes(std::span{ zeroFloats }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.SedFlux", bufs.SedFlux) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::RockLayer,
                                       std::as_bytes(std::span{ zeroUints }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.RockLayer", bufs.RockLayer) &&
            CreateAndSupplyBufferBytes(resources, *graph, Keys::StepState,
                                       std::as_bytes(std::span{ zeroStep }),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.StepState", bufs.StepState) &&
            CreateReadbackBuffer(resources, static_cast<uint64_t>(cellCount) * sizeof(std::array<uint32_t, 2>), "Erosion.Readback", bufs.Readback);

        bool ampUploaded = true;

        if (uploaded && enableAmplify)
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

        bool oroUploaded = true;

        if (uploaded && enableOrographic)
        {
            oroUploaded = CreateAndSupplyBufferBytes(
                resources, *graph, Keys::PrecipBase,
                std::as_bytes(std::span{ patch.Precip }),
                k_GpuUav, ResourceDomain::GPUOnly, "Erosion.PrecipBase", bufs.PrecipBase);
        }

        // --audit: the snapshot starts at the uploaded state, so the amplify pre-pass and step 1 compare against it.
        bool auditUploaded = true;
        double initialLandUSum = 0.0;
        std::vector<float> auditLedger;

        if (uploaded && options.Audit)
        {
            std::vector<float> prev(static_cast<size_t>(cellCount) * 4u, 0.0f);
            const float seaStart = static_cast<float>(options.SeaLevelOffsetM);

            for (int32_t y = 0; y < patch.Height; ++y)
            {
                for (int32_t x = 0; x < patch.Width; ++x)
                {
                    const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(patch.Width)) + static_cast<size_t>(x);
                    const bool border = (x == 0) || (y == 0) || (x + 1 == patch.Width) || (y + 1 == patch.Height);
                    prev[(i * 4u) + 0u] = patch.StartH[i];
                    prev[(i * 4u) + 1u] = patch.InitialSediment[i];

                    if (!border && !(patch.MarineSpillH[i] < seaStart))
                    {
                        initialLandUSum += static_cast<double>(patch.UpliftRate[i]);
                    }
                }
            }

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
            std::cout << std::format(
                "PlanetErosionPatch: GPU amplify ({} strato, {} scoria) submitted in {:.2f} ms\n",
                stratoCount,
                scoriaCount,
                ampMs);
        }

        const bool anchoring = !patch.AnchorFrameYr.empty() && (uniforms.UpliftScale > 0.0f);
        const bool edgeFollowing = !patch.EdgeFrameYr.empty() && (uniforms.UpliftScale > 0.0f);
        // What the AnchorU buffer holds: the anchor's correction inside, the edge path on the border.
        std::vector<float> hostU(static_cast<size_t>(cellCount), 0.0f);
        AnchorController anchor{};
        std::vector<float> anchorBed(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> anchorSed(static_cast<size_t>(cellCount), 0.0f);
        LakeStats lakeStats{};
        std::vector<float> lakeState;
        std::vector<uint8_t> lakeOutlet(static_cast<size_t>(cellCount), 0u);

        if (anchoring)
        {
            anchor.Init(patch, static_cast<double>(uniforms.UpliftScale));
        }

        out_state.GroundFrameYr.clear();
        out_state.GroundFrames.clear();
        out_state.WaterFrames.clear();
        out_state.SedFluxFrames.clear();
        out_state.RouteFrames.clear();
        const auto t0 = std::chrono::steady_clock::now();

        for (int32_t step = 0; step < options.Steps; ++step)
        {
            const bool refreshOro = enableOrographic &&
                ((step == 0) || (options.OrographicPeriod > 0 && (step % options.OrographicPeriod) == 0));

            if (refreshOro && !TickPassGroup(*graph, resources, Keys::OrographicGroup))
            {
                graph.reset();
                DestroyBuffers(resources, bufs);
                return false;
            }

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
            const bool hostUNow = (anchoring || edgeFollowing) && windowEnd;
            const bool recordNow = (options.RecordFromStep > 0) && (step + 1 < options.Steps) &&
                                   ((step + 1 == options.RecordFromStep) || (windowEnd && (step + 1 > options.RecordFromStep)));
            const bool lakesNow = options.Lakes && (step + 1 < options.Steps) &&
                                  ((step == 0) || (((step + 1) % options.LakeEvery) == 0));

            const bool inflowNow = !patch.InflowCells.empty() && windowEnd;

            if (hostUNow || inflowNow || recordNow || lakesNow)
            {
                const bool stateOk =
                    ReadbackBytes(resources, *graph, bufs.BedrockH, bufs.Readback, std::as_writable_bytes(std::span{ anchorBed })) &&
                    ReadbackBytes(resources, *graph, bufs.SedimentH, bufs.Readback, std::as_writable_bytes(std::span{ anchorSed }));

                if (!stateOk)
                {
                    std::cerr << "PlanetErosionPatch: window readback failed\n";
                    graph.reset();
                    DestroyBuffers(resources, bufs);
                    return false;
                }
            }

            if (recordNow)
            {
                AppendGroundFrame(anchorBed, anchorSed, static_cast<double>(step + 1) * options.DtYr, out_state);

                if (!AppendWaterFrame(resources, *graph, bufs, static_cast<size_t>(cellCount), out_state))
                {
                    std::cerr << "PlanetErosionPatch: water readback failed\n";
                    graph.reset();
                    DestroyBuffers(resources, bufs);
                    return false;
                }
            }

            // The correction set now holds until the next window.
            const int32_t nextWindow = std::min((((step + 1) / k_AnchorWindowSteps) + 1) * k_AnchorWindowSteps, options.Steps);
            const double nowYr = static_cast<double>(step + 1) * options.DtYr;
            const double windowEndYr = static_cast<double>(nextWindow) * options.DtYr;

            if (anchorNow)
            {
                anchor.Update(patch, anchorBed, anchorSed, nowYr, windowEndYr, static_cast<float>(options.SeaLevelOffsetM));
                hostU = anchor.CellU;
            }

            if (hostUNow)
            {
                SetEdgeUplift(patch, anchorBed, anchorSed, nowYr, windowEndYr, static_cast<double>(uniforms.UpliftScale), hostU);

                if (!WriteHostBuffer(resources, bufs.AnchorU, std::as_bytes(std::span{ hostU })))
                {
                    std::cerr << "PlanetErosionPatch: anchor upload failed\n";
                    graph.reset();
                    DestroyBuffers(resources, bufs);
                    return false;
                }
            }

            if (inflowNow)
            {
                SetEdgeInflow(patch, 0.5 * (nowYr + windowEndYr), edgeInflow);

                if (!WriteHostBuffer(resources, bufs.EdgeInflow, std::as_bytes(std::span{ edgeInflow })))
                {
                    std::cerr << "PlanetErosionPatch: border water upload failed\n";
                    graph.reset();
                    DestroyBuffers(resources, bufs);
                    return false;
                }
            }

            // After the anchor, so the lakes see the uplift that the next step applies.
            if (lakesNow && !UpdateLakes(resources, *graph, bufs, patch, options, uniforms, anchorBed, anchorSed, hostU, edgeInflow,
                                         lakeStats, lakeState, lakeOutlet))
            {
                std::cerr << "PlanetErosionPatch: lake update failed\n";
                graph.reset();
                DestroyBuffers(resources, bufs);
                return false;
            }
        }

        if (options.Lakes)
        {
            std::cout << std::format(
                "PlanetErosionPatch: lakes (last update) {} depressions: {} open ({} cells), {} closed ({} cells, deepest {:.1f} m), {} dry\n",
                lakeStats.Depressions, lakeStats.OpenLakes, lakeStats.OpenCells, lakeStats.ClosedLakes, lakeStats.ClosedCells,
                lakeStats.MaxClosedDepthM, lakeStats.DryBasins);
        }

        if (anchoring)
        {
            std::cout << std::format(
                "PlanetErosionPatch: anchor {}x{} blocks of {} cells, {} updates, last block error mean {:+.1f} m rms {:.1f} m, max |dU| {:.3f} mm/yr\n",
                anchor.BlocksX, anchor.BlocksY, anchor.BlockCells, anchor.Updates, anchor.LastMeanError, anchor.LastRmsError,
                anchor.MaxAbsRate * 1.0e3);
        }

        out_state.BedrockH.assign(static_cast<size_t>(cellCount), 0.0f);
        out_state.SedimentH.assign(static_cast<size_t>(cellCount), 0.0f);
        out_state.DrainArea.assign(static_cast<size_t>(cellCount), 0.0f);
        out_state.WearH.assign(static_cast<size_t>(cellCount), 0.0f);
        out_state.RockLayer.assign(static_cast<size_t>(cellCount), 0u);

        std::vector<float> iceOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> iceFluxOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> waterOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> oceanBaseOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> precipOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> sedFluxOut(static_cast<size_t>(cellCount), 0.0f);
        std::vector<float> sedResidualOut(static_cast<size_t>(cellCount), 0.0f);

        const bool readOk =
            ((options.RecordFromStep <= 0) || AppendWaterFrame(resources, *graph, bufs, static_cast<size_t>(cellCount), out_state)) &&
            ReadbackBytes(resources, *graph, bufs.BedrockH, bufs.Readback, std::as_writable_bytes(std::span{ out_state.BedrockH })) &&
            ReadbackBytes(resources, *graph, bufs.SedimentH, bufs.Readback, std::as_writable_bytes(std::span{ out_state.SedimentH })) &&
            ReadbackBytes(resources, *graph, bufs.IceH, bufs.Readback, std::as_writable_bytes(std::span{ iceOut })) &&
            ReadbackBytes(resources, *graph, bufs.IceFlux, bufs.Readback, std::as_writable_bytes(std::span{ iceFluxOut })) &&
            ReadbackBytes(resources, *graph, bufs.WaterH, bufs.Readback, std::as_writable_bytes(std::span{ waterOut })) &&
            ReadbackBytes(resources, *graph, bufs.OceanBase, bufs.Readback, std::as_writable_bytes(std::span{ oceanBaseOut })) &&
            ReadbackBytes(resources, *graph, bufs.DrainArea, bufs.Readback, std::as_writable_bytes(std::span{ out_state.DrainArea })) &&
            ReadbackBytes(resources, *graph, bufs.WearH, bufs.Readback, std::as_writable_bytes(std::span{ out_state.WearH })) &&
            ReadbackBytes(resources, *graph, bufs.RockLayer, bufs.Readback, std::as_writable_bytes(std::span{ out_state.RockLayer })) &&
            (!enableOrographic || ReadbackBytes(resources, *graph, bufs.Precip, bufs.Readback, std::as_writable_bytes(std::span{ precipOut }))) &&
            (!graphCfg.EnableTransport ||
             (ReadbackBytes(resources, *graph, bufs.SedFlux, bufs.Readback, std::as_writable_bytes(std::span{ sedFluxOut })) &&
              ReadbackBytes(resources, *graph, bufs.TransportDist, bufs.Readback, std::as_writable_bytes(std::span{ sedResidualOut }))));

        if (readOk && graphCfg.EnableTransport)
        {
            PrintSedFluxConvergence(sedFluxOut, sedResidualOut);
        }

        const bool auditReadOk = !options.Audit ||
            ReadbackBytes(resources, *graph, bufs.AuditLedger, bufs.AuditReadback, std::as_writable_bytes(std::span{ auditLedger }));

        if (readOk && enableOrographic)
        {
            out_state.PrecipEff = precipOut;
        }
        else
        {
            out_state.PrecipEff.clear();
        }

        if (readOk && (options.RecordFromStep > 0))
        {
            AppendGroundFrame(out_state.BedrockH, out_state.SedimentH, static_cast<double>(options.Steps) * options.DtYr, out_state);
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

            PriorityFlood<float>(patch.Width, patch.Height, heightOut, seedHeights, isSeed, 0.0f, spillHeights);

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

        bool wroteInflow = true;

        if (!patch.InflowCells.empty())
        {
            std::vector<float> inflowWater(static_cast<size_t>(cellCount), 0.0f);
            std::vector<float> inflowSediment(static_cast<size_t>(cellCount), 0.0f);

            for (const int32_t cell : patch.InflowCells)
            {
                const size_t i = static_cast<size_t>(cell);
                inflowWater[i] = edgeInflow[i].WaterM2;
                inflowSediment[i] = edgeInflow[i].SedimentM3Yr;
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
            (lakeState.empty() || WriteNpyFloat2D(output_dir / "lake_state.npy", patch.Height, patch.Width, lakeState)) &&
            WriteNpyFloat2D(output_dir / "area_m2.npy", patch.Height, patch.Width, out_state.DrainArea) &&
            wroteInflow &&
            WriteNpyFloat2D(output_dir / "wear_m.npy", patch.Height, patch.Width, out_state.WearH) &&
            WriteNpyUint2D(output_dir / "rock_layer.npy", patch.Height, patch.Width, out_state.RockLayer) &&
            (!enableOrographic || WriteNpyFloat2D(output_dir / "precip_eff.npy", patch.Height, patch.Width, precipOut)) &&
            (!graphCfg.EnableTransport || WriteNpyFloat2D(output_dir / "sed_flux_m3yr.npy", patch.Height, patch.Width, sedFluxOut)) &&
            (patch.OctaveWave.empty() || WriteNpyFloat2D(output_dir / "octave_wave.npy", patch.Height, patch.Width, patch.OctaveWave)) &&
            WriteRunJson(output_dir / "run.json", options, patch, diffuseSubsteps, wallSec);

        if (wroteOk && options.Audit)
        {
            double maxAbsHeightM = 0.0;

            for (size_t i = 0u; i < heightOut.size(); ++i)
            {
                const double startH = static_cast<double>(patch.StartH[i]) + static_cast<double>(patch.InitialSediment[i]);
                maxAbsHeightM = std::max({ maxAbsHeightM, std::abs(static_cast<double>(heightOut[i])), std::abs(startH) });
            }

            CheckAuditLedger(auditLedger, graphCfg, options, patch, initialLandUSum, maxAbsHeightM, output_dir / "audit.json");
        }

        const double meanLand = (landCount > 0) ? (landSum / static_cast<double>(landCount)) : 0.0;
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
            landMax,
            sedMax,
            wearMax);

        graph.reset();
        DestroyBuffers(resources, bufs);
        return wroteOk;
    }
}

namespace
{
    void DestroyBuffers(ResourceContext& resources, const SimBuffers& bufs)
    {
        const GraphicsResource handles[]
        {
            bufs.Uniforms,
            bufs.StrataModel,
            bufs.UpliftRate,
            bufs.SedSupply,
            bufs.AnchorU,
            bufs.LakeWater,
            bufs.LakeState,
            bufs.LakeRecv,
            bufs.LakeLoss,
            bufs.LakeEpoch,
            bufs.KMult,
            bufs.Precip,
            bufs.PrecipBase,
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
            bufs.MfdWeights,
            bufs.IceFlux,
            bufs.SedFlux,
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
            bufs.AuditPrev,
            bufs.AuditPartial,
            bufs.AuditLedger,
            bufs.AuditReadback,
        };

        planet::erosion::DestroyHandles(resources, handles);
    }
}
