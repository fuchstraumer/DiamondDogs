#include "PlanetGraph.hpp"
#include "Iteration.hpp"
#include "TilePacking.hpp"
#include "CommandBuffer.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "Healpix.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "MantlePlumes.hpp"
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "PlanetPresets.hpp"
#include "PlanetProjections.hpp"
#include "PlanetBufferSizes.hpp"
#include "RecordContext.hpp"
#include "ResourceContext.hpp"
#include "ResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiHandle.hpp"
#include "RhiResourceFlags.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibrary.host.hpp"
#include "ShaderLibraryTypes.hpp"
#include "StepState.hpp"
#include "VideoEncodeError.hpp"
#include "VideoEncodeLoom.hpp"
#include "math/MathStorage.hpp"
#include "utility/Delegate.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <numbers>
#include <print>
#include <span>
#include <string_view>
#include <optional>
#include <utility>
#include <vector>

namespace planet_loom
{
    namespace
    {
        namespace shaders = planet_gen_shaders;
        namespace pl = planet_gen_shaders::PlanetLab;

        constexpr uint64_t k_TimeoutNs = 10'000'000'000ull;

        using StepFrameParamsHost = shaders::StepFrameParams<shaders::CookProfile::Spirv, ::lodestone::LayoutRule::Std140>;
        using RenderMapParamsHost = shaders::RenderMapParams<shaders::CookProfile::Spirv, ::lodestone::LayoutRule::Std140>;

        // Zeroed by the init pass. The tile allocator header + free/returned stacks start empty; the page table
        // is not here, because InitTilePageTableCS writes all of it.
        inline constexpr std::array<loom::ResourceKey<loom::Buffer>, 13> PersistentCounters
        {
            BoundaryClass,
            EdgeChainSlot,
            EdgeChainScratch,
            EdgeChainState,
            DockCooldown,
            TileAllocator,
            PairStats,
            PlateStats,
            PlateSlabMemory,
            DiagKillStats,
            QpWorkspace,
            QpWarmState,
            SutureVolumeBank,
        };

        inline constexpr loom::PassKey CountVotesPass{ "Planet.Pass.CountVotes" };
        inline constexpr loom::PassKey SwapToMajorityPass{ "Planet.Pass.SwapToMajority" };
        inline constexpr loom::PassKey ClassifyBoundariesPass{ "Planet.Pass.ClassifyBoundaries" };
        inline constexpr loom::PassKey SmoothBoundaryClassPass{ "Planet.Pass.SmoothBoundaryClass" };
        inline constexpr loom::PassKey EdgeChainInitPass{ "Planet.Pass.EdgeChainInit" };
        inline constexpr loom::PassKey EdgeChainPrepareDispatchPass{ "Planet.Pass.EdgeChainPrepareDispatch" };
        inline constexpr loom::PassKey EdgeChainUnionPass{ "Planet.Pass.EdgeChainUnion" };
        inline constexpr loom::PassKey EdgeChainFlattenCountPass{ "Planet.Pass.EdgeChainFlattenCount" };
        inline constexpr loom::PassKey EdgeChainUnionSmallPass{ "Planet.Pass.EdgeChainUnionSmall" };
        inline constexpr loom::PassKey EdgeChainFlattenListPass{ "Planet.Pass.EdgeChainFlattenList" };
        inline constexpr loom::PassKey EdgeChainSortRootsPass{ "Planet.Pass.EdgeChainSortRoots" };
        inline constexpr loom::PassKey EdgeChainAccumulatePass{ "Planet.Pass.EdgeChainAccumulate" };
        inline constexpr loom::PassKey EdgeChainDecidePass{ "Planet.Pass.EdgeChainDecide" };
        inline constexpr loom::PassKey EdgeChainClearScratchPass{ "Planet.Pass.EdgeChainClearScratch" };
        inline constexpr loom::PassKey EdgeChainWriteSlotsPass{ "Planet.Pass.EdgeChainWriteSlots" };
        inline constexpr loom::PassKey ClassifyGapsPass{ "Planet.Pass.ClassifyGaps" };
        inline constexpr loom::PassKey FillSpreadingGapsPass{ "Planet.Pass.FillSpreadingGaps" };
        inline constexpr loom::PassKey SubductionFrontsPass{ "Planet.Pass.SubductionFronts" };
        inline constexpr loom::PassKey KillSubductedPass{ "Planet.Pass.KillSubducted" };
        inline constexpr loom::PassKey QpClearPass{ "Planet.Pass.QpClear" };
        inline constexpr loom::PassKey BluntSuturesPass{ "Planet.Pass.BluntSutures" };
        inline constexpr loom::PassKey DetectCollisionsPass{ "Planet.Pass.DetectCollisions" };
        inline constexpr loom::PassKey SelectCollisionPairPass{ "Planet.Pass.SelectCollisionPair" };
        inline constexpr loom::PassKey BkeTileInitAndLocalUnionPass{ "Planet.Pass.BkeTileInitAndLocalUnion" };
        inline constexpr loom::PassKey BkeStitchSeamsPass{ "Planet.Pass.BkeStitchSeams" };
        inline constexpr loom::PassKey BkeFlattenPass{ "Planet.Pass.BkeFlatten" };
        inline constexpr loom::PassKey MarkTerraneSeedsPass{ "Planet.Pass.MarkTerraneSeeds" };
        inline constexpr loom::PassKey CountTerranePass{ "Planet.Pass.CountTerrane" };
        inline constexpr loom::PassKey DecideTransferPass{ "Planet.Pass.DecideTransfer" };
        inline constexpr loom::PassKey TransferTerraneDirectPass{ "Planet.Pass.TransferTerraneDirect" };
        inline constexpr loom::PassKey ClearSourceTerranePass{ "Planet.Pass.ClearSourceTerrane" };
        inline constexpr loom::PassKey ComputeSutureCapSpreadPass{ "Planet.Pass.ComputeSutureCapSpread" };
        inline constexpr loom::PassKey NearestSuturePointPass{ "Planet.Pass.NearestSuturePoint" };
        inline constexpr loom::PassKey EscapeHistogramPass{ "Planet.Pass.EscapeHistogram" };
        inline constexpr loom::PassKey EscapePrefixSumPass{ "Planet.Pass.EscapePrefixSum" };
        inline constexpr loom::PassKey ApplyEscapeAndSurgePass{ "Planet.Pass.ApplyEscapeAndSurge" };
        inline constexpr loom::PassKey RefreshOwnersAfterCollisionPass{ "Planet.Pass.RefreshOwnersAfterCollision" };
        inline constexpr loom::PassKey ShardGatePass{ "Planet.Pass.ShardGate" };
        inline constexpr loom::PassKey ShardTileUnionPass{ "Planet.Pass.ShardTileUnion" };
        inline constexpr loom::PassKey ShardStitchSeamsPass{ "Planet.Pass.ShardStitchSeams" };
        inline constexpr loom::PassKey ShardFlattenAndCountPass{ "Planet.Pass.ShardFlattenAndCount" };
        inline constexpr loom::PassKey ShardPickHostsPass{ "Planet.Pass.ShardPickHosts" };
        inline constexpr loom::PassKey ShardFinalizeBatchPass{ "Planet.Pass.ShardFinalizeBatch" };
        inline constexpr loom::PassKey TransferAbsorbedShardPass{ "Planet.Pass.TransferAbsorbedShard" };
        inline constexpr loom::PassKey ClearAbsorbedShardPass{ "Planet.Pass.ClearAbsorbedShard" };
        inline constexpr loom::PassKey RefreshOwnersAfterAbsorbPass{ "Planet.Pass.RefreshOwnersAfterAbsorb" };
        inline constexpr loom::PassKey CountLiveCellsPass{ "Planet.Pass.CountLiveCells" };
        inline constexpr loom::PassKey OffsetLiveCellsPass{ "Planet.Pass.OffsetLiveCells" };
        inline constexpr loom::PassKey ScatterLiveCellsPass{ "Planet.Pass.ScatterLiveCells" };
        inline constexpr loom::PassKey JfaSeedFrontsPass{ "Planet.Pass.JfaSeedFronts" };
        // AddIterated family: "Planet.Pass.JfaStep.0" and up (JfaStepCS, or JfaCoarseStepCS coarse-to-fine)
        inline constexpr loom::PassKey JfaStepPass{ "Planet.Pass.JfaStep" };
        inline constexpr loom::PassKey JfaCoarseSeedPass{ "Planet.Pass.JfaCoarseSeed" };
        inline constexpr loom::PassKey JfaTailPass{ "Planet.Pass.JfaTail" };
        inline constexpr loom::PassKey SumPullPass{ "Planet.Pass.SumPull" };
        inline constexpr loom::PassKey FrontUpliftFromJfaPass{ "Planet.Pass.FrontUpliftFromJfa" };
        inline constexpr loom::PassKey SumSutureBeltWeightPass{ "Planet.Pass.SumSutureBeltWeight" };
        inline constexpr loom::PassKey ApplySutureThickeningPass{ "Planet.Pass.ApplySutureThickening" };
        inline constexpr loom::PassKey ApplyMantlePlumesPass{ "Planet.Pass.ApplyMantlePlumes" };
        // AddIterated family: "Planet.Pass.Erosion.0" and up. Even passes are ErodeReliefCS, odd passes ApplyErosionCS.
        inline constexpr loom::PassKey ErosionPass{ "Planet.Pass.Erosion" };
        inline constexpr loom::PassKey ClearPassiveMarginsPass{ "Planet.Pass.ClearPassiveMargins" };
        inline constexpr loom::PassKey ScanPassiveMarginsPass{ "Planet.Pass.ScanPassiveMargins" };
        inline constexpr loom::PassKey DecideRiftPass{ "Planet.Pass.DecideRift" };
        inline constexpr loom::PassKey SplitPlatePass{ "Planet.Pass.SplitPlate" };
        inline constexpr loom::PassKey RefreshOwnersAfterRiftPass{ "Planet.Pass.RefreshOwnersAfterRift" };
        inline constexpr loom::PassKey QpAccumulatePass{ "Planet.Pass.QpAccumulate" };
        inline constexpr loom::PassKey MovePlatesPass{ "Planet.Pass.MovePlates" };
        inline constexpr loom::PassKey ClearStepCountersPass{ "Planet.Pass.ClearStepCounters" };
        inline constexpr loom::PassKey TelemetryPreUpliftPass{ "Planet.Telemetry.PreUplift" };
        inline constexpr loom::PassKey TelemetryPostUpliftPass{ "Planet.Telemetry.PostUplift" };
        inline constexpr loom::PassKey TelemetryPostPlumesPass{ "Planet.Telemetry.PostPlumes" };
        inline constexpr loom::PassKey TelemetryPostErosionPass{ "Planet.Telemetry.PostErosion" };
        inline constexpr loom::PassKey TelemetryPostRiftPass{ "Planet.Telemetry.PostRift" };
        inline constexpr loom::PassKey TelemetryTileOccupancyPass{ "Planet.Telemetry.TileOccupancy" };
        inline constexpr loom::PassKey TelemetryVolumeSeedPass{ "Planet.Telemetry.VolumeSeed" };
        inline constexpr loom::PassKey TelemetryEdgeChainsPass{ "Planet.Telemetry.EdgeChains" };
        inline constexpr loom::PassKey TelemetryPostClassifyGapsPass{ "Planet.Telemetry.PostClassifyGaps" };
        // One volume cut pass for each ledger line, in the order of k_VolumeLedgerLines
        inline constexpr std::array<loom::PassKey, k_VolumeLedgerLineCount> TelemetryVolumeCutPasses
        {
            loom::PassKey{ "Planet.Telemetry.VolumeCut.BetweenSteps" },
            loom::PassKey{ "Planet.Telemetry.VolumeCut.Spreading" },
            loom::PassKey{ "Planet.Telemetry.VolumeCut.Subduction" },
            loom::PassKey{ "Planet.Telemetry.VolumeCut.Collision" },
            loom::PassKey{ "Planet.Telemetry.VolumeCut.Shards" },
            loom::PassKey{ "Planet.Telemetry.VolumeCut.Uplift" },
            loom::PassKey{ "Planet.Telemetry.VolumeCut.Plumes" },
            loom::PassKey{ "Planet.Telemetry.VolumeCut.Erosion" },
            loom::PassKey{ "Planet.Telemetry.VolumeCut.Rift" },
            loom::PassKey{ "Planet.Telemetry.VolumeCut.Tiles" },
        };

        [[nodiscard]] RenderMapParamsHost PackRenderMapUniform(uint32_t width,
                                                               uint32_t height,
                                                               float time,
                                                               const RenderMapView& view) noexcept;

        void DeclareBuffer(loom::GraphBuilder& graph,
                           loom::ResourceKey<loom::Buffer> key,
                           loom::ResourceLifetime lifetime,
                           planet::BufferExtent extent,
                           planet::StepSize size,
                           loom::CpuAccess cpu = loom::CpuAccess::None);

        [[nodiscard]] bool CreateAndSupplyStorage(loom::Graph& graph,
                                                  ResourceContext& resources,
                                                  loom::ResourceKey<loom::Buffer> key,
                                                  std::span<const std::byte> data,
                                                  GraphicsResource& out_handle);

        [[nodiscard]] bool ResetStorageBuffer(ResourceContext& resources,
                                              const rhi::TransferWait& wait,
                                              bool has_wait,
                                              GraphicsResource handle,
                                              std::string_view name,
                                              std::span<const std::byte> data);

        template<typename T>
        [[nodiscard]] bool CreateAndSupplyUniform(loom::Graph& graph,
                                                  ResourceContext& resources,
                                                  loom::ResourceKey<loom::Buffer> key,
                                                  BufferUsageBits usage,
                                                  const T& value,
                                                  GraphicsResource& out_handle);

        template<typename T>
        [[nodiscard]] bool UpdateUniformBuffer(ResourceContext& resources,
                                               GraphicsResource handle,
                                               std::string_view name,
                                               const T& value);

        void DestroyHandle(ResourceContext& resources, GraphicsResource& handle);

        void DeclareBytes(loom::GraphBuilder& graph,
                          loom::ResourceKey<loom::Buffer> key,
                          loom::ResourceLifetime lifetime,
                          int64_t bytes,
                          loom::CpuAccess cpu)
        {
            graph.Declare(loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = lifetime,
                .Size = loom::SizeSource::Bytes(bytes),
                .Cpu = cpu,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
        }

        void DeclarePersistentBytes(loom::GraphBuilder& graph,
                                    loom::ResourceKey<loom::Buffer> key,
                                    int64_t bytes,
                                    loom::CpuAccess cpu)
        {
            DeclareBytes(graph, key, loom::ResourceLifetime::Persistent, bytes, cpu);
        }

        [[nodiscard]] loom::BufferDeclaration StepBufferDeclaration(loom::ResourceKey<loom::Buffer> key,
                                                                    loom::ResourceLifetime lifetime,
                                                                    planet::BufferExtent extent,
                                                                    planet::StepSize size,
                                                                    loom::CpuAccess cpu)
        {
            const int64_t bytes = static_cast<int64_t>(planet::StepBufferWordCount(extent, size) * sizeof(uint32_t));
            return loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = lifetime,
                .Size = loom::SizeSource::Bytes(bytes),
                .Cpu = cpu,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            };
        }

        void DeclareBuffer(loom::GraphBuilder& graph,
                           loom::ResourceKey<loom::Buffer> key,
                           loom::ResourceLifetime lifetime,
                           planet::BufferExtent extent,
                           planet::StepSize size,
                           loom::CpuAccess cpu)
        {
            graph.Declare(StepBufferDeclaration(key, lifetime, extent, size, cpu));
        }

        bool CreateAndSupplyStorage(loom::Graph& graph,
                                    ResourceContext& resources,
                                    loom::ResourceKey<loom::Buffer> key,
                                    std::span<const std::byte> data,
                                    GraphicsResource& out_handle)
        {
            const RhiBufferResourceData initial{ data, 0u };
            BufferCreateInfo info{};
            info.Domain = ResourceDomain::GPUOnly;
            info.Usage = BufferUsageBits::ComputeShaderUAV |
                         BufferUsageBits::TransferSource |
                         BufferUsageBits::TransferDestination;
            info.Size = data.size();
            info.Name = key.Name;

            rhi::ResourceFuture<GraphicsResource> future = resources.CreateBuffer(info, std::span{ &initial, 1u });

            if (resources.Wait(future, k_TimeoutNs) != rhi::FutureState::Complete)
            {
                std::println(stderr, "PlanetGraphImports: failed to create storage buffer {}", key.Name);
                return false;
            }

            out_handle = future.Get();
            graph.Supply(key, std::move(future));
            return true;
        }

        bool ResetStorageBuffer(ResourceContext& resources,
                                const rhi::TransferWait& wait,
                                bool has_wait,
                                GraphicsResource handle,
                                std::string_view name,
                                std::span<const std::byte> data)
        {
            const RhiBufferResourceData piece{ data, 0u };
            const std::span<const rhi::TransferWait> waits =
                has_wait ? std::span{ &wait, 1u } : std::span<const rhi::TransferWait>{};
            rhi::OperationFuture future = resources.SetBufferData(handle, std::span{ &piece, 1u }, waits);

            if (resources.Wait(future, k_TimeoutNs) != rhi::FutureState::Complete)
            {
                std::println(stderr, "PlanetGraphImports: SetBufferData failed on {}", name);
                return false;
            }

            return true;
        }

        template<typename T>
        bool CreateAndSupplyUniform(loom::Graph& graph,
                                    ResourceContext& resources,
                                    loom::ResourceKey<loom::Buffer> key,
                                    BufferUsageBits usage,
                                    const T& value,
                                    GraphicsResource& out_handle)
        {
            const RhiBufferResourceData initial{ std::as_bytes(std::span{ &value, 1u }), 0u };
            BufferCreateInfo info{};
            info.Domain = ResourceDomain::CPUToGPU;
            info.Usage = usage;
            info.Size = sizeof(T);
            info.Name = key.Name;

            rhi::ResourceFuture<GraphicsResource> future = resources.CreateBuffer(info, std::span{ &initial, 1u });

            if (resources.Wait(future, k_TimeoutNs) != rhi::FutureState::Complete)
            {
                std::println(stderr, "PlanetGraphImports: failed to create uniform buffer {}", key.Name);
                return false;
            }

            out_handle = future.Get();
            graph.Supply(key, std::move(future));
            return true;
        }

        template<typename T>
        bool UpdateUniformBuffer(ResourceContext& resources,
                                 GraphicsResource handle,
                                 std::string_view name,
                                 const T& value)
        {
            rhi::ResourceFuture<void*> mapped = resources.MapBuffer(handle, sizeof(T), 0u);

            if (resources.Wait(mapped, k_TimeoutNs) != rhi::FutureState::Complete)
            {
                std::println(stderr, "PlanetGraphImports: MapBuffer failed on {}", name);
                return false;
            }

            std::memcpy(mapped.Get(), &value, sizeof(T));
            rhi::OperationFuture unmapped = resources.UnmapBuffer(handle, sizeof(T), 0u);

            if (resources.Wait(unmapped, k_TimeoutNs) != rhi::FutureState::Complete)
            {
                std::println(stderr, "PlanetGraphImports: UnmapBuffer failed on {}", name);
                return false;
            }

            return true;
        }

        RenderMapParamsHost PackRenderMapUniform(uint32_t width,
                                                 uint32_t height,
                                                 float time,
                                                 const RenderMapView& view) noexcept
        {
            constexpr float k_DegToRad = std::numbers::pi_v<float> / 180.0f;
            return RenderMapParamsHost
            {
                .Width = width,
                .Height = height,
                .Time = time,
                .Mode = view.Mode,
                .Projection = ProjectionToShaderIndex(view.Projection),
                .CenterLonRad = view.CenterLonDeg * k_DegToRad,
                .CenterLatRad = view.CenterLatDeg * k_DegToRad,
                .Pad0 = 0.0f,
                .CropMinU = view.CropMinU,
                .CropMinV = view.CropMinV,
                .CropMaxU = view.CropMaxU,
                .CropMaxV = view.CropMaxV,
            };
        }

        void DestroyHandle(ResourceContext& resources, GraphicsResource& handle)
        {
            if (!handle)
            {
                return;
            }

            rhi::OperationFuture destroyed = resources.DestroyResource(handle);
            [[maybe_unused]] const rhi::FutureState state = resources.Wait(destroyed, k_TimeoutNs);
            handle = GraphicsResource::Null();
        }
    }

    uint32_t ErosionSubstepSlotsForOrder(uint32_t order) noexcept
    {
        if (order >= 9u)
        {
            return k_MaxErosionSubsteps;
        }

        if (order == 8u)
        {
            return 2u;
        }

        return 1u;
    }

    bool JfaUsesFusedTail(uint32_t order) noexcept
    {
        return order >= k_MinJfaTailOrder;
    }

    uint32_t JfaStepCountForOrder(uint32_t order) noexcept
    {
        const uint32_t clampedOrder = std::clamp(order, 1u, k_MaxJfaSteps - 1u);

        // Coarse-to-fine: JFA+1 at order - 2 (coarseSide/2 .. 1, 1); the tail then runs at full resolution.
        if (JfaUsesFusedTail(clampedOrder))
        {
            return clampedOrder - 1u;
        }

        return clampedOrder + 1u;
    }

    void ZeroCountersRecorder::SetIncludeLiveDisplayBuffers(bool include) noexcept
    {
        includeLiveDisplayBuffers = include;
    }

    void ZeroCountersRecorder::SetIncludeTelemetryBuffers(bool include) noexcept
    {
        includeTelemetryBuffers = include;
    }

    void ZeroCountersRecorder::Record(loom::RecordContext& ctx)
    {
        rhi::CommandBuffer& cmd = ctx.CommandBuffer();

        for (const loom::ResourceKey<loom::Buffer>& key : PersistentCounters)
        {
            cmd.FillBuffer(rhi::BufferHandle{ ctx.BufferOf(key).VkHandle }, 0u, ~0ull, 0u);
        }

        if (includeLiveDisplayBuffers)
        {
            cmd.FillBuffer(rhi::BufferHandle{ ctx.BufferOf(FrontData).VkHandle }, 0u, ~0ull, 0u);
            cmd.FillBuffer(rhi::BufferHandle{ ctx.BufferOf(CellFronts).VkHandle }, 0u, ~0ull, 0u);
        }

        if (includeTelemetryBuffers)
        {
            cmd.FillBuffer(rhi::BufferHandle{ ctx.BufferOf(TelemetryCounters).VkHandle }, 0u, ~0ull, 0u);
            cmd.FillBuffer(rhi::BufferHandle{ ctx.BufferOf(TelemetryTilePrev).VkHandle }, 0u, ~0ull, 0u);
        }
    }

    void TriggerSimulationStep(loom::Graph& graph)
    {
        graph.Trigger(SimulationGroup);
    }

    void TriggerInitialLiveView(loom::Graph& graph)
    {
        graph.Trigger(InitialViewGroup);
    }

    std::vector<video::ConversionRegion> MakeRecordConversionRegions(const PlanetRecordGraphConfig& config,
                                                                     int32_t stream_index)
    {
        std::vector<video::ConversionRegion> regions;

        if (!config.Enabled || stream_index < 0 || stream_index >= k_MaxRecordStreams)
        {
            return regions;
        }

        const int32_t base = stream_index * k_MaxRecordPanels;

        if (!config.Stacked)
        {
            regions.push_back(video::ConversionRegion
            {
                .Source = RecordPanelImages[base + 0],
                .Pass = RecordConvertPasses[base + 0],
                .Params = RecordConvertParams[base + 0],
                .Written = RecordConvertedAnchors[base + 0],
                .SourceX = 0,
                .SourceY = 0,
                .DestinationX = 0,
                .DestinationY = 0,
                .Width = config.MainWidth,
                .Height = config.MainHeight,
                .Encoding = video::SourceEncoding::Encoded,
            });
            return regions;
        }

        regions.reserve(3u);
        regions.push_back(video::ConversionRegion
        {
            .Source = RecordPanelImages[base + 0],
            .Pass = RecordConvertPasses[base + 0],
            .Params = RecordConvertParams[base + 0],
            .Written = RecordConvertedAnchors[base + 0],
            .SourceX = 0,
            .SourceY = 0,
            .DestinationX = 0,
            .DestinationY = 0,
            .Width = config.MainWidth,
            .Height = config.MainHeight,
            .Encoding = video::SourceEncoding::Encoded,
        });
        regions.push_back(video::ConversionRegion
        {
            .Source = RecordPanelImages[base + 1],
            .Pass = RecordConvertPasses[base + 1],
            .Params = RecordConvertParams[base + 1],
            .Written = RecordConvertedAnchors[base + 1],
            .SourceX = 0,
            .SourceY = 0,
            .DestinationX = 0,
            .DestinationY = config.MainHeight,
            .Width = config.PolarSize,
            .Height = config.PolarSize,
            .Encoding = video::SourceEncoding::Encoded,
        });
        regions.push_back(video::ConversionRegion
        {
            .Source = RecordPanelImages[base + 2],
            .Pass = RecordConvertPasses[base + 2],
            .Params = RecordConvertParams[base + 2],
            .Written = RecordConvertedAnchors[base + 2],
            .SourceX = 0,
            .SourceY = 0,
            .DestinationX = config.PolarSize,
            .DestinationY = config.MainHeight,
            .Width = config.PolarSize,
            .Height = config.PolarSize,
            .Encoding = video::SourceEncoding::Encoded,
        });
        return regions;
    }

    void SetRecordPanelParams(loom::Graph& graph,
                              const PlanetRecordGraphConfig& config,
                              int32_t stream_index,
                              float time_my,
                              uint32_t mode,
                              uint32_t single_projection)
    {
        if (!config.Enabled || stream_index < 0 || stream_index >= config.StreamCount)
        {
            return;
        }

        const int32_t base = stream_index * k_MaxRecordPanels;

        if (!config.Stacked)
        {
            const RenderMapPanelParamsHost params
            {
                .width = static_cast<uint32_t>(config.MainWidth),
                .height = static_cast<uint32_t>(config.MainHeight),
                .time = time_my,
                .mode = mode,
                .projection = single_projection,
            };
            graph.Set(RecordPanelParams[base + 0], params);
            return;
        }

        const RenderMapPanelParamsHost mainParams
        {
            .width = static_cast<uint32_t>(config.MainWidth),
            .height = static_cast<uint32_t>(config.MainHeight),
            .time = time_my,
            .mode = mode,
            .projection = ProjectionToShaderIndex(RenderProjection::EqualEarth),
        };
        const RenderMapPanelParamsHost northParams
        {
            .width = static_cast<uint32_t>(config.PolarSize),
            .height = static_cast<uint32_t>(config.PolarSize),
            .time = time_my,
            .mode = mode,
            .projection = ProjectionToShaderIndex(RenderProjection::PolarNorth),
        };
        const RenderMapPanelParamsHost southParams
        {
            .width = static_cast<uint32_t>(config.PolarSize),
            .height = static_cast<uint32_t>(config.PolarSize),
            .time = time_my,
            .mode = mode,
            .projection = ProjectionToShaderIndex(RenderProjection::PolarSouth),
        };
        graph.Set(RecordPanelParams[base + 0], mainParams);
        graph.Set(RecordPanelParams[base + 1], northParams);
        graph.Set(RecordPanelParams[base + 2], southParams);
    }

    int32_t TriggerRecordPasses(loom::Graph& graph, const PlanetRecordGraphConfig& config)
    {
        if (!config.Enabled || config.StreamCount <= 0)
        {
            return 0;
        }

        // The panels are one group. VideoEncode adds the conversion passes outside this sequence, so each is
        // triggered by its key.
        int32_t triggered = graph.Trigger(RecordPanelGroup) ? TriggeredPassCount(graph, RecordPanelGroup) : 0;
        const int32_t panelCount = config.Stacked ? 3 : 1;

        for (int32_t stream = 0; stream < config.StreamCount; ++stream)
        {
            const int32_t base = stream * k_MaxRecordPanels;

            for (int32_t panel = 0; panel < panelCount; ++panel)
            {
                graph.Trigger(RecordConvertPasses[base + panel]);
                ++triggered;
            }
        }

        return triggered;
    }

    int32_t TriggeredPassCount(const loom::Graph& graph, loom::PassGroupKey group) noexcept
    {
        const std::optional<std::span<const int32_t>> passes = graph.Compiled().TriggerSetOf(group.ToRef());

        if (!passes.has_value())
        {
            return 0;
        }

        return static_cast<int32_t>(passes->size());
    }

    void RegisterPlanetGraph(loom::GraphBuilder& graph,
                             const PlanetGraphConfig& config,
                             const PlanetGraphCallbacks& callbacks)
    {
        const uint32_t pointCount = static_cast<uint32_t>(planet::HealpixPixelCount(config.HealpixOrder));
        const planet::StepSize size{ pointCount, config.PlateCount };
        const int32_t points = static_cast<int32_t>(pointCount);
        const int32_t liveThreads = static_cast<int32_t>(planet::LiveGroupCount(size) * planet::k_LiveGroupSize);

        graph.Pin("CRUST_FLAG_BYTES", loom::AxisValue::Boolean(config.UseByteCrustFlags));
        graph.Pin("SUBGROUP_CAP", loom::AxisValue::Unsigned(config.SubgroupCap));

        // Imported uniform buffers
        graph.Import(loom::BufferImportDeclaration{ .Key = PlanetConfig, .ByteSize = static_cast<int64_t>(sizeof(PlanetConfigParamsHost)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = StepFrame, .ByteSize = static_cast<int64_t>(sizeof(StepFrameParamsHost)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = PlumeConstants, .ByteSize = static_cast<int64_t>(sizeof(PlumeParamsHost)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = RenderMapConstants, .ByteSize = static_cast<int64_t>(sizeof(RenderMapParamsHost)) });

        if (config.LiveMode)
        {
            graph.Import(loom::BufferImportDeclaration{ .Key = PresentConstants, .ByteSize = static_cast<int64_t>(sizeof(PresentMapParamsHost)) });
        }

        // The crust pool is sized in tiles (Stage B: dense-sized; Stage C: 1.6 N sparse pool)
        const planet::TilePoolSize tilePool = planet::ComputeTilePoolSize(pointCount, config.PlateCount, config.SparseTilePool);
        const int64_t poolCells = static_cast<int64_t>(tilePool.PoolTiles) * static_cast<int64_t>(k_TileCells);

        // 7 imported persistent state buffers (including host-packed TilePageTable and PlateMotion)
        const int64_t flagBytes = poolCells * (config.UseByteCrustFlags ? 1 : 4);
        const int64_t stateBytes = poolCells * 16;
        const int64_t motionBytes = static_cast<int64_t>(config.PlateCount) * 5 * 16;
        const int64_t plateVec4Bytes = static_cast<int64_t>(config.PlateCount) * 16;
        const int64_t plateWordBytes = static_cast<int64_t>(config.PlateCount) * 4;
        const int64_t pointIntBytes = static_cast<int64_t>(pointCount) * 4;
        const int64_t wordBytes = static_cast<int64_t>(sizeof(uint32_t));

        graph.Import(loom::BufferImportDeclaration{ .Key = CrustFlags, .ByteSize = flagBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = CrustState, .ByteSize = stateBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = TilePageTable, .ByteSize = static_cast<int64_t>(tilePool.PageEntries) * wordBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PlateMotion, .ByteSize = motionBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PlateRift, .ByteSize = plateVec4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PlateCapSpread, .ByteSize = plateWordBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PreviousPlate, .ByteSize = pointIntBytes });

        // Tile allocator buffer (4-word header + free stack + returned list): Loom owns it, and InitTilePoolCS fills it at startup
        const int64_t allocatorWords = static_cast<int64_t>(k_TileAllocatorWords) + static_cast<int64_t>(tilePool.PoolTiles) * 2;
        DeclarePersistentBytes(graph, TileAllocator, allocatorWords * wordBytes, loom::CpuAccess::Readback);

        // Declared persistent counter buffers
        DeclareBuffer(graph, PairStats, loom::ResourceLifetime::Persistent, planet::BufferExtent::PairStats, size);
        DeclareBuffer(graph, DockCooldown, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesSquared, size);
        DeclareBuffer(graph, PlateStats, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlateStats, size);
        DeclareBuffer(graph, PlateSlabMemory, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesTimes4, size);
        // kept across steps for the hysteresis of the transform dead band; the reference run does not write it
        DeclareBuffer(graph, BoundaryClass, loom::ResourceLifetime::Persistent, planet::BufferExtent::Points, size);

        // Edge chains (EdgeChains.slang): the work buffer is rebuilt each step; the slots, scratch and state persist.
        // The scratch is the header (16), sorted roots (1024), rank slots (1024), accumulators (1024 x 8) and the
        // rank x slot overlap matrix (1024 x 256), in words.
        constexpr int64_t k_EdgeChainScratchWords = 16 + 1024 + 1024 + 1024 * 12 + 1024 * 256;
        constexpr int64_t k_EdgeChainStateWords = 256 * 16;
        DeclareBytes(graph, EdgeChainWork, loom::ResourceLifetime::Frame, pointIntBytes * 3, loom::CpuAccess::None);
        DeclareBuffer(graph, EdgeChainSlot, loom::ResourceLifetime::Persistent, planet::BufferExtent::Points, size);
        DeclarePersistentBytes(graph, EdgeChainScratch, k_EdgeChainScratchWords * wordBytes, loom::CpuAccess::None);
        DeclarePersistentBytes(graph, EdgeChainState, k_EdgeChainStateWords * wordBytes, loom::CpuAccess::None);
        DeclareBytes(graph, EdgeChainBoundaryCells, loom::ResourceLifetime::Frame, pointIntBytes, loom::CpuAccess::None);
        DeclareBytes(graph, EdgeChainDispatch, loom::ResourceLifetime::Frame, 8 * wordBytes, loom::CpuAccess::None);

        const bool interactive = config.LiveMode || config.InteractiveControl;
        const bool persistDisplayBuffers = interactive || config.EnableStateDump || config.Record.Enabled;

        // When interactive or state dumps are enabled, RenderMapCS / pre-subduction stage dumps read
        // Owners/FrontData/CellFronts before subduction fronts (RemoveSubductedCS / SubductionFrontsCS) write them,
        // so keep them persistent.
        const loom::ResourceLifetime displayLifetime =
            persistDisplayBuffers ? loom::ResourceLifetime::Persistent : loom::ResourceLifetime::Frame;

        // Declared scratch / live-persistent buffers
        const loom::CpuAccess frontSnapshotCpu =
            config.EnableFrontSnapshot ? loom::CpuAccess::Readback : loom::CpuAccess::None;
        DeclareBuffer(graph, Owners, displayLifetime, planet::BufferExtent::PointsTimes2, size, loom::CpuAccess::Readback);
        DeclareBuffer(graph, FrontData, displayLifetime, planet::BufferExtent::PointsTimes4, size, frontSnapshotCpu);
        DeclareBuffer(graph, FrontTypes, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);
        DeclareBuffer(graph, CollisionState, loom::ResourceLifetime::Frame, planet::BufferExtent::CollisionState, size, loom::CpuAccess::Readback);
        DeclareBuffer(graph, CollideDispatch, loom::ResourceLifetime::Frame, planet::BufferExtent::CollideDispatch, size);
        DeclareBuffer(graph, BkeState, loom::ResourceLifetime::Frame, planet::BufferExtent::BkeState, size);
        DeclareBuffer(graph, SuturePoints, loom::ResourceLifetime::Frame, planet::BufferExtent::PointsTimes4, size);
        DeclareBuffer(graph, SutureDistance, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);

        DeclareBuffer(graph, GapSource, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);
        DeclareBuffer(graph, BoundaryClassRaw, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);
        DeclareBuffer(graph, ShardCells, loom::ResourceLifetime::Frame, planet::BufferExtent::PointsTimes4, size);
        DeclareBuffer(graph, ShardState, loom::ResourceLifetime::Frame, planet::BufferExtent::ShardState, size);
        DeclareBuffer(graph, ShardDispatch, loom::ResourceLifetime::Frame, planet::BufferExtent::ShardDispatch, size);
        DeclareBuffer(graph, LiveGroupCounts, loom::ResourceLifetime::Frame, planet::BufferExtent::LiveGroups, size);
        DeclareBuffer(graph, LiveDispatch, loom::ResourceLifetime::Frame, planet::BufferExtent::LiveDispatch, size);
        const int64_t liveCellWords = static_cast<int64_t>(planet::k_LiveOffsetHeaderWords) + poolCells;
        DeclareBytes(graph, LiveCell, loom::ResourceLifetime::Frame, liveCellWords * 4, frontSnapshotCpu);
        const loom::PingPong<loom::Buffer> frontJfa = graph.DeclarePingPong(StepBufferDeclaration(
            FrontJfa, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size, loom::CpuAccess::None));
        DeclareBuffer(graph, PositionOct, loom::ResourceLifetime::Persistent, planet::BufferExtent::Points, size);
        DeclareBuffer(graph, JfaTileFlags, loom::ResourceLifetime::Frame, planet::BufferExtent::JfaTiles, size);

        std::optional<loom::PingPong<loom::Buffer>> coarseJfa;

        if (JfaUsesFusedTail(config.HealpixOrder))
        {
            coarseJfa = graph.DeclarePingPong(StepBufferDeclaration(
                CoarseJfa, loom::ResourceLifetime::Frame, planet::BufferExtent::EighthPoints, size, loom::CpuAccess::None));
        }
        DeclareBytes(graph, CellFronts, displayLifetime, poolCells * 8, frontSnapshotCpu);
        DeclareBuffer(graph, RiftJob, loom::ResourceLifetime::Frame, planet::BufferExtent::RiftJob, size, frontSnapshotCpu);
        DeclareBytes(graph, ErodedRelief, loom::ResourceLifetime::Frame, poolCells * 4, loom::CpuAccess::None);

        // diagnostics only: KillSubductedCS, ShardTransfer, TerraneTransfer and MovePlatesCS write them, and the batch loop reads them
        const int64_t diagKillBytes = static_cast<int64_t>(config.PlateCount) * k_DiagCellLossWords * 4 +
                                      static_cast<int64_t>(pointCount) * 4;
        const int64_t diagForceBytes = static_cast<int64_t>(config.PlateCount) * k_DiagPlateForceRows * 16;
        DeclareBytes(graph, DiagKillStats, loom::ResourceLifetime::Persistent, diagKillBytes, loom::CpuAccess::Readback);
        DeclareBytes(graph, DiagPlateForces, loom::ResourceLifetime::Persistent, diagForceBytes, loom::CpuAccess::Readback);
        DeclareBytes(graph, QpWorkspace, loom::ResourceLifetime::Persistent, static_cast<int64_t>(k_QpWorkspaceWordCount) * 4, loom::CpuAccess::None);
        DeclareBytes(graph, QpWarmState, loom::ResourceLifetime::Persistent, static_cast<int64_t>(k_QpWarmStateWordCount) * 4, loom::CpuAccess::Readback);
        DeclareBytes(graph, SutureVolumeBank, loom::ResourceLifetime::Persistent, static_cast<int64_t>(k_SutureVolumeBankWordCount) * 4, loom::CpuAccess::None);

        const bool telemetryEnabled = config.EnableTelemetry;

        if (telemetryEnabled)
        {
            graph.Declare(loom::BufferDeclaration
            {
                .Key = TelemetryCounters,
                .Lifetime = loom::ResourceLifetime::Persistent,
                .Size = loom::SizeSource::Bytes(static_cast<int64_t>(k_TelemetryCounterWordCount) * 4),
                .Cpu = loom::CpuAccess::Readback,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
            graph.Declare(loom::BufferDeclaration
            {
                .Key = TelemetryCellSnap,
                .Lifetime = loom::ResourceLifetime::Frame,
                .Size = loom::SizeSource::Bytes(static_cast<int64_t>(pointCount) * 16),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });

            const int64_t tileWords = static_cast<int64_t>(pointCount / k_TelemetryTileCells16) *
                                      static_cast<int64_t>(config.PlateCount);
            const int64_t poolCellCount = static_cast<int64_t>(tilePool.PoolTiles) * k_TileCells;
            graph.Declare(loom::BufferDeclaration
            {
                .Key = TelemetryVolumeSnap,
                .Lifetime = loom::ResourceLifetime::Persistent,
                .Size = loom::SizeSource::Bytes(poolCellCount * 4),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });

            graph.Declare(loom::BufferDeclaration
            {
                .Key = TelemetryTilePrev,
                .Lifetime = loom::ResourceLifetime::Persistent,
                .Size = loom::SizeSource::Bytes(tileWords * 4),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
        }

        if (config.EnableStateDump)
        {
            graph.Declare(loom::BufferDeclaration
            {
                .Key = HealpixStateDump,
                .Lifetime = loom::ResourceLifetime::Persistent,
                .Size = loom::SizeSource::Bytes(static_cast<int64_t>(pointCount) * static_cast<int64_t>(k_HealpixDumpWordsPerCell) * 4),
                .Cpu = loom::CpuAccess::Readback,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
        }

        // RenderMap output image
        graph.Declare(loom::ImageDeclaration
        {
            .Key = MapOutput,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::RGBA8Unorm,
            .Extent = loom::ExtentSource::Fixed(static_cast<int32_t>(config.MapWidth),
                                                static_cast<int32_t>(config.MapHeight),
                                                1),
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        if (config.Record.Enabled && config.Record.StreamCount > 0)
        {
            const auto declarePanelImage = [&graph](loom::ResourceKey<loom::Image> key, int32_t width, int32_t height)
            {
                graph.Declare(loom::ImageDeclaration
                {
                    .Key = key,
                    .Lifetime = loom::ResourceLifetime::Persistent,
                    .Format = lodestone::TextureFormat::RGBA8Unorm,
                    .Extent = loom::ExtentSource::Fixed(width, height, 1),
                    .Mips = loom::MipSource::One(),
                    .Layers = loom::LayerSource::Fixed(1),
                    .Cpu = loom::CpuAccess::None,
                    .HistoryDepth = 0,
                    .NoHistoryAction = loom::OnNoHistory::Invalid,
                });
            };

            for (int32_t stream = 0; stream < config.Record.StreamCount; ++stream)
            {
                const int32_t base = stream * k_MaxRecordPanels;
                declarePanelImage(RecordPanelImages[base + 0], config.Record.MainWidth, config.Record.MainHeight);

                if (config.Record.Stacked)
                {
                    declarePanelImage(RecordPanelImages[base + 1], config.Record.PolarSize, config.Record.PolarSize);
                    declarePanelImage(RecordPanelImages[base + 2], config.Record.PolarSize, config.Record.PolarSize);
                }
            }
        }

        if (config.LiveMode)
        {
            graph.Import(Screen);
            const loom::OutputFallback fallback = loom::OutputFallback::Clear(0.02f, 0.03f, 0.05f, 1.0f);
            graph.Output(loom::OutputDeclaration{ .Target = Screen, .OnSkip = fallback });

            SamplerCreateInfo mapSampler{};
            mapSampler.MagFilter = ImageFilteringMode::Linear;
            mapSampler.MinFilter = ImageFilteringMode::Linear;
            mapSampler.MipFilter = ImageFilteringMode::Nearest;
            mapSampler.AddressU = SamplerCreateInfo::AddressMode::Repeat;
            mapSampler.AddressV = SamplerCreateInfo::AddressMode::ClampToEdge;
            mapSampler.AddressW = SamplerCreateInfo::AddressMode::ClampToEdge;
            mapSampler.Name = "Planet.MapSampler";
            graph.Declare(loom::SamplerDeclaration{ .Key = MapSampler, .CreateInfo = mapSampler });
        }

        constexpr loom::QueueAffinity k_Queue = loom::QueueAffinity::Graphics;
        const loom::RunPolicy initPolicy = interactive ? loom::RunPolicy::OnTrigger : loom::RunPolicy::Once;
        const loom::RunPolicy simPolicy = interactive ? loom::RunPolicy::OnTrigger : loom::RunPolicy::EveryFrame;
        constexpr std::string_view k_Module = "PlanetLab";

        if (callbacks.ZeroCounters != nullptr)
        {
            callbacks.ZeroCounters->SetIncludeLiveDisplayBuffers(persistDisplayBuffers);
            callbacks.ZeroCounters->SetIncludeTelemetryBuffers(telemetryEnabled);
        }

        const auto buildSequence = [&](loom::SequenceBuilder& seq)
        {
            seq.SetBindPrefix("Planet.");

            // The step-0 view: the init passes, then OwnersCS (which also opens the simulation step)
            loom::PassGroupScope initialView = seq.OpenGroup(InitialViewGroup);

            // 0. Zero persistent counters (plus interactive/dump display and telemetry buffers)
            const auto initPass = [persistDisplayBuffers, telemetryEnabled, &callbacks](loom::RecordBuilder& pass)
            {
                for (const loom::ResourceKey<loom::Buffer>& counter : PersistentCounters)
                {
                    pass.Uses(counter, loom::ResourceAccess::Write, loom::BufferUse::TransferDestination);
                }

                if (persistDisplayBuffers)
                {
                    pass.Uses(FrontData, loom::ResourceAccess::Write, loom::BufferUse::TransferDestination);
                    pass.Uses(CellFronts, loom::ResourceAccess::Write, loom::BufferUse::TransferDestination);
                }

                if (telemetryEnabled)
                {
                    pass.Uses(TelemetryCounters, loom::ResourceAccess::Write, loom::BufferUse::TransferDestination);
                    pass.Uses(TelemetryTilePrev, loom::ResourceAccess::Write, loom::BufferUse::TransferDestination);
                }

                if (callbacks.ZeroCounters != nullptr)
                {
                    pass.Record(Delegate<void(loom::RecordContext&)>::Create<ZeroCountersRecorder, &ZeroCountersRecorder::Record>(callbacks.ZeroCounters));
                }
            };
            seq.AddRecord(InitZeroCountersPass, initPolicy, k_Queue, initPass);

            // 0b. Push unused pool tiles [InitialUsedTiles .. PoolTiles) onto TileAllocator free stack
            const auto buildInitTilePool = [k_Module, tilePool](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::InitTilePoolCS;
                pass.Shader(k_Module, "InitTilePoolCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::TileAllocator, TileAllocator, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(std::max<int32_t>(1, static_cast<int32_t>(tilePool.PoolTiles)), 1, 1);
            };
            seq.AddDispatch(InitTilePoolPass, initPolicy, k_Queue, buildInitTilePool);

            // 0c. Octahedral pixel-centre positions for the JFA candidate tests (positions never change)
            const auto buildPositionOct = [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::BuildPositionOctCS;
                pass.Shader(k_Module, "BuildPositionOctCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::PositionOct, PositionOct, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(points, 1, 1);
            };
            seq.AddDispatch(BuildPositionOctPass, initPolicy, k_Queue, buildPositionOct);

            // 0d. The first crust volume snapshot, so the volume ledger starts at the initial crust
            const int32_t poolCellThreads = static_cast<int32_t>(tilePool.PoolTiles * k_TileCells);

            if (telemetryEnabled)
            {
                const auto buildVolumeSeed = [k_Module, poolCellThreads](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryVolumeSeedCS;
                    pass.Shader(k_Module, "TelemetryVolumeSeedCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::TelemetryVolumeSnap, TelemetryVolumeSnap, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(poolCellThreads, 1, 1);
                };
                seq.AddDispatch(TelemetryVolumeSeedPass, initPolicy, k_Queue, buildVolumeSeed);
            }

            // The 1D HEALPix state dump (planet.dump_state): one pass at the end of the sequence, and one stage pass
            // after each pass that kills, creates or reassigns cells. All are OnTrigger and write the same buffer.
            // Note: stages placed before subduction fronts (after_swap_to_majority, after_fill_gaps) read FrontData
            // from step N-1 because FrontData is Persistent and written in RemoveSubductedCS / SubductionFrontsCS.
            const auto dumpState = [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::DumpHealpixStateCS;
                pass.Shader(k_Module, "DumpHealpixStateCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.DispatchThreads(points, 1, 1);
            };

            const auto addStageDump = [&](loom::PassKey key)
            {
                if (config.EnableStateDump)
                {
                    // A dump runs only when the app triggers it, so it joins no group
                    const loom::GroupPause pause = seq.PauseGroups();
                    seq.AddDispatch(key, loom::RunPolicy::OnTrigger, k_Queue, dumpState);
                }
            };

            // OwnersCS .. ClearStepCountersCS, with the telemetry passes: one simulation step
            loom::PassGroupScope simulation = seq.OpenGroup(SimulationGroup);

            // 1. OwnersCS
            seq.AddDispatch(OwnersPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::OwnersCS;
                pass.Shader(k_Module, "OwnersCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::Owners, Owners, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(points, 1, 1);
            });

            initialView.Close();

            // One cut of the crust volume ledger (telemetry only): the changes since the cut before go to line `line`
            const auto addVolumeCut = [&](uint32_t line, uint32_t addTotals)
            {
                if (!telemetryEnabled)
                {
                    return;
                }

                const auto buildVolumeCut = [k_Module, poolCellThreads, line, addTotals](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryVolumeCutCS;
                    pass.Shader(k_Module, "TelemetryVolumeCutCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.StaticParams(TelemetryVolumeCutParamsHost{ .lineIndex = line, .addTotals = addTotals });
                    pass.DispatchThreads(poolCellThreads, 1, 1);
                };
                seq.AddDispatch(TelemetryVolumeCutPasses[line], simPolicy, k_Queue, buildVolumeCut);
            };

            // Ledger line 0: crust changes between the last cut of the step before and OwnersCS (expected 0)
            addVolumeCut(0u, 0u);

            // 2. CountVotesCS
            seq.AddDispatch(CountVotesPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::CountVotesCS;
                pass.Shader(k_Module, "CountVotesCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.DispatchThreads(points, 1, 1);
            });

            // 3. SwapToMajorityCS
            seq.AddDispatch(SwapToMajorityPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::SwapToMajorityCS;
                pass.Shader(k_Module, "SwapToMajorityCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.DispatchThreads(points, 1, 1);
            });

            addStageDump(DumpAfterSwapToMajorityPass);

            // 4. Gaps: classify boundary motion (spreading, transform, closing), smooth, classify gaps, fill spreading gaps.
            seq.AddDispatch(ClassifyBoundariesPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ClassifyBoundariesCS;
                pass.Shader(k_Module, "ClassifyBoundariesCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchThreads(points, 1, 1);
            });

            seq.AddDispatch(SmoothBoundaryClassPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::SmoothBoundaryClassCS;
                pass.Shader(k_Module, "SmoothBoundaryClassCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchThreads(points, 1, 1);
            });

            // Edge chains (track E2a): chains of boundary cells with IDs and kinds. Only RenderMapCS reads them.
            seq.AddDispatch(EdgeChainInitPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EdgeChainInitCS;
                pass.Shader(k_Module, "EdgeChainInitCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::EdgeChainWork, EdgeChainWork, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::EdgeChainBoundaryCells, EdgeChainBoundaryCells, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(points, 1, 1);
            });

            seq.AddDispatch(EdgeChainPrepareDispatchPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EdgeChainPrepareDispatchCS;
                pass.Shader(k_Module, "EdgeChainPrepareDispatchCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::EdgeChainDispatch, EdgeChainDispatch, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(1, 1, 1);
            });

            seq.AddDispatch(EdgeChainUnionPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EdgeChainUnionCS;
                pass.Shader(k_Module, "EdgeChainUnionCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchIndirect(EdgeChainDispatch, 0);
            });

            seq.AddDispatch(EdgeChainFlattenCountPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EdgeChainFlattenCountCS;
                pass.Shader(k_Module, "EdgeChainFlattenCountCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchIndirect(EdgeChainDispatch, 0);
            });

            seq.AddDispatch(EdgeChainUnionSmallPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EdgeChainUnionSmallCS;
                pass.Shader(k_Module, "EdgeChainUnionSmallCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchIndirect(EdgeChainDispatch, 0);
            });

            seq.AddDispatch(EdgeChainFlattenListPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EdgeChainFlattenListCS;
                pass.Shader(k_Module, "EdgeChainFlattenListCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchIndirect(EdgeChainDispatch, 0);
            });

            seq.AddDispatch(EdgeChainSortRootsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EdgeChainSortRootsCS;
                pass.Shader(k_Module, "EdgeChainSortRootsCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchThreads(256, 1, 1);
            });

            seq.AddDispatch(EdgeChainAccumulatePass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EdgeChainAccumulateCS;
                pass.Shader(k_Module, "EdgeChainAccumulateCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.DispatchIndirect(EdgeChainDispatch, 0);
            });

            seq.AddDispatch(EdgeChainDecidePass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EdgeChainDecideCS;
                pass.Shader(k_Module, "EdgeChainDecideCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchThreads(256, 1, 1);
            });

            seq.AddDispatch(EdgeChainClearScratchPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EdgeChainClearScratchCS;
                pass.Shader(k_Module, "EdgeChainClearScratchCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchIndirect(EdgeChainDispatch, 12);
            });

            if (telemetryEnabled)
            {
                seq.AddDispatch(TelemetryEdgeChainsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryEdgeChainsCS;
                    pass.Shader(k_Module, "TelemetryEdgeChainsCS");
                    pass.BindByName(ep::Bindings);
                    pass.DispatchThreads(1, 1, 1);
                });
            }

            seq.AddDispatch(EdgeChainWriteSlotsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EdgeChainWriteSlotsCS;
                pass.Shader(k_Module, "EdgeChainWriteSlotsCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchThreads(points, 1, 1);
            });

            seq.AddDispatch(ClassifyGapsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ClassifyGapsCS;
                pass.Shader(k_Module, "ClassifyGapsCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.DispatchThreads(points, 1, 1);
            });

            if (telemetryEnabled)
            {
                const auto telemetryPostClassifyGaps = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryPostClassifyGapsCS;
                    pass.Shader(k_Module, "TelemetryPostClassifyGapsCS");
                    pass.BindByName(ep::Bindings);
                    pass.DispatchThreads(points, 1, 1);
                };
                seq.AddDispatch(TelemetryPostClassifyGapsPass, simPolicy, k_Queue, telemetryPostClassifyGaps);
            }

            seq.AddDispatch(FillSpreadingGapsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::FillSpreadingGapsCS;
                pass.Shader(k_Module, "FillSpreadingGapsCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.DispatchThreads(points, 1, 1);
            });

            addVolumeCut(1u, 0u);
            addStageDump(DumpAfterFillGapsPass);

            // 5. Subduction: write fronts first, then kill subducted ocean crust per lattice cell.
            seq.AddDispatch(SubductionFrontsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::SubductionFrontsCS;
                pass.Shader(k_Module, "SubductionFrontsCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlags, CrustFlags, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::FrontTypes, FrontTypes, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(points, 1, 1);
            });

            seq.AddDispatch(KillSubductedPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::KillSubductedCS;
                pass.Shader(k_Module, "KillSubductedCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.DispatchThreads(liveThreads, 1, 1);
            });

            addVolumeCut(2u, 0u);
            addStageDump(DumpAfterRemoveSubductedPass);

            // 5b. Track M1a: clear QP/suture scratch buffers and blunt buried leading continental cells into SutureVolumeBank
            const auto buildQpClear = [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::QpClearCS;
                pass.Shader(k_Module, "QpClearCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchThreads(256, 1, 1);
            };
            seq.AddDispatch(QpClearPass, simPolicy, k_Queue, buildQpClear);

            const auto buildBluntSutures = [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::BluntSuturesCS;
                pass.Shader(k_Module, "BluntSuturesCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.DispatchThreads(liveThreads, 1, 1);
            };
            seq.AddDispatch(BluntSuturesPass, simPolicy, k_Queue, buildBluntSutures);

            // 6. DetectCollisionsCS
            seq.AddDispatch(DetectCollisionsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::DetectCollisionsCS;
                pass.Shader(k_Module, "DetectCollisionsCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.DispatchThreads(points, 1, 1);
            });

            // 7. SelectCollisionPairCS
            seq.AddDispatch(SelectCollisionPairPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::SelectCollisionPairCS;
                pass.Shader(k_Module, "SelectCollisionPairCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::CollisionState, CollisionState, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(1, 1, 1);
            });

            // 8. BkeTileInitAndLocalUnionCS
            seq.AddDispatch(BkeTileInitAndLocalUnionPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::BkeTileInitAndLocalUnionCS;
                pass.Shader(k_Module, "BkeTileInitAndLocalUnionCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::BkeState, BkeState, loom::AccessModifier::WriteOnly);
                pass.DispatchIndirect(CollideDispatch, 0);
            });

            // 9. BkeStitchSeamsCS
            seq.AddDispatch(BkeStitchSeamsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::BkeStitchSeamsCS;
                pass.Shader(k_Module, "BkeStitchSeamsCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchIndirect(CollideDispatch, 0);
            });

            // 10. BkeFlattenCS
            seq.AddDispatch(BkeFlattenPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::BkeFlattenCS;
                pass.Shader(k_Module, "BkeFlattenCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchIndirect(CollideDispatch, 12);
            });

            // 11. MarkTerraneSeedsCS
            seq.AddDispatch(MarkTerraneSeedsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::MarkTerraneSeedsCS;
                pass.Shader(k_Module, "MarkTerraneSeedsCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            // 12. CountTerraneCS
            seq.AddDispatch(CountTerranePass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::CountTerraneCS;
                pass.Shader(k_Module, "CountTerraneCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchIndirect(CollideDispatch, 12);
            });

            // 13. DecideTransferCS
            seq.AddDispatch(DecideTransferPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::DecideTransferCS;
                pass.Shader(k_Module, "DecideTransferCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchIndirect(CollideDispatch, 36);
            });

            // 14. TransferTerraneDirectCS
            seq.AddDispatch(TransferTerraneDirectPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::TransferTerraneDirectCS;
                pass.Shader(k_Module, "TransferTerraneDirectCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.Bind(ep::SuturePoints, SuturePoints, loom::AccessModifier::WriteOnly);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            // 15. ClearSourceTerraneCS
            seq.AddDispatch(ClearSourceTerranePass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ClearSourceTerraneCS;
                pass.Shader(k_Module, "ClearSourceTerraneCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            // 16. ComputeSutureCapSpreadCS
            seq.AddDispatch(ComputeSutureCapSpreadPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ComputeSutureCapSpreadCS;
                pass.Shader(k_Module, "ComputeSutureCapSpreadCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::SuturePoints, SuturePoints, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 36);
            });

            // 17. NearestSuturePointCS
            seq.AddDispatch(NearestSuturePointPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::NearestSuturePointCS;
                pass.Shader(k_Module, "NearestSuturePointCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::SutureDistance, SutureDistance, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::SuturePoints, SuturePoints, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            // 18. EscapeHistogramCS
            seq.AddDispatch(EscapeHistogramPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EscapeHistogramCS;
                pass.Shader(k_Module, "EscapeHistogramCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::SutureDistance, SutureDistance, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            // 19. EscapePrefixSumCS
            seq.AddDispatch(EscapePrefixSumPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EscapePrefixSumCS;
                pass.Shader(k_Module, "EscapePrefixSumCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchIndirect(CollideDispatch, 36);
            });

            // 20. ApplyEscapeAndSurgeCS
            seq.AddDispatch(ApplyEscapeAndSurgePass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ApplyEscapeAndSurgeCS;
                pass.Shader(k_Module, "ApplyEscapeAndSurgeCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.Bind(ep::SutureDistance, SutureDistance, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            // 21. RefreshOwnersAfterCollisionCS
            seq.AddDispatch(RefreshOwnersAfterCollisionPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::RefreshOwnersAfterCollisionCS;
                pass.Shader(k_Module, "RefreshOwnersAfterCollisionCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            addVolumeCut(3u, 0u);
            addStageDump(DumpAfterCollisionPass);

            // 21a. Disconnected shard absorption and tiny-plate retirement (ShardAbsorb.slang).
            // Welds all non-conflicting eligible small shards and tiny plates per step in one O(PointCount) batch.
            {
                seq.AddDispatch(ShardGatePass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardGateCS;
                    pass.Shader(k_Module, "ShardGateCS");
                    pass.BindByName(ep::Bindings);
                    pass.Bind(ep::ShardDispatch, ShardDispatch, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(1, 1, 1);
                });

                seq.AddDispatch(ShardTileUnionPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardTileUnionCS;
                    pass.Shader(k_Module, "ShardTileUnionCS");
                    pass.BindByName(ep::Bindings);
                    pass.Bind(ep::ShardCells, ShardCells, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::ShardState, ShardState, loom::AccessModifier::WriteOnly);
                    pass.DispatchIndirect(ShardDispatch, 12);
                });

                seq.AddDispatch(ShardStitchSeamsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardStitchSeamsCS;
                    pass.Shader(k_Module, "ShardStitchSeamsCS");
                    pass.BindByName(ep::Bindings);
                    pass.DispatchIndirect(ShardDispatch, 12);
                });

                seq.AddDispatch(ShardFlattenAndCountPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardFlattenAndCountCS;
                    pass.Shader(k_Module, "ShardFlattenAndCountCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.DispatchIndirect(ShardDispatch, 24);
                });

                seq.AddDispatch(ShardPickHostsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardPickHostsCS;
                    pass.Shader(k_Module, "ShardPickHostsCS");
                    pass.BindByName(ep::Bindings);
                    pass.DispatchIndirect(ShardDispatch, 24);
                });

                seq.AddDispatch(ShardFinalizeBatchPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardFinalizeBatchCS;
                    pass.Shader(k_Module, "ShardFinalizeBatchCS");
                    pass.BindByName(ep::Bindings);
                    pass.DispatchIndirect(ShardDispatch, 36);
                });

                seq.AddDispatch(TransferAbsorbedShardPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TransferAbsorbedShardCS;
                    pass.Shader(k_Module, "TransferAbsorbedShardCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                    pass.DispatchIndirect(ShardDispatch, 0);
                });

                seq.AddDispatch(ClearAbsorbedShardPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ClearAbsorbedShardCS;
                    pass.Shader(k_Module, "ClearAbsorbedShardCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                    pass.DispatchIndirect(ShardDispatch, 0);
                });

                seq.AddDispatch(RefreshOwnersAfterAbsorbPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::RefreshOwnersAfterAbsorbCS;
                    pass.Shader(k_Module, "RefreshOwnersAfterAbsorbCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.DispatchIndirect(ShardDispatch, 0);
                });
            }

            addVolumeCut(4u, 0u);

            // 22. CountLiveCellsCS
            seq.AddDispatch(CountLiveCellsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::CountLiveCellsCS;
                pass.Shader(k_Module, "CountLiveCellsCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::LiveGroupCounts, LiveGroupCounts, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(liveThreads, 1, 1);
            });

            // 23. OffsetLiveCellsCS
            seq.AddDispatch(OffsetLiveCellsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::OffsetLiveCellsCS;
                pass.Shader(k_Module, "OffsetLiveCellsCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(1, 1, 1);
            });

            // 24. ScatterLiveCellsCS
            seq.AddDispatch(ScatterLiveCellsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ScatterLiveCellsCS;
                pass.Shader(k_Module, "ScatterLiveCellsCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::LiveGroupCounts, LiveGroupCounts, loom::AccessModifier::ReadOnly);
                pass.DispatchThreads(liveThreads, 1, 1);
            });

            // 25-29. World-grid HEALPix JFA+1 (coarse-to-fine at order >= 5, flat below)
            loom::ResourceKey<loom::Buffer> finalJfaBuffer = frontJfa.Initial();
            {
                // 25. JfaSeedFrontsCS: seeds the first FrontJfa member with packed (plateId << 26) | seedPixel
                const auto buildJfaSeed = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::JfaSeedFrontsCS;
                    pass.Shader(k_Module, "JfaSeedFrontsCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::FrontJfaOut, frontJfa.Initial(), loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::JfaTileFlags, JfaTileFlags, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(points, 1, 1);
                };
                seq.AddDispatch(JfaSeedFrontsPass, simPolicy, k_Queue, buildJfaSeed);

                const uint32_t jfaStepCount = JfaStepCountForOrder(config.HealpixOrder);
                const uint32_t jfaClampedOrder = std::clamp(config.HealpixOrder, 1u, k_MaxJfaSteps - 1u);
                const bool coarseToFine = JfaUsesFusedTail(config.HealpixOrder);

                // Coarse steps start at half the coarse side (order - 2), flat steps at half the full side. The
                // steps halve the jump down to 1, then repeat 1 (JFA+1).
                const uint32_t jfaGridOrder = coarseToFine ? (jfaClampedOrder - 2u) : jfaClampedOrder;
                const auto jumpStepOf = [jfaGridOrder](uint32_t index)
                {
                    const uint32_t shift = jfaGridOrder - 1u;
                    return (index < shift) ? (1u << (shift - index)) : 1u;
                };

                if (coarseToFine)
                {
                    const loom::PingPong<loom::Buffer>& coarse = *coarseJfa;

                    // 26. JfaCoarseSeedCS: two plate slots per 4x4 parent (order - 2) from the fine seeds
                    const int32_t coarseCells = points / 16;
                    const auto buildCoarseSeed = [&, coarseCells](loom::DispatchBuilder& pass)
                    {
                        namespace ep = pl::JfaCoarseSeedCS;
                        pass.Shader(k_Module, "JfaCoarseSeedCS");
                        pass.BindByName(ep::Bindings);
                        pass.Bind(ep::FrontJfaIn, frontJfa.Initial(), loom::AccessModifier::ReadOnly);
                        pass.Bind(ep::CoarseJfaOut, coarse.Initial(), loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(coarseCells, 1, 1);
                    };
                    seq.AddDispatch(JfaCoarseSeedPass, simPolicy, k_Queue, buildCoarseSeed);

                    // 27..N. JfaCoarseStepCS ping-pong at order - 2 (coarseSide/2 .. 1, plus trailing 1)
                    const auto buildCoarseStep = [&, coarseCells](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
                    {
                        namespace ep = pl::JfaCoarseStepCS;
                        pass.Shader(k_Module, "JfaCoarseStepCS");
                        pass.BindByName(ep::Bindings);
                        pass.Bind(ep::CoarseJfaIn, coarse.Read(iteration), loom::AccessModifier::ReadOnly);
                        pass.Bind(ep::CoarseJfaOut, coarse.Write(iteration), loom::AccessModifier::WriteOnly);
                        pass.StaticParams(JfaCoarseStepParamsHost{ .jumpStep = jumpStepOf(iteration.Index) });
                        pass.DispatchThreads(coarseCells, 1, 1);
                    };
                    seq.AddIterated(JfaStepPass, jfaStepCount, simPolicy, k_Queue, buildCoarseStep);

                    // N+1. JfaTailCS: upsample (fine fronts keep themselves, others take the parent slot of their
                    // plate), then steps 4, 2, 1, 1 in groupshared memory, one 16x16 tile per group. It reads the
                    // seeds in the first FrontJfa member and writes the second.
                    const loom::ResourceKey<loom::Buffer> tailOutput = frontJfa.Member(1u);
                    const auto buildJfaTail = [&, tailOutput](loom::DispatchBuilder& pass)
                    {
                        namespace ep = pl::JfaTailCS;
                        pass.Shader(k_Module, "JfaTailCS");
                        pass.BindByName(ep::Bindings);
                        pass.Bind(ep::FrontJfaIn, frontJfa.Initial(), loom::AccessModifier::ReadOnly);
                        pass.Bind(ep::CoarseJfaIn, coarse.Last(), loom::AccessModifier::ReadOnly);
                        pass.Bind(ep::FrontJfaOut, tailOutput, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(points, 1, 1);
                    };
                    seq.AddDispatch(JfaTailPass, simPolicy, k_Queue, buildJfaTail);
                    finalJfaBuffer = tailOutput;
                }
                else
                {
                    // 26..N. JfaStepCS ping-pong (sideLength/2 .. 1, plus trailing 1 for JFA+1)
                    const auto buildJfaStep = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
                    {
                        namespace ep = pl::JfaStepCS;
                        pass.Shader(k_Module, "JfaStepCS");
                        pass.BindByName(ep::Bindings);
                        pass.Bind(ep::FrontJfaIn, frontJfa.Read(iteration), loom::AccessModifier::ReadOnly);
                        pass.Bind(ep::FrontJfaOut, frontJfa.Write(iteration), loom::AccessModifier::WriteOnly);
                        pass.StaticParams(JfaStepParamsHost{ .jumpStep = jumpStepOf(iteration.Index) });
                        pass.DispatchThreads(points, 1, 1);
                    };
                    seq.AddIterated(JfaStepPass, jfaStepCount, simPolicy, k_Queue, buildJfaStep);
                    finalJfaBuffer = frontJfa.Last();
                }
            }

            // 30. SumPullCS
            seq.AddDispatch(SumPullPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::SumPullCS;
                pass.Shader(k_Module, "SumPullCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.DispatchThreads(points, 1, 1);
            });

            if (telemetryEnabled)
            {
                const auto telemetryPreUplift = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryPreUpliftCS;
                    pass.Shader(k_Module, "TelemetryPreUpliftCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::DiagKillStats, DiagKillStats, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::TelemetryCellSnap, TelemetryCellSnap, loom::AccessModifier::WriteOnly);
                    pass.DispatchIndirect(LiveDispatch, 0);
                };
                seq.AddDispatch(TelemetryPreUpliftPass, simPolicy, k_Queue, telemetryPreUplift);
            }

            // 31. FrontUpliftFromJfaCS
            const auto buildFrontUpliftFromJfa = [&, finalJfaBuffer](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::FrontUpliftFromJfaCS;
                pass.Shader(k_Module, "FrontUpliftFromJfaCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.Bind(ep::CellFronts, CellFronts, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::FrontJfaIn, finalJfaBuffer, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(LiveDispatch, 0);
            };
            seq.AddDispatch(FrontUpliftFromJfaPass, simPolicy, k_Queue, buildFrontUpliftFromJfa);

            // 31b-c. Track M1a: volume-conserving JFA-belt suture thickening from SutureVolumeBank
            const auto buildSumSutureBeltWeight = [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::SumSutureBeltWeightCS;
                pass.Shader(k_Module, "SumSutureBeltWeightCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::CellFronts, CellFronts, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(LiveDispatch, 0);
            };
            seq.AddDispatch(SumSutureBeltWeightPass, simPolicy, k_Queue, buildSumSutureBeltWeight);

            const auto buildApplySutureThickening = [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ApplySutureThickeningCS;
                pass.Shader(k_Module, "ApplySutureThickeningCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::CellFronts, CellFronts, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(LiveDispatch, 0);
            };
            seq.AddDispatch(ApplySutureThickeningPass, simPolicy, k_Queue, buildApplySutureThickening);

            if (telemetryEnabled)
            {
                const auto telemetryPostUplift = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryPostUpliftCS;
                    pass.Shader(k_Module, "TelemetryPostUpliftCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.DispatchIndirect(LiveDispatch, 0);
                };
                seq.AddDispatch(TelemetryPostUpliftPass, simPolicy, k_Queue, telemetryPostUplift);
            }

            addVolumeCut(5u, 0u);

            // 32. ApplyMantlePlumesCS (after FrontDistanceAndUpliftCS, before MovePlatesCS)
            seq.AddDispatch(ApplyMantlePlumesPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ApplyMantlePlumesCS;
                pass.Shader(k_Module, "ApplyMantlePlumesCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.DispatchIndirect(LiveDispatch, 0);
            });

            if (telemetryEnabled)
            {
                const auto telemetryPostPlumes = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryPostPlumesCS;
                    pass.Shader(k_Module, "TelemetryPostPlumesCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.DispatchIndirect(LiveDispatch, 0);
                };
                seq.AddDispatch(TelemetryPostPlumesPass, simPolicy, k_Queue, telemetryPostPlumes);
            }

            addVolumeCut(6u, 0u);

            // 33-34. ErodeReliefCS + ApplyErosionCS: diffusion of land height and orogenic collapse (Erosion.slang).
            // Finer grids need multiple explicit sub-steps for the same physical diffusivity; unused slots early-out.
            // One family keeps the pairs in turn: pass 2k is ErodeReliefCS for substep k, pass 2k + 1 ApplyErosionCS.
            const uint32_t erosionSubstepSlots = ErosionSubstepSlotsForOrder(config.HealpixOrder);
            const auto buildErosion = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
            {
                const uint32_t substep = iteration.Index / 2u;

                if (iteration.Index % 2u == 0u)
                {
                    namespace ep = pl::ErodeReliefCS;
                    pass.Shader(k_Module, "ErodeReliefCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.StaticParams(ErodeReliefParamsHost{ .substep = substep, .substepSlots = erosionSubstepSlots });
                }
                else
                {
                    namespace ep = pl::ApplyErosionCS;
                    pass.Shader(k_Module, "ApplyErosionCS");
                    pass.BindByName(ep::Bindings);
                    pass.StaticParams(ApplyErosionParamsHost{ .substep = substep, .substepSlots = erosionSubstepSlots });
                }

                pass.DispatchIndirect(LiveDispatch, 0);
            };
            seq.AddIterated(ErosionPass, erosionSubstepSlots * 2u, simPolicy, k_Queue, buildErosion);

            if (telemetryEnabled)
            {
                const auto telemetryPostErosion = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryPostErosionCS;
                    pass.Shader(k_Module, "TelemetryPostErosionCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::TelemetryCellSnap, TelemetryCellSnap, loom::AccessModifier::ReadOnly);
                    pass.DispatchIndirect(LiveDispatch, 0);
                };
                seq.AddDispatch(TelemetryPostErosionPass, simPolicy, k_Queue, telemetryPostErosion);
            }

            addVolumeCut(7u, 0u);
            addStageDump(DumpAfterErosionPass);

            // 34a. ClearPassiveMarginsCS: zeroes the 1152-word passive-margin scratch region of PlateStats
            seq.AddDispatch(ClearPassiveMarginsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ClearPassiveMarginsCS;
                pass.Shader(k_Module, "ClearPassiveMarginsCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchThreads(64, 1, 1);
            });

            // 34b. ScanPassiveMarginsCS: accumulates per-plate continental and old-ocean centroids for T9 collapse
            seq.AddDispatch(ScanPassiveMarginsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ScanPassiveMarginsCS;
                pass.Shader(k_Module, "ScanPassiveMarginsCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.DispatchIndirect(LiveDispatch, 12);
            });

            // 35. DecideRiftCS: one wave picks at most one plate to split (or passive-margin collapse), and a free slot
            seq.AddDispatch(DecideRiftPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::DecideRiftCS;
                pass.Shader(k_Module, "DecideRiftCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.DispatchThreads(1, 1, 1);
            });

            // 36. SplitPlateCS: moves one side of the cut line to the new plate (zero groups when no plate rifts)
            seq.AddDispatch(SplitPlatePass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::SplitPlateCS;
                pass.Shader(k_Module, "SplitPlateCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.DispatchIndirect(RiftJob, 48);
            });

            // 37. RefreshOwnersAfterRiftCS: points that showed a moved cell show the new plate
            seq.AddDispatch(RefreshOwnersAfterRiftPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::RefreshOwnersAfterRiftCS;
                pass.Shader(k_Module, "RefreshOwnersAfterRiftCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.DispatchIndirect(RiftJob, 48);
            });

            if (telemetryEnabled)
            {
                const auto telemetryPostRift = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryPostRiftCS;
                    pass.Shader(k_Module, "TelemetryPostRiftCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.DispatchThreads(points, 1, 1);
                };
                seq.AddDispatch(TelemetryPostRiftPass, simPolicy, k_Queue, telemetryPostRift);

                const int32_t tileThreads = static_cast<int32_t>((pointCount / k_TelemetryTileCells16) * config.PlateCount);
                const auto telemetryTileOccupancy = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryTileOccupancyCS;
                    pass.Shader(k_Module, "TelemetryTileOccupancyCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.DispatchThreads(tileThreads, 1, 1);
                };
                seq.AddDispatch(TelemetryTileOccupancyPass, simPolicy, k_Queue, telemetryTileOccupancy);
            }

            addVolumeCut(8u, 0u);
            addStageDump(DumpAfterRiftPass);

            // 37b. ReleaseEmptyTilesCS: unmap empty tiles, clear their flags, and push empty + returned tiles to TileAllocator
            const int32_t releaseThreads = static_cast<int32_t>(std::max(tilePool.PageEntries, tilePool.PoolTiles));
            const auto buildReleaseEmptyTiles = [k_Module, releaseThreads](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ReleaseEmptyTilesCS;
                pass.Shader(k_Module, "ReleaseEmptyTilesCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.DispatchThreads(releaseThreads, 1, 1);
            };
            seq.AddDispatch(ReleaseEmptyTilesPass, simPolicy, k_Queue, buildReleaseEmptyTiles);

            // Ledger line 9: the last crust write of the step is done, so this cut also sums the totals
            addVolumeCut(9u, 1u);

            // 38a. Track M1a: accumulate per-plate 3x3 basal drag tensors and order-4 boundary QP rows
            const auto buildQpAccumulate = [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::QpAccumulateCS;
                pass.Shader(k_Module, "QpAccumulateCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.DispatchThreads(points, 1, 1);
            };
            seq.AddDispatch(QpAccumulatePass, simPolicy, k_Queue, buildQpAccumulate);

            // 38b. QpMovePlatesCS (global convex QP PGS solver when QpSolverEnabled != 0, else legacy decoupled fallback)
            const auto buildMovePlates = [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::QpMovePlatesCS;
                pass.Shader(k_Module, "QpMovePlatesCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchThreads(256, 1, 1);
            };
            seq.AddDispatch(MovePlatesPass, simPolicy, k_Queue, buildMovePlates);

            // 39. ClearStepCountersCS
            seq.AddDispatch(ClearStepCountersPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ClearStepCountersCS;
                pass.Shader(k_Module, "ClearStepCountersCS");
                pass.BindByName(ep::Bindings);
                pass.DispatchThreads(64, 1, 1);
            });

            simulation.Close();

            // 34. RenderMapCS (always EveryFrame when interactive so debug layers update while paused;
            // OnTrigger in batch or headless video-record mode)
            const loom::RunPolicy renderPolicy = ((!interactive && config.RenderOnTrigger) || config.Record.Enabled)
                ? loom::RunPolicy::OnTrigger
                : loom::RunPolicy::EveryFrame;

            const auto renderMap = [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::RenderMapCS;
                pass.Shader(k_Module, "RenderMapCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::CellFronts, CellFronts, loom::AccessModifier::ReadOnly);
                pass.DispatchThreadsOver(MapOutput);
            };
            seq.AddDispatch(RenderMapPass, renderPolicy, k_Queue, renderMap);

            // Optional on-demand 1D HEALPix state dump at the end of the step (planet.dump_state)
            addStageDump(DumpHealpixStatePass);

            // 35. Optional CaptureMapPass (OnTrigger PNG / region capture)
            if (config.EnableCapturePass && callbacks.CaptureCallback)
            {
                const auto captureMap = [&callbacks](loom::RecordBuilder& pass)
                {
                    pass.Uses(MapOutput, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
                    pass.Record(callbacks.CaptureCallback);
                };
                seq.AddRecord(CaptureMapPass, loom::RunPolicy::OnTrigger, k_Queue, captureMap);
            }

            // 36 & 37. Swapchain presentation + ImGui overlay in LiveMode
            if (config.LiveMode)
            {
                const auto presentMap = [](loom::DrawBuilder& pass)
                {
                    pass.Shaders("PlanetPresent", "PresentMapVS", "PresentMapPS");
                    pass.Bind("PresentConstants", PresentConstants);
                    pass.Bind("MapInput", MapOutput);
                    pass.Bind("MapSampler", MapSampler);
                    pass.Color(0, Screen, loom::ColorLoad::DontCare(), loom::AttachmentStore::Store, loom::BlendMode::Opaque);
                    pass.Draw(3, 1, 0, 0);
                };
                seq.AddDraw(PresentMapPass, loom::RunPolicy::EveryFrame, k_Queue, presentMap);

                if (callbacks.UiCallback)
                {
                    const auto uiPass = [&callbacks](loom::RecordBuilder& pass)
                    {
                        pass.Uses(Screen, loom::ResourceAccess::ReadWrite, loom::ImageUse::ColorTarget);
                        pass.Record(callbacks.UiCallback);
                    };
                    seq.AddRecord(UiPass, loom::RunPolicy::EveryFrame, k_Queue, uiPass);
                }
            }
            // Optional multi-stream panel render passes for direct GPU video encode
            if (config.Record.Enabled && config.Record.StreamCount > 0)
            {
                const int32_t panelCount = config.Record.Stacked ? 3 : 1;
                const loom::PassGroupScope recordPanels = seq.OpenGroup(RecordPanelGroup);

                for (int32_t stream = 0; stream < config.Record.StreamCount; ++stream)
                {
                    const int32_t base = stream * k_MaxRecordPanels;

                    for (int32_t panel = 0; panel < panelCount; ++panel)
                    {
                        const loom::ResourceKey<loom::Image> outputImage = RecordPanelImages[base + panel];
                        const loom::ParamsKey<RenderMapPanelParamsHost> paramsKey = RecordPanelParams[base + panel];
                        const auto buildPanel = [k_Module, outputImage, paramsKey](loom::DispatchBuilder& pass)
                        {
                            namespace ep = pl::RenderMapPanelCS;
                            pass.Shader(k_Module, "RenderMapPanelCS");
                            pass.BindByName(ep::Bindings);
                            pass.BindByName(ep::SomeVariantsBindings);
                            pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                            pass.Bind(ep::CellFronts, CellFronts, loom::AccessModifier::ReadOnly);
                            pass.Bind(ep::MapOutput, outputImage, loom::AccessModifier::WriteOnly);
                            pass.Params(paramsKey);
                            pass.DispatchThreadsOver(outputImage);
                        };
                        seq.AddDispatch(RecordPanelPasses[base + panel], loom::RunPolicy::OnTrigger, k_Queue, buildPanel);
                    }
                }
            }
        };

        graph.AddSequence(StepSequence, buildSequence);

        if (config.Record.Enabled && config.Record.StreamCount > 0)
        {
            for (int32_t stream = 0; stream < config.Record.StreamCount; ++stream)
            {
                const std::vector<video::ConversionRegion> regions = MakeRecordConversionRegions(config.Record, stream);
                const video::Nv12ConversionDeclaration conversion
                {
                    .Nv12 = RecordNv12[stream],
                    .Luma = RecordLuma[stream],
                    .Chroma = RecordChroma[stream],
                    .Policy = loom::RunPolicy::OnTrigger,
                    .Regions = regions,
                };
                const video::EncodeError declared = video::DeclareNv12Conversion(
                    graph, conversion, config.Record.CodedWidth, config.Record.CodedHeight);

                if (declared != video::EncodeError::Success)
                {
                    std::println(stderr, "PlanetGraph: DeclareNv12Conversion failed for stream {}: {}",
                                 stream, video::ToString(declared));
                }
            }
        }
    }

    bool PlanetGraphImports::SupplyAll(loom::Graph& graph,
                                       ResourceContext& resources,
                                       const planet::HealpixInitialState& initial,
                                       float dt,
                                       uint32_t order,
                                       uint32_t width,
                                       uint32_t height,
                                       const RenderMapView& view,
                                       bool use_bytes,
                                       const PlumeSystemState& plumes,
                                       const ShapingState& shaping)
    {
        const size_t expectedFlagBytes = static_cast<size_t>(initial.PointCount) *
                                         static_cast<size_t>(initial.PlateCount) *
                                         (use_bytes ? 1u : 4u);

        if (initial.CrustFlags.size() != expectedFlagBytes)
        {
            std::println(stderr, "PlanetGraphImports: CrustFlags size {} does not match expected {}",
                         initial.CrustFlags.size(), expectedFlagBytes);
            return false;
        }

        const planet::TilePoolSize tilePool = planet::ComputeTilePoolSize(initial.PointCount, initial.PlateCount, SparseTilePool);
        const planet::PackedCrustTiles packed = planet::PackInitialCrustTiles(
            initial.CrustFlags, initial.CrustState, initial.PointCount, initial.PlateCount, use_bytes, tilePool.PoolTiles);

        if (packed.Overflow)
        {
            std::println(stderr, "PlanetGraphImports: initial live tiles exceed pool size ({})", tilePool.PoolTiles);
            return false;
        }

        InitialUsedTiles = packed.UsedTiles;

        CachedStepFrame = StepFrameParamsHost
        {
            .PointCount = initial.PointCount,
            .PlateCount = initial.PlateCount,
            .TimeStepMy = dt,
            .HealpixOrder = order,
            .PoolTiles = tilePool.PoolTiles,
            .InitialUsedTiles = packed.UsedTiles,
            .Time = initial.InitialTime,
            .RiftEnabled = RiftEnabled ? 1u : 0u,
        };
        const PlanetConfigParamsHost planetConfigParams = PackShapingUniform(shaping);
        const PlumeParamsHost plumeParams = PackPlumeUniform(plumes, initial.InitialTime);
        const RenderMapParamsHost renderMapParams = PackRenderMapUniform(width, height, initial.InitialTime, view);

        const std::vector<math::Float4> zeroRift(initial.PlateCount, math::Float4{ 0.0f, 0.0f, 0.0f, 0.0f });
        const std::vector<math::Float4> plateMotion = planet::PackPlateMotion(
            initial.Rotations, initial.PoleRates, initial.Caps.Centres, initial.PlateCount);

        const bool supplied =
               CreateAndSupplyUniform(graph, resources, planet_loom::PlanetConfig, BufferUsageBits::ComputeShaderUBO, planetConfigParams, PlanetConfig) &&
               CreateAndSupplyUniform(graph, resources, planet_loom::StepFrame, BufferUsageBits::ComputeShaderUBO, CachedStepFrame, StepFrame) &&
               CreateAndSupplyUniform(graph, resources, planet_loom::PlumeConstants, BufferUsageBits::ComputeShaderUBO, plumeParams, PlumeConstants) &&
               CreateAndSupplyUniform(graph, resources, planet_loom::RenderMapConstants, BufferUsageBits::ComputeShaderUBO, renderMapParams, RenderMapConstants) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::CrustFlags, packed.CrustFlags, CrustFlags) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::CrustState, std::as_bytes(std::span{ packed.CrustState }), CrustState) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::TilePageTable, std::as_bytes(std::span{ packed.PageTable }), TilePageTable) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::PlateMotion, std::as_bytes(std::span{ plateMotion }), PlateMotion) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::PlateRift, std::as_bytes(std::span{ zeroRift }), PlateRift) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::PlateCapSpread, std::as_bytes(std::span{ initial.Caps.Spreads }), PlateCapSpread) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::PreviousPlate, std::as_bytes(std::span{ initial.PreviousPlate }), PreviousPlate);

        return supplied;
    }

    bool PlanetGraphImports::SupplyPresentConstants(loom::Graph& graph,
                                                    ResourceContext& resources,
                                                    const PresentMapParamsHost& params)
    {
        constexpr BufferUsageBits k_PresentUsage =
            BufferUsageBits::VertexShaderUBO | BufferUsageBits::FragmentShaderUBO;
        return CreateAndSupplyUniform(graph, resources, planet_loom::PresentConstants, k_PresentUsage, params, PresentConstants);
    }

    bool PlanetGraphImports::UpdateUniforms(ResourceContext& resources,
                                            float time,
                                            uint32_t width,
                                            uint32_t height,
                                            const RenderMapView& view,
                                            const PlumeSystemState& plumes,
                                            const ShapingState& shaping)
    {
        CachedStepFrame.Time = time;
        CachedStepFrame.RiftEnabled = RiftEnabled ? 1u : 0u;
        const PlanetConfigParamsHost planetConfigParams = PackShapingUniform(shaping);
        const PlumeParamsHost plumeParams = PackPlumeUniform(plumes, time);
        const RenderMapParamsHost renderMapParams = PackRenderMapUniform(width, height, time, view);

        return UpdateUniformBuffer(resources, PlanetConfig, planet_loom::PlanetConfig.Name, planetConfigParams) &&
               UpdateUniformBuffer(resources, StepFrame, planet_loom::StepFrame.Name, CachedStepFrame) &&
               UpdateUniformBuffer(resources, PlumeConstants, planet_loom::PlumeConstants.Name, plumeParams) &&
               UpdateUniformBuffer(resources, RenderMapConstants, planet_loom::RenderMapConstants.Name, renderMapParams);
    }

    bool PlanetGraphImports::UpdatePresentConstants(ResourceContext& resources,
                                                    const PresentMapParamsHost& params)
    {
        return UpdateUniformBuffer(resources, PresentConstants, planet_loom::PresentConstants.Name, params);
    }

    bool PlanetGraphImports::UpdateStepDt(ResourceContext& resources,
                                          const planet::HealpixInitialState& initial,
                                          float dt,
                                          uint32_t order)
    {
        CachedStepFrame.PointCount = initial.PointCount;
        CachedStepFrame.PlateCount = initial.PlateCount;
        CachedStepFrame.TimeStepMy = dt;
        CachedStepFrame.HealpixOrder = order;
        CachedStepFrame.PoolTiles = planet::ComputeTilePoolSize(initial.PointCount, initial.PlateCount, SparseTilePool).PoolTiles;
        CachedStepFrame.InitialUsedTiles = InitialUsedTiles;
        return UpdateUniformBuffer(resources, StepFrame, planet_loom::StepFrame.Name, CachedStepFrame);
    }

    bool PlanetGraphImports::ResetSimulationState(loom::Graph& graph,
                                                  ResourceContext& resources,
                                                  const planet::HealpixInitialState& initial,
                                                  float dt,
                                                  uint32_t order,
                                                  uint32_t width,
                                                  uint32_t height,
                                                  const RenderMapView& view,
                                                  bool use_bytes,
                                                  const PlumeSystemState& plumes,
                                                  const ShapingState& shaping)
    {
        const size_t expectedFlagBytes = static_cast<size_t>(initial.PointCount) *
                                         static_cast<size_t>(initial.PlateCount) *
                                         (use_bytes ? 1u : 4u);

        if (initial.CrustFlags.size() != expectedFlagBytes)
        {
            return false;
        }

        const planet::TilePoolSize tilePool = planet::ComputeTilePoolSize(initial.PointCount, initial.PlateCount, SparseTilePool);
        const planet::PackedCrustTiles packed = planet::PackInitialCrustTiles(
            initial.CrustFlags, initial.CrustState, initial.PointCount, initial.PlateCount, use_bytes, tilePool.PoolTiles);

        if (packed.Overflow)
        {
            return false;
        }

        InitialUsedTiles = packed.UsedTiles;

        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        const std::vector<math::Float4> zeroRift(initial.PlateCount, math::Float4{ 0.0f, 0.0f, 0.0f, 0.0f });
        const std::vector<math::Float4> plateMotion = planet::PackPlateMotion(
            initial.Rotations, initial.PoleRates, initial.Caps.Centres, initial.PlateCount);

        return UpdateStepDt(resources, initial, dt, order) &&
               UpdateUniforms(resources, initial.InitialTime, width, height, view, plumes, shaping) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, CrustFlags, planet_loom::CrustFlags.Name, packed.CrustFlags) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, CrustState, planet_loom::CrustState.Name, std::as_bytes(std::span{ packed.CrustState })) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, TilePageTable, planet_loom::TilePageTable.Name, std::as_bytes(std::span{ packed.PageTable })) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, PlateMotion, planet_loom::PlateMotion.Name, std::as_bytes(std::span{ plateMotion })) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, PlateRift, planet_loom::PlateRift.Name, std::as_bytes(std::span{ zeroRift })) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, PlateCapSpread, planet_loom::PlateCapSpread.Name, std::as_bytes(std::span{ initial.Caps.Spreads })) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, PreviousPlate, planet_loom::PreviousPlate.Name, std::as_bytes(std::span{ initial.PreviousPlate }));
    }

    void PlanetGraphImports::Destroy(ResourceContext& resources)
    {
        DestroyHandle(resources, PlanetConfig);
        DestroyHandle(resources, StepFrame);
        DestroyHandle(resources, PlumeConstants);
        DestroyHandle(resources, RenderMapConstants);
        DestroyHandle(resources, PresentConstants);
        DestroyHandle(resources, CrustFlags);
        DestroyHandle(resources, CrustState);
        DestroyHandle(resources, TilePageTable);
        DestroyHandle(resources, PlateMotion);
        DestroyHandle(resources, PlateRift);
        DestroyHandle(resources, PlateCapSpread);
        DestroyHandle(resources, PreviousPlate);
    }
}
