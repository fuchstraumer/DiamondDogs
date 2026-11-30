#include "PlanetGraph.hpp"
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
#include "PlanetStep.hpp"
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
#include <utility>
#include <vector>

namespace planet_loom
{
    namespace
    {
        namespace shaders = planet_gen_shaders;
        namespace pl = planet_gen_shaders::PlanetLab;

        constexpr uint64_t k_TimeoutNs = 10'000'000'000ull;

        using StepParamsHost = shaders::OwnersParams<shaders::CookProfile::Spirv, ::lodestone::LayoutRule::Std140>;
        using Pass3ParamsHost = shaders::Pass3Params<shaders::CookProfile::Spirv, ::lodestone::LayoutRule::Std140>;
        using UpliftParamsHost = shaders::UpliftParams<shaders::CookProfile::Spirv, ::lodestone::LayoutRule::Std140>;
        using MovePlatesParamsHost = shaders::MovePlatesParams<shaders::CookProfile::Spirv, ::lodestone::LayoutRule::Std140>;
        using RenderMapParamsHost = shaders::RenderMapParams<shaders::CookProfile::Spirv, ::lodestone::LayoutRule::Std140>;

        // Zeroed by the init pass. The tile allocator words, free stack and returned list start empty; the page table
        // is not here, because InitTilePageTableCS writes all of it.
        inline constexpr std::array<loom::ResourceKey<loom::Buffer>, 17> PersistentCounters
        {
            TileAllocator,
            FreeTiles,
            ReturnedTiles,
            PairVotes,
            LowVotes,
            CollisionPairCount,
            CollisionPairSpeedSum,
            CollisionPairDeepCount,
            PlateLiveCursor,
            PlateFrontPointCount,
            PlateFrontPointCursor,
            PlateContinentalCount,
            PlateCounters,
            PlatePositionHigh,
            PlatePull,
            PlateIncubation,
            PlateRiftMode,
        };

        inline constexpr loom::PassKey CountVotesPass{ "Planet.Pass.CountVotes" };
        inline constexpr loom::PassKey SwapToMajorityPass{ "Planet.Pass.SwapToMajority" };
        inline constexpr loom::PassKey FillGapsPass{ "Planet.Pass.FillGaps" };
        inline constexpr loom::PassKey ClassifyGapsPass{ "Planet.Pass.ClassifyGaps" };
        inline constexpr loom::PassKey FillSpreadingGapsPass{ "Planet.Pass.FillSpreadingGaps" };
        inline constexpr loom::PassKey RemoveSubductedPass{ "Planet.Pass.RemoveSubducted" };
        inline constexpr loom::PassKey SubductionFrontsPass{ "Planet.Pass.SubductionFronts" };
        inline constexpr loom::PassKey KillSubductedPass{ "Planet.Pass.KillSubducted" };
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
        inline constexpr loom::PassKey ShardTileUnionPass{ "Planet.Pass.ShardTileUnion" };
        inline constexpr loom::PassKey ShardStitchSeamsPass{ "Planet.Pass.ShardStitchSeams" };
        inline constexpr loom::PassKey ShardFlattenAndCountPass{ "Planet.Pass.ShardFlattenAndCount" };
        inline constexpr loom::PassKey ShardPickCandidatePass{ "Planet.Pass.ShardPickCandidate" };
        inline constexpr loom::PassKey ShardCountHostBorderPass{ "Planet.Pass.ShardCountHostBorder" };
        inline constexpr loom::PassKey ShardFinalizeJobPass{ "Planet.Pass.ShardFinalizeJob" };
        inline constexpr loom::PassKey TransferAbsorbedShardPass{ "Planet.Pass.TransferAbsorbedShard" };
        inline constexpr loom::PassKey ClearAbsorbedShardPass{ "Planet.Pass.ClearAbsorbedShard" };
        inline constexpr loom::PassKey RefreshOwnersAfterAbsorbPass{ "Planet.Pass.RefreshOwnersAfterAbsorb" };
        inline constexpr loom::PassKey CountLiveCellsPass{ "Planet.Pass.CountLiveCells" };
        inline constexpr loom::PassKey OffsetLiveCellsPass{ "Planet.Pass.OffsetLiveCells" };
        inline constexpr loom::PassKey ScatterLiveCellsPass{ "Planet.Pass.ScatterLiveCells" };
        inline constexpr loom::PassKey CountFrontPointsPass{ "Planet.Pass.CountFrontPoints" };
        inline constexpr loom::PassKey OffsetFrontPointsPass{ "Planet.Pass.OffsetFrontPoints" };
        inline constexpr loom::PassKey ScatterFrontPointsPass{ "Planet.Pass.ScatterFrontPoints" };
        inline constexpr loom::PassKey SortFrontPointsPass{ "Planet.Pass.SortFrontPoints" };
        inline constexpr loom::PassKey BuildFrontTileCapsPass{ "Planet.Pass.BuildFrontTileCaps" };
        inline constexpr loom::PassKey SumPullPass{ "Planet.Pass.SumPull" };
        inline constexpr loom::PassKey FrontDistanceAndUpliftPass{ "Planet.Pass.FrontDistanceAndUplift" };
        inline constexpr loom::PassKey ApplyMantlePlumesPass{ "Planet.Pass.ApplyMantlePlumes" };
        inline constexpr std::array<loom::PassKey, k_MaxErosionSubsteps> ErodeReliefPasses
        {
            loom::PassKey{ "Planet.Pass.ErodeRelief" },
            loom::PassKey{ "Planet.Pass.ErodeRelief.1" },
            loom::PassKey{ "Planet.Pass.ErodeRelief.2" },
            loom::PassKey{ "Planet.Pass.ErodeRelief.3" },
            loom::PassKey{ "Planet.Pass.ErodeRelief.4" },
            loom::PassKey{ "Planet.Pass.ErodeRelief.5" },
            loom::PassKey{ "Planet.Pass.ErodeRelief.6" },
            loom::PassKey{ "Planet.Pass.ErodeRelief.7" },
        };
        inline constexpr std::array<loom::PassKey, k_MaxErosionSubsteps> ApplyErosionPasses
        {
            loom::PassKey{ "Planet.Pass.ApplyErosion" },
            loom::PassKey{ "Planet.Pass.ApplyErosion.1" },
            loom::PassKey{ "Planet.Pass.ApplyErosion.2" },
            loom::PassKey{ "Planet.Pass.ApplyErosion.3" },
            loom::PassKey{ "Planet.Pass.ApplyErosion.4" },
            loom::PassKey{ "Planet.Pass.ApplyErosion.5" },
            loom::PassKey{ "Planet.Pass.ApplyErosion.6" },
            loom::PassKey{ "Planet.Pass.ApplyErosion.7" },
        };
        inline constexpr std::array<loom::ParamsKey<ErodeReliefParamsHost>, k_MaxErosionSubsteps> ErodeReliefParams
        {
            loom::ParamsKey<ErodeReliefParamsHost>{ "Planet.Params.ErodeRelief.0" },
            loom::ParamsKey<ErodeReliefParamsHost>{ "Planet.Params.ErodeRelief.1" },
            loom::ParamsKey<ErodeReliefParamsHost>{ "Planet.Params.ErodeRelief.2" },
            loom::ParamsKey<ErodeReliefParamsHost>{ "Planet.Params.ErodeRelief.3" },
            loom::ParamsKey<ErodeReliefParamsHost>{ "Planet.Params.ErodeRelief.4" },
            loom::ParamsKey<ErodeReliefParamsHost>{ "Planet.Params.ErodeRelief.5" },
            loom::ParamsKey<ErodeReliefParamsHost>{ "Planet.Params.ErodeRelief.6" },
            loom::ParamsKey<ErodeReliefParamsHost>{ "Planet.Params.ErodeRelief.7" },
        };
        inline constexpr std::array<loom::ParamsKey<ApplyErosionParamsHost>, k_MaxErosionSubsteps> ApplyErosionParams
        {
            loom::ParamsKey<ApplyErosionParamsHost>{ "Planet.Params.ApplyErosion.0" },
            loom::ParamsKey<ApplyErosionParamsHost>{ "Planet.Params.ApplyErosion.1" },
            loom::ParamsKey<ApplyErosionParamsHost>{ "Planet.Params.ApplyErosion.2" },
            loom::ParamsKey<ApplyErosionParamsHost>{ "Planet.Params.ApplyErosion.3" },
            loom::ParamsKey<ApplyErosionParamsHost>{ "Planet.Params.ApplyErosion.4" },
            loom::ParamsKey<ApplyErosionParamsHost>{ "Planet.Params.ApplyErosion.5" },
            loom::ParamsKey<ApplyErosionParamsHost>{ "Planet.Params.ApplyErosion.6" },
            loom::ParamsKey<ApplyErosionParamsHost>{ "Planet.Params.ApplyErosion.7" },
        };
        inline constexpr loom::PassKey ClearPassiveMarginsPass{ "Planet.Pass.ClearPassiveMargins" };
        inline constexpr loom::PassKey ScanPassiveMarginsPass{ "Planet.Pass.ScanPassiveMargins" };
        inline constexpr loom::PassKey DecideRiftPass{ "Planet.Pass.DecideRift" };
        inline constexpr loom::PassKey SplitPlatePass{ "Planet.Pass.SplitPlate" };
        inline constexpr loom::PassKey RefreshOwnersAfterRiftPass{ "Planet.Pass.RefreshOwnersAfterRift" };
        inline constexpr loom::PassKey MovePlatesAndClearCountersPass{ "Planet.Pass.MovePlatesAndClearCounters" };
        inline constexpr loom::PassKey TelemetryPreUpliftPass{ "Planet.Telemetry.PreUplift" };
        inline constexpr loom::PassKey TelemetryPostUpliftPass{ "Planet.Telemetry.PostUplift" };
        inline constexpr loom::PassKey TelemetryPostPlumesPass{ "Planet.Telemetry.PostPlumes" };
        inline constexpr loom::PassKey TelemetryPostErosionPass{ "Planet.Telemetry.PostErosion" };
        inline constexpr loom::PassKey TelemetryPostRiftPass{ "Planet.Telemetry.PostRift" };
        inline constexpr loom::PassKey TelemetryTileOccupancyPass{ "Planet.Telemetry.TileOccupancy" };

        inline constexpr std::array<loom::PassKey, 6> TelemetryPassKeys
        {
            TelemetryPreUpliftPass,
            TelemetryPostUpliftPass,
            TelemetryPostPlumesPass,
            TelemetryPostErosionPass,
            TelemetryPostRiftPass,
            TelemetryTileOccupancyPass,
        };

        inline constexpr std::array<loom::PassKey, 67> SimulationPassKeys
        {
            OwnersPass,
            CountVotesPass,
            SwapToMajorityPass,
            FillGapsPass,
            ClassifyGapsPass,
            FillSpreadingGapsPass,
            RemoveSubductedPass,
            SubductionFrontsPass,
            KillSubductedPass,
            DetectCollisionsPass,
            SelectCollisionPairPass,
            BkeTileInitAndLocalUnionPass,
            BkeStitchSeamsPass,
            BkeFlattenPass,
            MarkTerraneSeedsPass,
            CountTerranePass,
            DecideTransferPass,
            TransferTerraneDirectPass,
            ClearSourceTerranePass,
            ComputeSutureCapSpreadPass,
            NearestSuturePointPass,
            EscapeHistogramPass,
            EscapePrefixSumPass,
            ApplyEscapeAndSurgePass,
            RefreshOwnersAfterCollisionPass,
            ShardTileUnionPass,
            ShardStitchSeamsPass,
            ShardFlattenAndCountPass,
            ShardPickCandidatePass,
            ShardCountHostBorderPass,
            ShardFinalizeJobPass,
            TransferAbsorbedShardPass,
            ClearAbsorbedShardPass,
            RefreshOwnersAfterAbsorbPass,
            CountLiveCellsPass,
            OffsetLiveCellsPass,
            ScatterLiveCellsPass,
            CountFrontPointsPass,
            OffsetFrontPointsPass,
            ScatterFrontPointsPass,
            SortFrontPointsPass,
            BuildFrontTileCapsPass,
            SumPullPass,
            FrontDistanceAndUpliftPass,
            ApplyMantlePlumesPass,
            ErodeReliefPasses[0],
            ApplyErosionPasses[0],
            ErodeReliefPasses[1],
            ApplyErosionPasses[1],
            ErodeReliefPasses[2],
            ApplyErosionPasses[2],
            ErodeReliefPasses[3],
            ApplyErosionPasses[3],
            ErodeReliefPasses[4],
            ApplyErosionPasses[4],
            ErodeReliefPasses[5],
            ApplyErosionPasses[5],
            ErodeReliefPasses[6],
            ApplyErosionPasses[6],
            ErodeReliefPasses[7],
            ApplyErosionPasses[7],
            ClearPassiveMarginsPass,
            ScanPassiveMarginsPass,
            DecideRiftPass,
            SplitPlatePass,
            RefreshOwnersAfterRiftPass,
            MovePlatesAndClearCountersPass,
        };

        inline constexpr std::array<loom::PassKey, 122> AllPassKeys
        {
            InitZeroCountersPass,
            InitTilePageTablePass,
            OwnersPass,
            CountVotesPass,
            SwapToMajorityPass,
            FillGapsPass,
            ClassifyGapsPass,
            FillSpreadingGapsPass,
            RemoveSubductedPass,
            SubductionFrontsPass,
            KillSubductedPass,
            DetectCollisionsPass,
            SelectCollisionPairPass,
            BkeTileInitAndLocalUnionPass,
            BkeStitchSeamsPass,
            BkeFlattenPass,
            MarkTerraneSeedsPass,
            CountTerranePass,
            DecideTransferPass,
            TransferTerraneDirectPass,
            ClearSourceTerranePass,
            ComputeSutureCapSpreadPass,
            NearestSuturePointPass,
            EscapeHistogramPass,
            EscapePrefixSumPass,
            ApplyEscapeAndSurgePass,
            RefreshOwnersAfterCollisionPass,
            ShardTileUnionPass,
            ShardStitchSeamsPass,
            ShardFlattenAndCountPass,
            ShardPickCandidatePass,
            ShardCountHostBorderPass,
            ShardFinalizeJobPass,
            TransferAbsorbedShardPass,
            ClearAbsorbedShardPass,
            RefreshOwnersAfterAbsorbPass,
            CountLiveCellsPass,
            OffsetLiveCellsPass,
            ScatterLiveCellsPass,
            CountFrontPointsPass,
            OffsetFrontPointsPass,
            ScatterFrontPointsPass,
            SortFrontPointsPass,
            BuildFrontTileCapsPass,
            SumPullPass,
            TelemetryPreUpliftPass,
            FrontDistanceAndUpliftPass,
            TelemetryPostUpliftPass,
            ApplyMantlePlumesPass,
            TelemetryPostPlumesPass,
            ErodeReliefPasses[0],
            ApplyErosionPasses[0],
            ErodeReliefPasses[1],
            ApplyErosionPasses[1],
            ErodeReliefPasses[2],
            ApplyErosionPasses[2],
            ErodeReliefPasses[3],
            ApplyErosionPasses[3],
            ErodeReliefPasses[4],
            ApplyErosionPasses[4],
            ErodeReliefPasses[5],
            ApplyErosionPasses[5],
            ErodeReliefPasses[6],
            ApplyErosionPasses[6],
            ErodeReliefPasses[7],
            ApplyErosionPasses[7],
            TelemetryPostErosionPass,
            ClearPassiveMarginsPass,
            ScanPassiveMarginsPass,
            DecideRiftPass,
            SplitPlatePass,
            RefreshOwnersAfterRiftPass,
            TelemetryPostRiftPass,
            TelemetryTileOccupancyPass,
            MovePlatesAndClearCountersPass,
            RenderMapPass,
            RecordPanelPasses[0], RecordPanelPasses[1], RecordPanelPasses[2],
            RecordPanelPasses[3], RecordPanelPasses[4], RecordPanelPasses[5],
            RecordPanelPasses[6], RecordPanelPasses[7], RecordPanelPasses[8],
            RecordPanelPasses[9], RecordPanelPasses[10], RecordPanelPasses[11],
            RecordPanelPasses[12], RecordPanelPasses[13], RecordPanelPasses[14],
            RecordPanelPasses[15], RecordPanelPasses[16], RecordPanelPasses[17],
            RecordConvertPasses[0], RecordConvertPasses[1], RecordConvertPasses[2],
            RecordConvertPasses[3], RecordConvertPasses[4], RecordConvertPasses[5],
            RecordConvertPasses[6], RecordConvertPasses[7], RecordConvertPasses[8],
            RecordConvertPasses[9], RecordConvertPasses[10], RecordConvertPasses[11],
            RecordConvertPasses[12], RecordConvertPasses[13], RecordConvertPasses[14],
            RecordConvertPasses[15], RecordConvertPasses[16], RecordConvertPasses[17],
            DumpHealpixStatePass,
            DumpAfterSwapToMajorityPass,
            DumpAfterFillGapsPass,
            DumpAfterRemoveSubductedPass,
            DumpAfterCollisionPass,
            DumpAfterErosionPass,
            DumpAfterRiftPass,
            CaptureMapPass,
            PresentMapPass,
            UiPass,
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

        struct TilePoolSize
        {
            uint32_t PageEntries;
            uint32_t PoolTiles;
        };

        // Stage A: an identity map over a dense pool (one pool tile per page entry), so the dense initial crust upload
        // and every dense address stay valid. The 1.6 N pool (prep 2: peak 1.41-1.43 N at order 7, 1.20-1.22 N at
        // order 8, plus up to ~0.2 N new in one step) comes with stage C, once the initial crust is packed into tiles.
        [[nodiscard]] TilePoolSize ComputeTilePoolSize(uint32_t point_count, uint32_t plate_count) noexcept
        {
            const uint32_t pageEntries = (point_count / k_TileCells) * plate_count;
            return TilePoolSize{ .PageEntries = pageEntries, .PoolTiles = pageEntries };
        }

        void DeclarePersistentBytes(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes)
        {
            graph.Declare(loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Persistent,
                .Size = loom::SizeSource::Bytes(bytes),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
        }

        void DeclareBuffer(loom::GraphBuilder& graph,
                           loom::ResourceKey<loom::Buffer> key,
                           loom::ResourceLifetime lifetime,
                           planet::BufferExtent extent,
                           planet::StepSize size,
                           loom::CpuAccess cpu)
        {
            const int64_t bytes = static_cast<int64_t>(planet::StepBufferWordCount(extent, size) * sizeof(uint32_t));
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

    std::span<const loom::PassKey> AllPlanetPassKeys() noexcept
    {
        return AllPassKeys;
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
        for (const loom::PassKey& pass : SimulationPassKeys)
        {
            graph.Trigger(pass);
        }
    }

    void TriggerTelemetryStep(loom::Graph& graph)
    {
        for (const loom::PassKey& pass : TelemetryPassKeys)
        {
            graph.Trigger(pass);
        }
    }

    void TriggerInitialLiveView(loom::Graph& graph)
    {
        graph.Trigger(InitZeroCountersPass);
        graph.Trigger(InitTilePageTablePass);
        graph.Trigger(OwnersPass);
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

    void SetErosionSubstepParams(loom::Graph& graph, uint32_t order)
    {
        const uint32_t substepSlots = ErosionSubstepSlotsForOrder(order);

        for (uint32_t substep = 0u; substep < substepSlots; ++substep)
        {
            const ErodeReliefParamsHost erodeParams{ .substep = substep, .substepSlots = substepSlots };
            const ApplyErosionParamsHost applyParams{ .substep = substep, .substepSlots = substepSlots };
            graph.Set(ErodeReliefParams[substep], erodeParams);
            graph.Set(ApplyErosionParams[substep], applyParams);
        }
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

        const int32_t panelCount = config.Stacked ? 3 : 1;
        int32_t triggered = 0;

        for (int32_t stream = 0; stream < config.StreamCount; ++stream)
        {
            const int32_t base = stream * k_MaxRecordPanels;

            for (int32_t panel = 0; panel < panelCount; ++panel)
            {
                graph.Trigger(RecordPanelPasses[base + panel]);
                graph.Trigger(RecordConvertPasses[base + panel]);
                triggered += 2;
            }
        }

        return triggered;
    }

    int32_t ExpectedSimulationPassCount(const PlanetGraphConfig& config) noexcept
    {
        const int32_t erosionPasses = static_cast<int32_t>(ErosionSubstepSlotsForOrder(config.HealpixOrder) * 2u);
        const int32_t corePasses = config.FrozenReferenceCrust ? 38 : 49;
        const int32_t telemetryPasses = config.EnableTelemetry ? 6 : 0;
        return corePasses + erosionPasses + telemetryPasses;
    }

    void RegisterPlanetGraph(loom::GraphBuilder& graph,
                             const PlanetGraphConfig& config,
                             const PlanetGraphCallbacks& callbacks)
    {
        const uint32_t pointCount = static_cast<uint32_t>(planet::HealpixPixelCount(config.HealpixOrder));
        const planet::StepSize size{ pointCount, config.PlateCount };
        const int32_t points = static_cast<int32_t>(pointCount);
        const int32_t plates = static_cast<int32_t>(config.PlateCount);
        const int32_t liveThreads = static_cast<int32_t>(planet::LiveGroupCount(size) * planet::k_LiveGroupSize);

        graph.Pin("CRUST_FLAG_BYTES", loom::AxisValue::Boolean(config.UseByteCrustFlags));

        // Imported uniform buffers
        graph.Import(loom::BufferImportDeclaration{ .Key = StepParams, .ByteSize = static_cast<int64_t>(sizeof(StepParamsHost)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = Pass3Constants, .ByteSize = static_cast<int64_t>(sizeof(Pass3ParamsHost)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = UpliftConstants, .ByteSize = static_cast<int64_t>(sizeof(UpliftParamsHost)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = ShapingConstants, .ByteSize = static_cast<int64_t>(sizeof(ShapingParamsHost)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = MovePlatesConstants, .ByteSize = static_cast<int64_t>(sizeof(MovePlatesParamsHost)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = PlumeConstants, .ByteSize = static_cast<int64_t>(sizeof(PlumeParamsHost)) });
        graph.Import(loom::BufferImportDeclaration{ .Key = RenderMapConstants, .ByteSize = static_cast<int64_t>(sizeof(RenderMapParamsHost)) });

        if (config.LiveMode)
        {
            graph.Import(loom::BufferImportDeclaration{ .Key = PresentConstants, .ByteSize = static_cast<int64_t>(sizeof(PresentMapParamsHost)) });
        }

        // The crust pool is sized in tiles: stage A keeps it dense (see ComputeTilePoolSize)
        const TilePoolSize tilePool = ComputeTilePoolSize(pointCount, config.PlateCount);
        const int64_t poolCells = static_cast<int64_t>(tilePool.PoolTiles) * static_cast<int64_t>(k_TileCells);

        // 8 imported persistent state buffers
        const int64_t flagBytes = poolCells * (config.UseByteCrustFlags ? 1 : 4);
        const int64_t stateBytes = poolCells * 16;
        const int64_t rotBytes = static_cast<int64_t>(config.PlateCount) * 3 * 16;
        const int64_t plateVec4Bytes = static_cast<int64_t>(config.PlateCount) * 16;
        const int64_t plateWordBytes = static_cast<int64_t>(config.PlateCount) * 4;
        const int64_t pointIntBytes = static_cast<int64_t>(pointCount) * 4;

        graph.Import(loom::BufferImportDeclaration{ .Key = CrustFlags, .ByteSize = flagBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = CrustState, .ByteSize = stateBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Rotations, .ByteSize = rotBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PoleRates, .ByteSize = plateVec4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PlateRift, .ByteSize = plateVec4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PlateCapCenters, .ByteSize = plateVec4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PlateCapSpread, .ByteSize = plateWordBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PreviousPlate, .ByteSize = pointIntBytes });

        // Tile allocator buffers: Loom owns them, and the init passes fill them (no host data)
        const int64_t wordBytes = static_cast<int64_t>(sizeof(uint32_t));
        DeclarePersistentBytes(graph, TilePageTable, static_cast<int64_t>(tilePool.PageEntries) * wordBytes);
        DeclarePersistentBytes(graph, TileAllocator, static_cast<int64_t>(k_TileAllocatorWords) * wordBytes);
        DeclarePersistentBytes(graph, FreeTiles, static_cast<int64_t>(tilePool.PoolTiles) * wordBytes);
        DeclarePersistentBytes(graph, ReturnedTiles, static_cast<int64_t>(tilePool.PoolTiles) * wordBytes);

        // 11 declared persistent counter buffers
        DeclareBuffer(graph, PairVotes, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesSquared, size);
        DeclareBuffer(graph, LowVotes, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesSquared, size);
        DeclareBuffer(graph, CollisionPairCount, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesSquared, size);
        DeclareBuffer(graph, CollisionPairSpeedSum, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesSquared, size);
        DeclareBuffer(graph, CollisionPairDeepCount, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesSquared, size);
        DeclareBuffer(graph, PlateLiveCursor, loom::ResourceLifetime::Persistent, planet::BufferExtent::Plates, size);
        DeclareBuffer(graph, PlateFrontPointCount, loom::ResourceLifetime::Persistent, planet::BufferExtent::Plates, size);
        DeclareBuffer(graph, PlateFrontPointCursor, loom::ResourceLifetime::Persistent, planet::BufferExtent::Plates, size);
        DeclareBuffer(graph, PlateContinentalCount, loom::ResourceLifetime::Persistent, planet::BufferExtent::Plates, size);
        DeclareBuffer(graph, PlateCounters, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesTimes4, size);
        DeclareBuffer(graph, PlatePositionHigh, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesTimes4, size);
        DeclareBuffer(graph, PlatePull, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesTimes3, size);
        DeclareBuffer(graph, PlateIncubation, loom::ResourceLifetime::Persistent, planet::BufferExtent::Plates, size);
        DeclareBuffer(graph, PlateRiftMode, loom::ResourceLifetime::Persistent, planet::BufferExtent::Plates, size);
        DeclareBuffer(graph, PassiveMarginStats, loom::ResourceLifetime::Frame, planet::BufferExtent::PassiveMarginStats, size);

        const bool interactive = config.LiveMode || config.InteractiveControl;
        const bool persistDisplayBuffers = interactive || config.EnableStateDump || config.Record.Enabled;

        // When interactive or state dumps are enabled, RenderMapCS / pre-subduction stage dumps read
        // Owners/FrontData/CellFronts before subduction fronts (RemoveSubductedCS / SubductionFrontsCS) write them,
        // so keep them persistent.
        const loom::ResourceLifetime displayLifetime =
            persistDisplayBuffers ? loom::ResourceLifetime::Persistent : loom::ResourceLifetime::Frame;

        // 21 declared scratch / live-persistent buffers
        DeclareBuffer(graph, Owners, displayLifetime, planet::BufferExtent::PointsTimes4, size, loom::CpuAccess::Readback);
        DeclareBuffer(graph, FrontData, displayLifetime, planet::BufferExtent::PointsTimes4, size);
        DeclareBuffer(graph, CollisionJob, loom::ResourceLifetime::Frame, planet::BufferExtent::CollideJob, size, loom::CpuAccess::Readback);
        DeclareBuffer(graph, CollideDispatch, loom::ResourceLifetime::Frame, planet::BufferExtent::CollideDispatch, size);
        DeclareBuffer(graph, CollideScratchCounters, loom::ResourceLifetime::Frame, planet::BufferExtent::CollideCounters, size);
        DeclareBuffer(graph, SuturePositionSum, loom::ResourceLifetime::Frame, planet::BufferExtent::SignedVec3, size);
        DeclareBuffer(graph, EscapeHistogram, loom::ResourceLifetime::Frame, planet::BufferExtent::EscapeHistogram, size);
        DeclareBuffer(graph, BkeParent, loom::ResourceLifetime::Frame, planet::BufferExtent::HalfPoints, size);
        DeclareBuffer(graph, BkeMask, loom::ResourceLifetime::Frame, planet::BufferExtent::HalfPoints, size);
        DeclareBuffer(graph, BkeSeedFlag, loom::ResourceLifetime::Frame, planet::BufferExtent::HalfPoints, size);
        DeclareBuffer(graph, SuturePoints, loom::ResourceLifetime::Frame, planet::BufferExtent::PointsTimes4, size);
        DeclareBuffer(graph, SutureDistance, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);

        if (!config.FrozenReferenceCrust)
        {
            DeclareBuffer(graph, GapSource, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);
            DeclareBuffer(graph, ShardParent, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);
            DeclareBuffer(graph, ShardSize, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);
            DeclareBuffer(graph, ShardContCount, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);
            DeclareBuffer(graph, ShardPlateTotals, loom::ResourceLifetime::Frame, planet::BufferExtent::ShardPlateTotals, size);
            DeclareBuffer(graph, ShardBorderVotes, loom::ResourceLifetime::Frame, planet::BufferExtent::Plates, size);
            DeclareBuffer(graph, ShardJob, loom::ResourceLifetime::Frame, planet::BufferExtent::ShardJob, size);
            DeclareBuffer(graph, ShardDispatch, loom::ResourceLifetime::Frame, planet::BufferExtent::IndirectDispatch, size);
        }
        DeclareBuffer(graph, LiveGroupCounts, loom::ResourceLifetime::Frame, planet::BufferExtent::LiveGroups, size);
        DeclareBuffer(graph, PlateLiveOffset, loom::ResourceLifetime::Frame, planet::BufferExtent::PlatesPlusOne, size);
        DeclareBuffer(graph, LiveDispatch, loom::ResourceLifetime::Frame, planet::BufferExtent::IndirectDispatch, size);
        DeclareBuffer(graph, LiveCell, loom::ResourceLifetime::Frame, planet::BufferExtent::Cells, size);
        DeclareBuffer(graph, PlateFrontPointOffset, loom::ResourceLifetime::Frame, planet::BufferExtent::PlatesPlusOne, size, loom::CpuAccess::Readback);
        DeclareBuffer(graph, FrontTileDispatch, loom::ResourceLifetime::Frame, planet::BufferExtent::IndirectDispatch, size);
        DeclareBuffer(graph, FrontPoints, loom::ResourceLifetime::Frame, planet::BufferExtent::PointsTimes4, size);
        DeclareBuffer(graph, FrontTileCaps, loom::ResourceLifetime::Frame, planet::BufferExtent::FrontTilesTimes4, size);
        DeclareBuffer(graph, CellFronts, displayLifetime, planet::BufferExtent::CellsTimes2, size);
        DeclareBuffer(graph, RiftJob, loom::ResourceLifetime::Frame, planet::BufferExtent::CollideJob, size);
        DeclareBuffer(graph, ErodedRelief, loom::ResourceLifetime::Frame, planet::BufferExtent::Cells, size);
        DeclareBuffer(graph, RiftDispatch, loom::ResourceLifetime::Frame, planet::BufferExtent::IndirectDispatch, size);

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

            // 0b. Map every (plate, tile) page entry to its own pool tile (stage A identity map)
            seq.AddDispatch(InitTilePageTablePass, initPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::InitTilePageTableCS;
                pass.Shader(k_Module, "InitTilePageTableCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::TilePageTable, TilePageTable);
                pass.DispatchThreads(static_cast<int32_t>(tilePool.PageEntries), 1, 1);
            });

            // The 1D HEALPix state dump (planet.dump_state): one pass at the end of the sequence, and one stage pass
            // after each pass that kills, creates or reassigns cells. All are OnTrigger and write the same buffer.
            // Note: stages placed before subduction fronts (after_swap_to_majority, after_fill_gaps) read FrontData
            // from step N-1 because FrontData is Persistent and written in RemoveSubductedCS / SubductionFrontsCS.
            const auto dumpState = [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::DumpHealpixStateCS;
                pass.Shader(k_Module, "DumpHealpixStateCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::RenderMapConstants, RenderMapConstants);
                pass.Bind(ep::ShapingConstants, ShapingConstants);
                pass.Bind(ep::PlumeConstants, PlumeConstants);
                pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::CrustStateIn, CrustState);
                pass.Bind(ep::FrontDataIn, FrontData);
                pass.Bind(ep::HealpixStateDump, HealpixStateDump, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::OwnersIn, Owners);
                pass.DispatchThreads(points, 1, 1);
            };

            const auto addStageDump = [&](loom::PassKey key)
            {
                if (config.EnableStateDump)
                {
                    seq.AddDispatch(key, loom::RunPolicy::OnTrigger, k_Queue, dumpState);
                }
            };

            // 1. OwnersCS
            seq.AddDispatch(OwnersPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::OwnersCS;
                pass.Shader(k_Module, "OwnersCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::CrustStateIn, CrustState);
                pass.Bind(ep::Owners, Owners, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::PlateCapCenters, PlateCapCenters, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::PlateCapSpreadIn, PlateCapSpread);
                pass.Bind(ep::PreviousPlateIn, PreviousPlate);
                pass.Bind(ep::Rotations, Rotations);
                pass.DispatchThreads(points, 1, 1);
            });

            // 2. CountVotesCS
            seq.AddDispatch(CountVotesPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::CountVotesCS;
                pass.Shader(k_Module, "CountVotesCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::LowVotes, LowVotes);
                pass.Bind(ep::OwnersIn, Owners);
                pass.Bind(ep::PairVotes, PairVotes);
                pass.DispatchThreads(points, 1, 1);
            });

            // 3. SwapToMajorityCS
            seq.AddDispatch(SwapToMajorityPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::SwapToMajorityCS;
                pass.Shader(k_Module, "SwapToMajorityCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::LowVotesIn, LowVotes);
                pass.Bind(ep::Owners, Owners);
                pass.Bind(ep::PairVotesIn, PairVotes);
                pass.DispatchThreads(points, 1, 1);
            });

            addStageDump(DumpAfterSwapToMajorityPass);

            // 4. Gaps. The reference run gives every gap new crust. The other runs classify the gaps first, and give
            // new crust only where the plates spread apart (ClassifyGapsCS, FillSpreadingGapsCS).
            if (config.FrozenReferenceCrust)
            {
                seq.AddDispatch(FillGapsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::FillGapsCS;
                    pass.Shader(k_Module, "FillGapsCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::Pass3Constants, Pass3Constants);
                    pass.Bind(ep::SomeVariants::CrustFlags, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                    pass.Bind(ep::CrustState, CrustState);
                    pass.Bind(ep::Owners, Owners);
                    pass.Bind(ep::PreviousPlate, PreviousPlate);
                    pass.Bind(ep::Rotations, Rotations);
                    pass.DispatchThreads(points, 1, 1);
                });
            }
            else
            {
                seq.AddDispatch(ClassifyGapsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ClassifyGapsCS;
                    pass.Shader(k_Module, "ClassifyGapsCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::OwnersIn, Owners);
                    pass.Bind(ep::PreviousPlateIn, PreviousPlate);
                    pass.Bind(ep::Rotations, Rotations);
                    pass.Bind(ep::PoleRatesIn, PoleRates);
                    pass.Bind(ep::GapSource, GapSource, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(points, 1, 1);
                });

                seq.AddDispatch(FillSpreadingGapsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::FillSpreadingGapsCS;
                    pass.Shader(k_Module, "FillSpreadingGapsCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::Pass3Constants, Pass3Constants);
                    pass.Bind(ep::SomeVariants::CrustFlags, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                    pass.Bind(ep::CrustState, CrustState);
                    pass.Bind(ep::Owners, Owners);
                    pass.Bind(ep::PreviousPlate, PreviousPlate);
                    pass.Bind(ep::Rotations, Rotations);
                    pass.Bind(ep::GapSourceIn, GapSource);
                    pass.DispatchThreads(points, 1, 1);
                });
            }

            addStageDump(DumpAfterFillGapsPass);

            // 5. Subduction. The reference runs kill per world point, as the frozen reference does. The other runs
            // write the fronts first, then kill per lattice cell (KillSubductedCS), which reaches every cell.
            if (config.FrozenReferenceCrust)
            {
                seq.AddDispatch(RemoveSubductedPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::RemoveSubductedCS;
                    pass.Shader(k_Module, "RemoveSubductedCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::Pass3Constants, Pass3Constants);
                    pass.Bind(ep::SomeVariants::CrustFlags, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                    pass.Bind(ep::CrustStateIn, CrustState);
                    pass.Bind(ep::FrontData, FrontData, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::OwnersIn, Owners);
                    pass.Bind(ep::PoleRatesIn, PoleRates);
                    pass.DispatchThreads(points, 1, 1);
                });
            }
            else
            {
                seq.AddDispatch(SubductionFrontsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::SubductionFrontsCS;
                    pass.Shader(k_Module, "SubductionFrontsCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::Pass3Constants, Pass3Constants);
                    pass.Bind(ep::ShapingConstants, ShapingConstants);
                    pass.Bind(ep::SomeVariants::CrustFlags, CrustFlags, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::CrustStateIn, CrustState);
                    pass.Bind(ep::FrontData, FrontData, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::OwnersIn, Owners);
                    pass.Bind(ep::PoleRatesIn, PoleRates);
                    pass.DispatchThreads(points, 1, 1);
                });

                seq.AddDispatch(KillSubductedPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::KillSubductedCS;
                    pass.Shader(k_Module, "KillSubductedCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::Pass3Constants, Pass3Constants);
                    pass.Bind(ep::ShapingConstants, ShapingConstants);
                    pass.Bind(ep::SomeVariants::CrustFlags, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                    pass.Bind(ep::CrustStateIn, CrustState);
                    pass.Bind(ep::OwnersIn, Owners);
                    pass.Bind(ep::PoleRatesIn, PoleRates);
                    pass.Bind(ep::Rotations, Rotations);
                    pass.Bind(ep::PlateCapCenters, PlateCapCenters, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::PlateCapSpreadIn, PlateCapSpread);
                    pass.DispatchThreads(liveThreads, 1, 1);
                });
            }

            addStageDump(DumpAfterRemoveSubductedPass);

            // 6. DetectCollisionsCS
            seq.AddDispatch(DetectCollisionsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::DetectCollisionsCS;
                pass.Shader(k_Module, "DetectCollisionsCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::CollisionPairCount, CollisionPairCount);
                pass.Bind(ep::CollisionPairDeepCount, CollisionPairDeepCount);
                pass.Bind(ep::CollisionPairSpeedSum, CollisionPairSpeedSum);
                pass.Bind(ep::OwnersIn, Owners);
                pass.Bind(ep::PoleRatesIn, PoleRates);
                pass.DispatchThreads(points, 1, 1);
            });

            // 7. SelectCollisionPairCS
            seq.AddDispatch(SelectCollisionPairPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::SelectCollisionPairCS;
                pass.Shader(k_Module, "SelectCollisionPairCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::CollideDispatch, CollideDispatch, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::CollisionJob, CollisionJob, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::CollisionPairCountIn, CollisionPairCount);
                pass.Bind(ep::CollisionPairDeepCountIn, CollisionPairDeepCount);
                pass.Bind(ep::CollisionPairSpeedSumIn, CollisionPairSpeedSum);
                pass.Bind(ep::EscapeHistogram, EscapeHistogram, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::SuturePositionSum, SuturePositionSum, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(1, 1, 1);
            });

            // 8. BkeTileInitAndLocalUnionCS
            seq.AddDispatch(BkeTileInitAndLocalUnionPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::BkeTileInitAndLocalUnionCS;
                pass.Shader(k_Module, "BkeTileInitAndLocalUnionCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::SomeVariants::CrustFlagsPackedIn, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::BkeMask, BkeMask, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::BkeParent, BkeParent, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::BkeSeedFlag, BkeSeedFlag, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::CollisionJobIn, CollisionJob);
                pass.DispatchIndirect(CollideDispatch, 0);
            });

            // 9. BkeStitchSeamsCS
            seq.AddDispatch(BkeStitchSeamsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::BkeStitchSeamsCS;
                pass.Shader(k_Module, "BkeStitchSeamsCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::BkeMask, BkeMask, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::BkeParent, BkeParent);
                pass.DispatchIndirect(CollideDispatch, 0);
            });

            // 10. BkeFlattenCS
            seq.AddDispatch(BkeFlattenPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::BkeFlattenCS;
                pass.Shader(k_Module, "BkeFlattenCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::BkeMask, BkeMask, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::BkeParent, BkeParent);
                pass.DispatchIndirect(CollideDispatch, 12);
            });

            // 11. MarkTerraneSeedsCS
            seq.AddDispatch(MarkTerraneSeedsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::MarkTerraneSeedsCS;
                pass.Shader(k_Module, "MarkTerraneSeedsCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::BkeParent, BkeParent, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::BkeSeedFlag, BkeSeedFlag);
                pass.Bind(ep::CollisionJobIn, CollisionJob);
                pass.Bind(ep::OwnersIn, Owners);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            // 12. CountTerraneCS
            seq.AddDispatch(CountTerranePass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::CountTerraneCS;
                pass.Shader(k_Module, "CountTerraneCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::BkeMask, BkeMask, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::BkeParent, BkeParent, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::BkeSeedFlag, BkeSeedFlag, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters);
                pass.DispatchIndirect(CollideDispatch, 12);
            });

            // 13. DecideTransferCS
            seq.AddDispatch(DecideTransferPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::DecideTransferCS;
                pass.Shader(k_Module, "DecideTransferCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::CollisionJob, CollisionJob);
                pass.DispatchIndirect(CollideDispatch, 36);
            });

            // 14. TransferTerraneDirectCS
            seq.AddDispatch(TransferTerraneDirectPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::TransferTerraneDirectCS;
                pass.Shader(k_Module, "TransferTerraneDirectCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::SomeVariants::CrustFlags, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.Bind(ep::BkeMask, BkeMask, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::BkeParent, BkeParent, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::BkeSeedFlag, BkeSeedFlag, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters);
                pass.Bind(ep::CollisionJobIn, CollisionJob);
                pass.Bind(ep::CrustState, CrustState);
                pass.Bind(ep::Rotations, Rotations);
                pass.Bind(ep::SuturePoints, SuturePoints, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::SuturePositionSum, SuturePositionSum);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            // 15. ClearSourceTerraneCS
            seq.AddDispatch(ClearSourceTerranePass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ClearSourceTerraneCS;
                pass.Shader(k_Module, "ClearSourceTerraneCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::SomeVariants::CrustFlags, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.Bind(ep::BkeMask, BkeMask, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::BkeParent, BkeParent, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::BkeSeedFlag, BkeSeedFlag, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::CollisionJob, CollisionJob);
                pass.Bind(ep::SuturePositionSum, SuturePositionSum, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            // 16. ComputeSutureCapSpreadCS
            seq.AddDispatch(ComputeSutureCapSpreadPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ComputeSutureCapSpreadCS;
                pass.Shader(k_Module, "ComputeSutureCapSpreadCS");
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::CollisionJob, CollisionJob);
                pass.Bind(ep::SuturePoints, SuturePoints, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 36);
            });

            // 17. NearestSuturePointCS
            seq.AddDispatch(NearestSuturePointPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::NearestSuturePointCS;
                pass.Shader(k_Module, "NearestSuturePointCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::CollisionJobIn, CollisionJob);
                pass.Bind(ep::SutureDistance, SutureDistance, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::SuturePoints, SuturePoints, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            // 18. EscapeHistogramCS
            seq.AddDispatch(EscapeHistogramPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EscapeHistogramCS;
                pass.Shader(k_Module, "EscapeHistogramCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::CollisionJobIn, CollisionJob);
                pass.Bind(ep::EscapeHistogram, EscapeHistogram);
                pass.Bind(ep::SutureDistance, SutureDistance, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            // 19. EscapePrefixSumCS
            seq.AddDispatch(EscapePrefixSumPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EscapePrefixSumCS;
                pass.Shader(k_Module, "EscapePrefixSumCS");
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::CollisionJob, CollisionJob);
                pass.Bind(ep::EscapeHistogram, EscapeHistogram, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 36);
            });

            // 20. ApplyEscapeAndSurgeCS
            seq.AddDispatch(ApplyEscapeAndSurgePass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ApplyEscapeAndSurgeCS;
                pass.Shader(k_Module, "ApplyEscapeAndSurgeCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::Pass3Constants, Pass3Constants);
                pass.Bind(ep::SomeVariants::CrustFlags, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::CollisionJobIn, CollisionJob);
                pass.Bind(ep::CrustState, CrustState);
                pass.Bind(ep::SutureDistance, SutureDistance, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            // 21. RefreshOwnersAfterCollisionCS
            seq.AddDispatch(RefreshOwnersAfterCollisionPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::RefreshOwnersAfterCollisionCS;
                pass.Shader(k_Module, "RefreshOwnersAfterCollisionCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::CollisionJobIn, CollisionJob);
                pass.Bind(ep::Owners, Owners);
                pass.Bind(ep::PlateCapCenters, PlateCapCenters);
                pass.Bind(ep::PreviousPlate, PreviousPlate);
                pass.Bind(ep::Rotations, Rotations);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            addStageDump(DumpAfterCollisionPass);

            // 21a. Disconnected shard absorption and tiny-plate retirement (ShardAbsorb.slang).
            // Welds at most one eligible small shard or tiny plate per step into its longest-shared-border host.
            if (!config.FrozenReferenceCrust)
            {
                seq.AddDispatch(ShardTileUnionPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardTileUnionCS;
                    pass.Shader(k_Module, "ShardTileUnionCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::OwnersIn, Owners);
                    pass.Bind(ep::ShardBorderVotes, ShardBorderVotes, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::ShardContCount, ShardContCount, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::ShardJob, ShardJob, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::ShardParent, ShardParent, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::ShardPlateTotals, ShardPlateTotals, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::ShardSize, ShardSize, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(points, 1, 1);
                });

                seq.AddDispatch(ShardStitchSeamsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardStitchSeamsCS;
                    pass.Shader(k_Module, "ShardStitchSeamsCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::OwnersIn, Owners);
                    pass.Bind(ep::ShardParent, ShardParent);
                    pass.DispatchThreads(points, 1, 1);
                });

                seq.AddDispatch(ShardFlattenAndCountPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardFlattenAndCountCS;
                    pass.Shader(k_Module, "ShardFlattenAndCountCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::OwnersIn, Owners);
                    pass.Bind(ep::ShardContCount, ShardContCount);
                    pass.Bind(ep::ShardParent, ShardParent);
                    pass.Bind(ep::ShardPlateTotals, ShardPlateTotals);
                    pass.Bind(ep::ShardSize, ShardSize);
                    pass.DispatchThreads(points, 1, 1);
                });

                seq.AddDispatch(ShardPickCandidatePass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardPickCandidateCS;
                    pass.Shader(k_Module, "ShardPickCandidateCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::OwnersIn, Owners);
                    pass.Bind(ep::ShardContCountIn, ShardContCount);
                    pass.Bind(ep::ShardJob, ShardJob);
                    pass.Bind(ep::ShardParentIn, ShardParent);
                    pass.Bind(ep::ShardPlateTotalsIn, ShardPlateTotals);
                    pass.Bind(ep::ShardSizeIn, ShardSize);
                    pass.DispatchThreads(points, 1, 1);
                });

                seq.AddDispatch(ShardCountHostBorderPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardCountHostBorderCS;
                    pass.Shader(k_Module, "ShardCountHostBorderCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::OwnersIn, Owners);
                    pass.Bind(ep::ShardBorderVotes, ShardBorderVotes);
                    pass.Bind(ep::ShardJobIn, ShardJob);
                    pass.Bind(ep::ShardParentIn, ShardParent);
                    pass.Bind(ep::ShardSizeIn, ShardSize);
                    pass.DispatchThreads(points, 1, 1);
                });

                seq.AddDispatch(ShardFinalizeJobPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardFinalizeJobCS;
                    pass.Shader(k_Module, "ShardFinalizeJobCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::OwnersIn, Owners);
                    pass.Bind(ep::PlateCapCenters, PlateCapCenters);
                    pass.Bind(ep::ShardBorderVotesIn, ShardBorderVotes);
                    pass.Bind(ep::ShardDispatch, ShardDispatch, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::ShardJob, ShardJob);
                    pass.Bind(ep::ShardPlateTotalsIn, ShardPlateTotals);
                    pass.Bind(ep::ShardSizeIn, ShardSize);
                    pass.DispatchThreads(1, 1, 1);
                });

                seq.AddDispatch(TransferAbsorbedShardPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TransferAbsorbedShardCS;
                    pass.Shader(k_Module, "TransferAbsorbedShardCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::SomeVariants::CrustFlags, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                    pass.Bind(ep::CrustState, CrustState);
                    pass.Bind(ep::OwnersIn, Owners);
                    pass.Bind(ep::Rotations, Rotations);
                    pass.Bind(ep::ShardJobIn, ShardJob);
                    pass.Bind(ep::ShardParentIn, ShardParent);
                    pass.DispatchIndirect(ShardDispatch, 0);
                });

                seq.AddDispatch(ClearAbsorbedShardPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ClearAbsorbedShardCS;
                    pass.Shader(k_Module, "ClearAbsorbedShardCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::SomeVariants::CrustFlags, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                    pass.Bind(ep::OwnersIn, Owners);
                    pass.Bind(ep::Rotations, Rotations);
                    pass.Bind(ep::ShardJobIn, ShardJob);
                    pass.Bind(ep::ShardParentIn, ShardParent);
                    pass.DispatchIndirect(ShardDispatch, 0);
                });

                seq.AddDispatch(RefreshOwnersAfterAbsorbPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::RefreshOwnersAfterAbsorbCS;
                    pass.Shader(k_Module, "RefreshOwnersAfterAbsorbCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::Owners, Owners);
                    pass.Bind(ep::PreviousPlate, PreviousPlate);
                    pass.Bind(ep::Rotations, Rotations);
                    pass.Bind(ep::ShardJobIn, ShardJob);
                    pass.Bind(ep::ShardParentIn, ShardParent);
                    pass.DispatchIndirect(ShardDispatch, 0);
                });
            }

            // 22. CountLiveCellsCS
            seq.AddDispatch(CountLiveCellsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::CountLiveCellsCS;
                pass.Shader(k_Module, "CountLiveCellsCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::SomeVariants::CrustFlagsPackedIn, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::LiveGroupCounts, LiveGroupCounts, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::PlateCapCenters, PlateCapCenters, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::PlateCapSpreadIn, PlateCapSpread);
                pass.Bind(ep::PlateContinentalCount, PlateContinentalCount);
                pass.Bind(ep::PlateCounters, PlateCounters);
                pass.Bind(ep::PlatePositionHigh, PlatePositionHigh);
                pass.DispatchThreads(liveThreads, 1, 1);
            });

            // 23. OffsetLiveCellsCS
            seq.AddDispatch(OffsetLiveCellsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::OffsetLiveCellsCS;
                pass.Shader(k_Module, "OffsetLiveCellsCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::LiveDispatch, LiveDispatch, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::PlateCapCenters, PlateCapCenters);
                pass.Bind(ep::PlateCapSpread, PlateCapSpread);
                pass.Bind(ep::PlateCountersIn, PlateCounters);
                pass.Bind(ep::PlatePositionHighIn, PlatePositionHigh);
                pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(1, 1, 1);
            });

            // 24. ScatterLiveCellsCS
            seq.AddDispatch(ScatterLiveCellsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ScatterLiveCellsCS;
                pass.Shader(k_Module, "ScatterLiveCellsCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::SomeVariants::CrustFlagsPackedIn, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::LiveGroupCounts, LiveGroupCounts, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::PlateCapCenters, PlateCapCenters, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::PlateCapSpread, PlateCapSpread);
                pass.Bind(ep::PlateLiveCursor, PlateLiveCursor);
                pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                pass.DispatchThreads(liveThreads, 1, 1);
            });

            // 25. CountFrontPointsCS (after RefreshOwnersAfterCollisionCS so PlateFrontPointCount matches post-collision Owners)
            seq.AddDispatch(CountFrontPointsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::CountFrontPointsCS;
                pass.Shader(k_Module, "CountFrontPointsCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::FrontDataIn, FrontData);
                pass.Bind(ep::OwnersIn, Owners);
                pass.Bind(ep::PlateFrontPointCount, PlateFrontPointCount);
                pass.DispatchThreads(points, 1, 1);
            });

            // 26. OffsetFrontPointsCS
            seq.AddDispatch(OffsetFrontPointsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::OffsetFrontPointsCS;
                pass.Shader(k_Module, "OffsetFrontPointsCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::FrontTileDispatch, FrontTileDispatch, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::PlateFrontPointCountIn, PlateFrontPointCount);
                pass.Bind(ep::PlateFrontPointOffset, PlateFrontPointOffset, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(1, 1, 1);
            });

            // 27. ScatterFrontPointsCS
            seq.AddDispatch(ScatterFrontPointsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ScatterFrontPointsCS;
                pass.Shader(k_Module, "ScatterFrontPointsCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::FrontDataIn, FrontData);
                pass.Bind(ep::FrontPoints, FrontPoints, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::OwnersIn, Owners);
                pass.Bind(ep::PlateFrontPointCursor, PlateFrontPointCursor);
                pass.Bind(ep::PlateFrontPointOffset, PlateFrontPointOffset, loom::AccessModifier::ReadOnly);
                pass.DispatchThreads(points, 1, 1);
            });

            // 28. SortFrontPointsCS
            seq.AddDispatch(SortFrontPointsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::SortFrontPointsCS;
                pass.Shader(k_Module, "SortFrontPointsCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::FrontPoints, FrontPoints);
                pass.Bind(ep::PlateFrontPointOffset, PlateFrontPointOffset, loom::AccessModifier::ReadOnly);
                pass.DispatchThreads(plates * static_cast<int32_t>(planet::k_SortGroupSize), 1, 1);
            });

            // 29. BuildFrontTileCapsCS
            seq.AddDispatch(BuildFrontTileCapsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::BuildFrontTileCapsCS;
                pass.Shader(k_Module, "BuildFrontTileCapsCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::FrontPoints, FrontPoints, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::FrontTileCaps, FrontTileCaps, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::PlateFrontPointOffset, PlateFrontPointOffset, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(FrontTileDispatch, 0);
            });

            // 30. SumPullCS
            seq.AddDispatch(SumPullPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::SumPullCS;
                pass.Shader(k_Module, "SumPullCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::FrontDataIn, FrontData);
                pass.Bind(ep::OwnersIn, Owners);
                pass.Bind(ep::PlateCountersIn, PlateCounters);
                pass.Bind(ep::PlatePositionHighIn, PlatePositionHigh);
                pass.Bind(ep::PlatePull, PlatePull);
                pass.Bind(ep::Rotations, Rotations);
                pass.DispatchThreads(points, 1, 1);
            });

            if (telemetryEnabled)
            {
                const auto telemetryPreUplift = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryPreUpliftCS;
                    pass.Shader(k_Module, "TelemetryPreUpliftCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::CollisionJobIn, CollisionJob);
                    pass.Bind(ep::CrustStateIn, CrustState);
                    pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::TelemetryCellSnap, TelemetryCellSnap, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::TelemetryCounters, TelemetryCounters);
                    pass.DispatchIndirect(LiveDispatch, 0);
                };
                seq.AddDispatch(TelemetryPreUpliftPass, simPolicy, k_Queue, telemetryPreUplift);
            }

            // 31. FrontDistanceAndUpliftCS
            seq.AddDispatch(FrontDistanceAndUpliftPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::FrontDistanceAndUpliftCS;
                pass.Shader(k_Module, "FrontDistanceAndUpliftCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::UpliftConstants, UpliftConstants);
                pass.Bind(ep::ShapingConstants, ShapingConstants);
                pass.Bind(ep::SomeVariants::CrustFlags, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.Bind(ep::CellFronts, CellFronts, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::CrustState, CrustState);
                pass.Bind(ep::FrontDataIn, FrontData);
                pass.Bind(ep::FrontPoints, FrontPoints, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::FrontTileCaps, FrontTileCaps, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::PlateFrontPointOffset, PlateFrontPointOffset, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::Rotations, Rotations);
                pass.DispatchIndirect(LiveDispatch, 0);
            });

            if (telemetryEnabled)
            {
                const auto telemetryPostUplift = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryPostUpliftCS;
                    pass.Shader(k_Module, "TelemetryPostUpliftCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::CrustStateIn, CrustState);
                    pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::TelemetryCellSnap, TelemetryCellSnap);
                    pass.Bind(ep::TelemetryCounters, TelemetryCounters);
                    pass.DispatchIndirect(LiveDispatch, 0);
                };
                seq.AddDispatch(TelemetryPostUpliftPass, simPolicy, k_Queue, telemetryPostUplift);
            }

            // 32. ApplyMantlePlumesCS (after FrontDistanceAndUpliftCS, before MovePlatesAndClearCountersCS)
            seq.AddDispatch(ApplyMantlePlumesPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ApplyMantlePlumesCS;
                pass.Shader(k_Module, "ApplyMantlePlumesCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::PlumeConstants, PlumeConstants);
                pass.Bind(ep::ShapingConstants, ShapingConstants);
                pass.Bind(ep::SomeVariants::CrustFlags, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.Bind(ep::CrustState, CrustState);
                pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::Rotations, Rotations);
                pass.DispatchIndirect(LiveDispatch, 0);
            });

            if (telemetryEnabled)
            {
                const auto telemetryPostPlumes = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryPostPlumesCS;
                    pass.Shader(k_Module, "TelemetryPostPlumesCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::CrustStateIn, CrustState);
                    pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::TelemetryCellSnap, TelemetryCellSnap);
                    pass.Bind(ep::TelemetryCounters, TelemetryCounters);
                    pass.DispatchIndirect(LiveDispatch, 0);
                };
                seq.AddDispatch(TelemetryPostPlumesPass, simPolicy, k_Queue, telemetryPostPlumes);
            }

            // 33-34. ErodeReliefCS + ApplyErosionCS: diffusion of land height and orogenic collapse (Erosion.slang).
            // Finer grids need multiple explicit sub-steps for the same physical diffusivity; unused slots early-out.
            const uint32_t erosionSubstepSlots = ErosionSubstepSlotsForOrder(config.HealpixOrder);

            for (uint32_t substep = 0u; substep < erosionSubstepSlots; ++substep)
            {
                const loom::ParamsKey<ErodeReliefParamsHost> erodeParamsKey = ErodeReliefParams[substep];
                const auto buildErode = [k_Module, erodeParamsKey](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ErodeReliefCS;
                    pass.Shader(k_Module, "ErodeReliefCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::UpliftConstants, UpliftConstants);
                    pass.Bind(ep::ShapingConstants, ShapingConstants);
                    pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::CrustStateIn, CrustState);
                    pass.Bind(ep::ErodedRelief, ErodedRelief, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                    pass.Params(erodeParamsKey);
                    pass.DispatchIndirect(LiveDispatch, 0);
                };
                seq.AddDispatch(ErodeReliefPasses[substep], simPolicy, k_Queue, buildErode);

                const loom::ParamsKey<ApplyErosionParamsHost> applyParamsKey = ApplyErosionParams[substep];
                const auto buildApply = [k_Module, applyParamsKey](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ApplyErosionCS;
                    pass.Shader(k_Module, "ApplyErosionCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::ShapingConstants, ShapingConstants);
                    pass.Bind(ep::CrustState, CrustState);
                    pass.Bind(ep::ErodedReliefIn, ErodedRelief);
                    pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                    pass.Params(applyParamsKey);
                    pass.DispatchIndirect(LiveDispatch, 0);
                };
                seq.AddDispatch(ApplyErosionPasses[substep], simPolicy, k_Queue, buildApply);
            }

            if (telemetryEnabled)
            {
                const auto telemetryPostErosion = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryPostErosionCS;
                    pass.Shader(k_Module, "TelemetryPostErosionCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::UpliftConstants, UpliftConstants);
                    pass.Bind(ep::ShapingConstants, ShapingConstants);
                    pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::CrustStateIn, CrustState);
                    pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::TelemetryCellSnap, TelemetryCellSnap, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::TelemetryCounters, TelemetryCounters);
                    pass.DispatchIndirect(LiveDispatch, 0);
                };
                seq.AddDispatch(TelemetryPostErosionPass, simPolicy, k_Queue, telemetryPostErosion);
            }

            addStageDump(DumpAfterErosionPass);

            // 34a. ClearPassiveMarginsCS: zeroes the 256-word per-plate scratch buffer
            seq.AddDispatch(ClearPassiveMarginsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ClearPassiveMarginsCS;
                pass.Shader(k_Module, "ClearPassiveMarginsCS");
                pass.Bind(ep::PassiveMarginStats, PassiveMarginStats, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(64, 1, 1);
            });

            // 34b. ScanPassiveMarginsCS: accumulates per-plate continental and old-ocean centroids for T9 collapse
            seq.AddDispatch(ScanPassiveMarginsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ScanPassiveMarginsCS;
                pass.Shader(k_Module, "ScanPassiveMarginsCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::MovePlatesConstants, MovePlatesConstants);
                pass.Bind(ep::ShapingConstants, ShapingConstants);
                pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::CrustStateIn, CrustState);
                pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::PassiveMarginStats, PassiveMarginStats);
                pass.DispatchIndirect(LiveDispatch, 0);
            });

            // 35. DecideRiftCS: one wave picks at most one plate to split (or passive-margin collapse), and a free slot
            seq.AddDispatch(DecideRiftPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::DecideRiftCS;
                pass.Shader(k_Module, "DecideRiftCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::MovePlatesConstants, MovePlatesConstants);
                pass.Bind(ep::ShapingConstants, ShapingConstants);
                pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::PassiveMarginStatsIn, PassiveMarginStats);
                pass.Bind(ep::PlateCapCenters, PlateCapCenters);
                pass.Bind(ep::PlateContinentalCount, PlateContinentalCount);
                pass.Bind(ep::PlateCountersIn, PlateCounters);
                pass.Bind(ep::PlateIncubation, PlateIncubation);
                pass.Bind(ep::PlateRiftMode, PlateRiftMode);
                pass.Bind(ep::PlateRiftRW, PlateRift);
                pass.Bind(ep::PoleRatesRW, PoleRates);
                pass.Bind(ep::RiftDispatch, RiftDispatch, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::RiftJob, RiftJob, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::RotationsRW, Rotations);
                pass.DispatchThreads(1, 1, 1);
            });

            // 36. SplitPlateCS: moves one side of the cut line to the new plate (zero groups when no plate rifts)
            seq.AddDispatch(SplitPlatePass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::SplitPlateCS;
                pass.Shader(k_Module, "SplitPlateCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::SomeVariants::CrustFlags, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.Bind(ep::CrustState, CrustState);
                pass.Bind(ep::RiftJobIn, RiftJob);
                pass.DispatchIndirect(RiftDispatch, 0);
            });

            // 37. RefreshOwnersAfterRiftCS: points that showed a moved cell show the new plate
            seq.AddDispatch(RefreshOwnersAfterRiftPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::RefreshOwnersAfterRiftCS;
                pass.Shader(k_Module, "RefreshOwnersAfterRiftCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::Owners, Owners);
                pass.Bind(ep::PreviousPlate, PreviousPlate);
                pass.Bind(ep::RiftJobIn, RiftJob);
                pass.DispatchIndirect(RiftDispatch, 0);
            });

            if (telemetryEnabled)
            {
                const auto telemetryPostRift = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryPostRiftCS;
                    pass.Shader(k_Module, "TelemetryPostRiftCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::UpliftConstants, UpliftConstants);
                    pass.Bind(ep::ShapingConstants, ShapingConstants);
                    pass.Bind(ep::PlumeConstants, PlumeConstants);
                    pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::CrustStateIn, CrustState);
                    pass.Bind(ep::FrontDataIn, FrontData);
                    pass.Bind(ep::OwnersIn, Owners);
                    pass.Bind(ep::PlateContinentalCount, PlateContinentalCount, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::PlateCountersIn, PlateCounters);
                    pass.Bind(ep::RiftJobIn, RiftJob);
                    pass.Bind(ep::TelemetryCounters, TelemetryCounters);
                    pass.DispatchThreads(points, 1, 1);
                };
                seq.AddDispatch(TelemetryPostRiftPass, simPolicy, k_Queue, telemetryPostRift);

                const int32_t tileThreads = static_cast<int32_t>((pointCount / k_TelemetryTileCells16) * config.PlateCount);
                const auto telemetryTileOccupancy = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryTileOccupancyCS;
                    pass.Shader(k_Module, "TelemetryTileOccupancyCS");
                    pass.Bind(ep::StepParams, StepParams);
                    pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::TelemetryTilePrev, TelemetryTilePrev);
                    pass.Bind(ep::TelemetryCounters, TelemetryCounters);
                    pass.DispatchThreads(tileThreads, 1, 1);
                };
                seq.AddDispatch(TelemetryTileOccupancyPass, simPolicy, k_Queue, telemetryTileOccupancy);
            }

            addStageDump(DumpAfterRiftPass);

            // 38. MovePlatesAndClearCountersCS
            seq.AddDispatch(MovePlatesAndClearCountersPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::MovePlatesAndClearCountersCS;
                pass.Shader(k_Module, "MovePlatesAndClearCountersCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::MovePlatesConstants, MovePlatesConstants);
                pass.Bind(ep::CollisionPairCount, CollisionPairCount);
                pass.Bind(ep::CollisionPairDeepCount, CollisionPairDeepCount);
                pass.Bind(ep::CollisionPairSpeedSum, CollisionPairSpeedSum);
                pass.Bind(ep::LowVotes, LowVotes);
                pass.Bind(ep::PairVotes, PairVotes);
                pass.Bind(ep::PlateContinentalCount, PlateContinentalCount);
                pass.Bind(ep::PlateCounters, PlateCounters);
                pass.Bind(ep::PlatePositionHigh, PlatePositionHigh);
                pass.Bind(ep::PlateFrontPointCount, PlateFrontPointCount);
                pass.Bind(ep::PlateFrontPointCursor, PlateFrontPointCursor);
                pass.Bind(ep::PlateLiveCursor, PlateLiveCursor);
                pass.Bind(ep::PlatePull, PlatePull);
                pass.Bind(ep::PlateRiftIn, PlateRift);
                pass.Bind(ep::PoleRatesRW, PoleRates);
                pass.Bind(ep::RotationsRW, Rotations);
                pass.DispatchThreads(1, 1, 1);
            });

            // 34. RenderMapCS (always EveryFrame when interactive so debug layers update while paused;
            // OnTrigger in batch or headless video-record mode)
            const loom::RunPolicy renderPolicy = ((!interactive && config.RenderOnTrigger) || config.Record.Enabled)
                ? loom::RunPolicy::OnTrigger
                : loom::RunPolicy::EveryFrame;

            const auto renderMap = [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::RenderMapCS;
                pass.Shader(k_Module, "RenderMapCS");
                pass.Bind(ep::StepParams, StepParams);
                pass.Bind(ep::RenderMapConstants, RenderMapConstants);
                pass.Bind(ep::PlumeConstants, PlumeConstants);
                pass.Bind(ep::ShapingConstants, ShapingConstants);
                pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::CellFronts, CellFronts, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::CrustStateIn, CrustState);
                pass.Bind(ep::FrontDataIn, FrontData);
                pass.Bind(ep::MapOutput, MapOutput, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::OwnersIn, Owners);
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
                            pass.Bind(ep::StepParams, StepParams);
                            pass.Bind(ep::PlumeConstants, PlumeConstants);
                            pass.Bind(ep::ShapingConstants, ShapingConstants);
                            pass.Bind(ep::SomeVariants::CrustFlagsIn, CrustFlags);
                            pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                            pass.Bind(ep::CellFronts, CellFronts, loom::AccessModifier::ReadOnly);
                            pass.Bind(ep::CrustStateIn, CrustState);
                            pass.Bind(ep::FrontDataIn, FrontData);
                            pass.Bind(ep::MapOutput, outputImage, loom::AccessModifier::WriteOnly);
                            pass.Bind(ep::OwnersIn, Owners);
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

        const StepParamsHost stepParams
        {
            .PointCount = initial.PointCount,
            .PlateCount = initial.PlateCount,
            .TimeStepMy = dt,
            .HealpixOrder = order,
            .PoolTiles = ComputeTilePoolSize(initial.PointCount, initial.PlateCount).PoolTiles,
        };
        const Pass3ParamsHost pass3Params{ .Time = initial.InitialTime };
        const UpliftParamsHost upliftParams{ .Time = initial.InitialTime };
        const ShapingParamsHost shapingParams = PackShapingUniform(shaping);
        const MovePlatesParamsHost movePlatesParams{ .Time = initial.InitialTime, .RiftEnabled = RiftEnabled ? 1u : 0u };
        const PlumeParamsHost plumeParams = PackPlumeUniform(plumes, initial.InitialTime);
        const RenderMapParamsHost renderMapParams = PackRenderMapUniform(width, height, initial.InitialTime, view);

        const std::vector<math::Float4> zeroRift(initial.PlateCount, math::Float4{ 0.0f, 0.0f, 0.0f, 0.0f });

        const bool supplied =
               CreateAndSupplyUniform(graph, resources, planet_loom::StepParams, BufferUsageBits::ComputeShaderUBO, stepParams, StepParams) &&
               CreateAndSupplyUniform(graph, resources, planet_loom::Pass3Constants, BufferUsageBits::ComputeShaderUBO, pass3Params, Pass3Constants) &&
               CreateAndSupplyUniform(graph, resources, planet_loom::UpliftConstants, BufferUsageBits::ComputeShaderUBO, upliftParams, UpliftConstants) &&
               CreateAndSupplyUniform(graph, resources, planet_loom::ShapingConstants, BufferUsageBits::ComputeShaderUBO, shapingParams, ShapingConstants) &&
               CreateAndSupplyUniform(graph, resources, planet_loom::MovePlatesConstants, BufferUsageBits::ComputeShaderUBO, movePlatesParams, MovePlatesConstants) &&
               CreateAndSupplyUniform(graph, resources, planet_loom::PlumeConstants, BufferUsageBits::ComputeShaderUBO, plumeParams, PlumeConstants) &&
               CreateAndSupplyUniform(graph, resources, planet_loom::RenderMapConstants, BufferUsageBits::ComputeShaderUBO, renderMapParams, RenderMapConstants) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::CrustFlags, initial.CrustFlags, CrustFlags) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::CrustState, std::as_bytes(std::span{ initial.CrustState }), CrustState) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::Rotations, std::as_bytes(std::span{ initial.Rotations }), Rotations) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::PoleRates, std::as_bytes(std::span{ initial.PoleRates }), PoleRates) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::PlateRift, std::as_bytes(std::span{ zeroRift }), PlateRift) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::PlateCapCenters, std::as_bytes(std::span{ initial.Caps.Centres }), PlateCapCenters) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::PlateCapSpread, std::as_bytes(std::span{ initial.Caps.Spreads }), PlateCapSpread) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::PreviousPlate, std::as_bytes(std::span{ initial.PreviousPlate }), PreviousPlate);

        if (supplied)
        {
            SetErosionSubstepParams(graph, order);
        }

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
        const Pass3ParamsHost pass3Params{ .Time = time };
        const UpliftParamsHost upliftParams{ .Time = time };
        const ShapingParamsHost shapingParams = PackShapingUniform(shaping);
        const MovePlatesParamsHost movePlatesParams{ .Time = time, .RiftEnabled = RiftEnabled ? 1u : 0u };
        const PlumeParamsHost plumeParams = PackPlumeUniform(plumes, time);
        const RenderMapParamsHost renderMapParams = PackRenderMapUniform(width, height, time, view);

        return UpdateUniformBuffer(resources, Pass3Constants, planet_loom::Pass3Constants.Name, pass3Params) &&
               UpdateUniformBuffer(resources, UpliftConstants, planet_loom::UpliftConstants.Name, upliftParams) &&
               UpdateUniformBuffer(resources, ShapingConstants, planet_loom::ShapingConstants.Name, shapingParams) &&
               UpdateUniformBuffer(resources, MovePlatesConstants, planet_loom::MovePlatesConstants.Name, movePlatesParams) &&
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
        const StepParamsHost stepParams
        {
            .PointCount = initial.PointCount,
            .PlateCount = initial.PlateCount,
            .TimeStepMy = dt,
            .HealpixOrder = order,
            .PoolTiles = ComputeTilePoolSize(initial.PointCount, initial.PlateCount).PoolTiles,
        };
        return UpdateUniformBuffer(resources, StepParams, planet_loom::StepParams.Name, stepParams);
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

        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        const std::vector<math::Float4> zeroRift(initial.PlateCount, math::Float4{ 0.0f, 0.0f, 0.0f, 0.0f });

        return UpdateStepDt(resources, initial, dt, order) &&
               UpdateUniforms(resources, initial.InitialTime, width, height, view, plumes, shaping) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, CrustFlags, planet_loom::CrustFlags.Name, initial.CrustFlags) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, CrustState, planet_loom::CrustState.Name, std::as_bytes(std::span{ initial.CrustState })) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, Rotations, planet_loom::Rotations.Name, std::as_bytes(std::span{ initial.Rotations })) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, PoleRates, planet_loom::PoleRates.Name, std::as_bytes(std::span{ initial.PoleRates })) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, PlateRift, planet_loom::PlateRift.Name, std::as_bytes(std::span{ zeroRift })) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, PlateCapCenters, planet_loom::PlateCapCenters.Name, std::as_bytes(std::span{ initial.Caps.Centres })) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, PlateCapSpread, planet_loom::PlateCapSpread.Name, std::as_bytes(std::span{ initial.Caps.Spreads })) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, PreviousPlate, planet_loom::PreviousPlate.Name, std::as_bytes(std::span{ initial.PreviousPlate }));
    }

    void PlanetGraphImports::Destroy(ResourceContext& resources)
    {
        DestroyHandle(resources, StepParams);
        DestroyHandle(resources, Pass3Constants);
        DestroyHandle(resources, UpliftConstants);
        DestroyHandle(resources, ShapingConstants);
        DestroyHandle(resources, MovePlatesConstants);
        DestroyHandle(resources, PlumeConstants);
        DestroyHandle(resources, RenderMapConstants);
        DestroyHandle(resources, PresentConstants);
        DestroyHandle(resources, CrustFlags);
        DestroyHandle(resources, CrustState);
        DestroyHandle(resources, Rotations);
        DestroyHandle(resources, PoleRates);
        DestroyHandle(resources, PlateRift);
        DestroyHandle(resources, PlateCapCenters);
        DestroyHandle(resources, PlateCapSpread);
        DestroyHandle(resources, PreviousPlate);
    }
}
