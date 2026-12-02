#include "PlanetGraph.hpp"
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
        inline constexpr std::array<loom::ResourceKey<loom::Buffer>, 19> PersistentCounters
        {
            BoundaryClass,
            DockCooldown,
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
        inline constexpr loom::PassKey ClassifyBoundariesPass{ "Planet.Pass.ClassifyBoundaries" };
        inline constexpr loom::PassKey SmoothBoundaryClassPass{ "Planet.Pass.SmoothBoundaryClass" };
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
        inline constexpr loom::PassKey CountFrontPointsPass{ "Planet.Pass.CountFrontPoints" };
        inline constexpr loom::PassKey OffsetFrontPointsPass{ "Planet.Pass.OffsetFrontPoints" };
        inline constexpr loom::PassKey ScatterFrontPointsPass{ "Planet.Pass.ScatterFrontPoints" };
        inline constexpr loom::PassKey SortFrontPointsPass{ "Planet.Pass.SortFrontPoints" };
        inline constexpr loom::PassKey BuildFrontTileCapsPass{ "Planet.Pass.BuildFrontTileCaps" };
        inline constexpr loom::PassKey JfaSeedFrontsPass{ "Planet.Pass.JfaSeedFronts" };
        inline constexpr std::array<loom::PassKey, k_MaxJfaSteps> JfaStepPasses
        {
            loom::PassKey{ "Planet.Pass.JfaStep.0" },
            loom::PassKey{ "Planet.Pass.JfaStep.1" },
            loom::PassKey{ "Planet.Pass.JfaStep.2" },
            loom::PassKey{ "Planet.Pass.JfaStep.3" },
            loom::PassKey{ "Planet.Pass.JfaStep.4" },
            loom::PassKey{ "Planet.Pass.JfaStep.5" },
            loom::PassKey{ "Planet.Pass.JfaStep.6" },
            loom::PassKey{ "Planet.Pass.JfaStep.7" },
            loom::PassKey{ "Planet.Pass.JfaStep.8" },
            loom::PassKey{ "Planet.Pass.JfaStep.9" },
            loom::PassKey{ "Planet.Pass.JfaStep.10" },
            loom::PassKey{ "Planet.Pass.JfaStep.11" },
        };
        inline constexpr std::array<loom::ParamsKey<JfaStepParamsHost>, k_MaxJfaSteps> JfaStepParams
        {
            loom::ParamsKey<JfaStepParamsHost>{ "Planet.Params.JfaStep.0" },
            loom::ParamsKey<JfaStepParamsHost>{ "Planet.Params.JfaStep.1" },
            loom::ParamsKey<JfaStepParamsHost>{ "Planet.Params.JfaStep.2" },
            loom::ParamsKey<JfaStepParamsHost>{ "Planet.Params.JfaStep.3" },
            loom::ParamsKey<JfaStepParamsHost>{ "Planet.Params.JfaStep.4" },
            loom::ParamsKey<JfaStepParamsHost>{ "Planet.Params.JfaStep.5" },
            loom::ParamsKey<JfaStepParamsHost>{ "Planet.Params.JfaStep.6" },
            loom::ParamsKey<JfaStepParamsHost>{ "Planet.Params.JfaStep.7" },
            loom::ParamsKey<JfaStepParamsHost>{ "Planet.Params.JfaStep.8" },
            loom::ParamsKey<JfaStepParamsHost>{ "Planet.Params.JfaStep.9" },
            loom::ParamsKey<JfaStepParamsHost>{ "Planet.Params.JfaStep.10" },
            loom::ParamsKey<JfaStepParamsHost>{ "Planet.Params.JfaStep.11" },
        };
        inline constexpr std::array<loom::ParamsKey<JfaCoarseStepParamsHost>, k_MaxJfaSteps> JfaCoarseStepParams
        {
            loom::ParamsKey<JfaCoarseStepParamsHost>{ "Planet.Params.JfaCoarseStep.0" },
            loom::ParamsKey<JfaCoarseStepParamsHost>{ "Planet.Params.JfaCoarseStep.1" },
            loom::ParamsKey<JfaCoarseStepParamsHost>{ "Planet.Params.JfaCoarseStep.2" },
            loom::ParamsKey<JfaCoarseStepParamsHost>{ "Planet.Params.JfaCoarseStep.3" },
            loom::ParamsKey<JfaCoarseStepParamsHost>{ "Planet.Params.JfaCoarseStep.4" },
            loom::ParamsKey<JfaCoarseStepParamsHost>{ "Planet.Params.JfaCoarseStep.5" },
            loom::ParamsKey<JfaCoarseStepParamsHost>{ "Planet.Params.JfaCoarseStep.6" },
            loom::ParamsKey<JfaCoarseStepParamsHost>{ "Planet.Params.JfaCoarseStep.7" },
            loom::ParamsKey<JfaCoarseStepParamsHost>{ "Planet.Params.JfaCoarseStep.8" },
            loom::ParamsKey<JfaCoarseStepParamsHost>{ "Planet.Params.JfaCoarseStep.9" },
            loom::ParamsKey<JfaCoarseStepParamsHost>{ "Planet.Params.JfaCoarseStep.10" },
            loom::ParamsKey<JfaCoarseStepParamsHost>{ "Planet.Params.JfaCoarseStep.11" },
        };
        inline constexpr loom::PassKey JfaCoarseSeedPass{ "Planet.Pass.JfaCoarseSeed" };
        inline constexpr loom::PassKey JfaTailPass{ "Planet.Pass.JfaTail" };
        inline constexpr loom::PassKey SumPullPass{ "Planet.Pass.SumPull" };
        inline constexpr loom::PassKey FrontDistanceAndUpliftPass{ "Planet.Pass.FrontDistanceAndUplift" };
        inline constexpr loom::PassKey FrontUpliftFromJfaPass{ "Planet.Pass.FrontUpliftFromJfa" };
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

        inline constexpr std::array<loom::PassKey, 86> SimulationPassKeys
        {
            OwnersPass,
            CountVotesPass,
            SwapToMajorityPass,
            FillGapsPass,
            ClassifyBoundariesPass,
            SmoothBoundaryClassPass,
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
            ShardGatePass,
            ShardTileUnionPass,
            ShardStitchSeamsPass,
            ShardFlattenAndCountPass,
            ShardPickHostsPass,
            ShardFinalizeBatchPass,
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
            JfaSeedFrontsPass,
            JfaCoarseSeedPass,
            JfaStepPasses[0],
            JfaStepPasses[1],
            JfaStepPasses[2],
            JfaStepPasses[3],
            JfaStepPasses[4],
            JfaStepPasses[5],
            JfaStepPasses[6],
            JfaStepPasses[7],
            JfaStepPasses[8],
            JfaStepPasses[9],
            JfaStepPasses[10],
            JfaStepPasses[11],
            JfaTailPass,
            SumPullPass,
            FrontDistanceAndUpliftPass,
            FrontUpliftFromJfaPass,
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
            ReleaseEmptyTilesPass,
            MovePlatesAndClearCountersPass,
        };

        inline constexpr std::array<loom::PassKey, 142> AllPassKeys
        {
            InitZeroCountersPass,
            InitTilePoolPass,
            BuildPositionOctPass,
            OwnersPass,
            CountVotesPass,
            SwapToMajorityPass,
            FillGapsPass,
            ClassifyBoundariesPass,
            SmoothBoundaryClassPass,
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
            ShardGatePass,
            ShardTileUnionPass,
            ShardStitchSeamsPass,
            ShardFlattenAndCountPass,
            ShardPickHostsPass,
            ShardFinalizeBatchPass,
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
            JfaSeedFrontsPass,
            JfaCoarseSeedPass,
            JfaStepPasses[0],
            JfaStepPasses[1],
            JfaStepPasses[2],
            JfaStepPasses[3],
            JfaStepPasses[4],
            JfaStepPasses[5],
            JfaStepPasses[6],
            JfaStepPasses[7],
            JfaStepPasses[8],
            JfaStepPasses[9],
            JfaStepPasses[10],
            JfaStepPasses[11],
            JfaTailPass,
            SumPullPass,
            TelemetryPreUpliftPass,
            FrontDistanceAndUpliftPass,
            FrontUpliftFromJfaPass,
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
            ReleaseEmptyTilesPass,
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

        void DeclarePersistentBytes(loom::GraphBuilder& graph,
                                    loom::ResourceKey<loom::Buffer> key,
                                    int64_t bytes,
                                    loom::CpuAccess cpu)
        {
            graph.Declare(loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Persistent,
                .Size = loom::SizeSource::Bytes(bytes),
                .Cpu = cpu,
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
        graph.Trigger(InitTilePoolPass);
        graph.Trigger(BuildPositionOctPass);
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

    void SetJfaStepParams(loom::Graph& graph, uint32_t order)
    {
        const uint32_t stepCount = JfaStepCountForOrder(order);
        const uint32_t clampedOrder = std::clamp(order, 1u, k_MaxJfaSteps - 1u);
        const bool coarseToFine = JfaUsesFusedTail(clampedOrder);

        // Coarse steps start at half the coarse side (order - 2), flat steps at half the full side.
        const uint32_t gridOrder = coarseToFine ? (clampedOrder - 2u) : clampedOrder;
        uint32_t jumpStep = 1u << (gridOrder - 1u);

        for (uint32_t index = 0u; index < stepCount; ++index)
        {
            if (coarseToFine)
            {
                const JfaCoarseStepParamsHost params{ .jumpStep = jumpStep };
                graph.Set(JfaCoarseStepParams[index], params);
            }
            else
            {
                const JfaStepParamsHost params{ .jumpStep = jumpStep };
                graph.Set(JfaStepParams[index], params);
            }

            jumpStep = (jumpStep > 1u) ? (jumpStep >> 1u) : 1u;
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
        // Coarse-to-fine adds JfaCoarseSeedCS and JfaTailCS to the step passes.
        const int32_t jfaExtra = JfaUsesFusedTail(config.HealpixOrder) ? 2 : 0;
        const int32_t jfaSteps = static_cast<int32_t>(JfaStepCountForOrder(config.HealpixOrder)) + jfaExtra;
        const int32_t corePasses = config.FrozenReferenceCrust ? 39 : (45 + jfaSteps);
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

        // The crust pool is sized in tiles (Stage B: dense-sized; Stage C: 1.6 N sparse pool)
        const planet::TilePoolSize tilePool = planet::ComputeTilePoolSize(pointCount, config.PlateCount, config.SparseTilePool);
        const int64_t poolCells = static_cast<int64_t>(tilePool.PoolTiles) * static_cast<int64_t>(k_TileCells);

        // 9 imported persistent state buffers (including host-packed TilePageTable)
        const int64_t flagBytes = poolCells * (config.UseByteCrustFlags ? 1 : 4);
        const int64_t stateBytes = poolCells * 16;
        const int64_t rotBytes = static_cast<int64_t>(config.PlateCount) * 3 * 16;
        const int64_t plateVec4Bytes = static_cast<int64_t>(config.PlateCount) * 16;
        const int64_t plateWordBytes = static_cast<int64_t>(config.PlateCount) * 4;
        const int64_t pointIntBytes = static_cast<int64_t>(pointCount) * 4;
        const int64_t wordBytes = static_cast<int64_t>(sizeof(uint32_t));

        graph.Import(loom::BufferImportDeclaration{ .Key = CrustFlags, .ByteSize = flagBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = CrustState, .ByteSize = stateBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = TilePageTable, .ByteSize = static_cast<int64_t>(tilePool.PageEntries) * wordBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = Rotations, .ByteSize = rotBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PoleRates, .ByteSize = plateVec4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PlateRift, .ByteSize = plateVec4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PlateCapCenters, .ByteSize = plateVec4Bytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PlateCapSpread, .ByteSize = plateWordBytes });
        graph.Import(loom::BufferImportDeclaration{ .Key = PreviousPlate, .ByteSize = pointIntBytes });

        // Tile allocator buffers: Loom owns them, and InitTilePoolCS fills them at startup
        DeclarePersistentBytes(graph, TileAllocator, static_cast<int64_t>(k_TileAllocatorWords) * wordBytes, loom::CpuAccess::Readback);
        DeclarePersistentBytes(graph, FreeTiles, static_cast<int64_t>(tilePool.PoolTiles) * wordBytes, loom::CpuAccess::None);
        DeclarePersistentBytes(graph, ReturnedTiles, static_cast<int64_t>(tilePool.PoolTiles) * wordBytes, loom::CpuAccess::None);

        // 11 declared persistent counter buffers
        DeclareBuffer(graph, PairVotes, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesSquared, size);
        DeclareBuffer(graph, LowVotes, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesSquared, size);
        DeclareBuffer(graph, CollisionPairCount, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesSquared, size);
        DeclareBuffer(graph, CollisionPairSpeedSum, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesSquared, size);
        DeclareBuffer(graph, CollisionPairDeepCount, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesSquared, size);
        DeclareBuffer(graph, DockCooldown, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesSquared, size);
        DeclareBuffer(graph, PlateLiveCursor, loom::ResourceLifetime::Persistent, planet::BufferExtent::Plates, size);
        DeclareBuffer(graph, PlateFrontPointCount, loom::ResourceLifetime::Persistent, planet::BufferExtent::Plates, size);
        DeclareBuffer(graph, PlateFrontPointCursor, loom::ResourceLifetime::Persistent, planet::BufferExtent::Plates, size);
        DeclareBuffer(graph, PlateContinentalCount, loom::ResourceLifetime::Persistent, planet::BufferExtent::Plates, size);
        DeclareBuffer(graph, PlateCounters, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesTimes4, size);
        DeclareBuffer(graph, PlatePositionHigh, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesTimes4, size);
        DeclareBuffer(graph, PlatePull, loom::ResourceLifetime::Persistent, planet::BufferExtent::PlatesTimes3, size);
        DeclareBuffer(graph, PlateIncubation, loom::ResourceLifetime::Persistent, planet::BufferExtent::Plates, size);
        DeclareBuffer(graph, PlateRiftMode, loom::ResourceLifetime::Persistent, planet::BufferExtent::Plates, size);
        // kept across steps for the hysteresis of the transform dead band; the reference run does not write it
        DeclareBuffer(graph, BoundaryClass, loom::ResourceLifetime::Persistent, planet::BufferExtent::Points, size);
        DeclareBuffer(graph, PassiveMarginStats, loom::ResourceLifetime::Frame, planet::BufferExtent::PassiveMarginStats, size);

        const bool interactive = config.LiveMode || config.InteractiveControl;
        const bool persistDisplayBuffers = interactive || config.EnableStateDump || config.Record.Enabled;

        // When interactive or state dumps are enabled, RenderMapCS / pre-subduction stage dumps read
        // Owners/FrontData/CellFronts before subduction fronts (RemoveSubductedCS / SubductionFrontsCS) write them,
        // so keep them persistent.
        const loom::ResourceLifetime displayLifetime =
            persistDisplayBuffers ? loom::ResourceLifetime::Persistent : loom::ResourceLifetime::Frame;

        // 21 declared scratch / live-persistent buffers
        const loom::CpuAccess frontSnapshotCpu =
            config.EnableFrontSnapshot ? loom::CpuAccess::Readback : loom::CpuAccess::None;
        DeclareBuffer(graph, Owners, displayLifetime, planet::BufferExtent::PointsTimes2, size, loom::CpuAccess::Readback);
        DeclareBuffer(graph, FrontData, displayLifetime, planet::BufferExtent::PointsTimes4, size, frontSnapshotCpu);
        DeclareBuffer(graph, FrontTypes, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);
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
            DeclareBuffer(graph, BoundaryClassRaw, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);
            DeclareBuffer(graph, ShardParent, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);
            DeclareBuffer(graph, ShardSize, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);
            DeclareBuffer(graph, ShardContCount, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);
            DeclareBuffer(graph, ShardPlateTotals, loom::ResourceLifetime::Frame, planet::BufferExtent::ShardPlateTotals, size);
            DeclareBuffer(graph, ShardTargetPlate, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);
            DeclareBuffer(graph, ShardJob, loom::ResourceLifetime::Frame, planet::BufferExtent::ShardJob, size);
            DeclareBuffer(graph, ShardDispatch, loom::ResourceLifetime::Frame, planet::BufferExtent::ShardDispatch, size);
        }
        DeclareBuffer(graph, LiveGroupCounts, loom::ResourceLifetime::Frame, planet::BufferExtent::LiveGroups, size);
        DeclareBuffer(graph, PlateLiveOffset, loom::ResourceLifetime::Frame, planet::BufferExtent::PlatesPlusOne, size, frontSnapshotCpu);
        DeclareBuffer(graph, LiveDispatch, loom::ResourceLifetime::Frame, planet::BufferExtent::LiveDispatch, size);
        DeclareBuffer(graph, LiveCell, loom::ResourceLifetime::Frame, planet::BufferExtent::Cells, size, frontSnapshotCpu);
        if (config.FrozenReferenceCrust)
        {
            DeclareBuffer(graph, PlateFrontPointOffset, loom::ResourceLifetime::Frame, planet::BufferExtent::PlatesPlusOne, size, loom::CpuAccess::Readback);
            DeclareBuffer(graph, FrontTileDispatch, loom::ResourceLifetime::Frame, planet::BufferExtent::IndirectDispatch, size);
            DeclareBuffer(graph, FrontPoints, loom::ResourceLifetime::Frame, planet::BufferExtent::PointsTimes4, size);
            DeclareBuffer(graph, FrontTileCaps, loom::ResourceLifetime::Frame, planet::BufferExtent::FrontTilesTimes4, size);
        }
        else
        {
            DeclareBuffer(graph, FrontJfaA, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);
            DeclareBuffer(graph, FrontJfaB, loom::ResourceLifetime::Frame, planet::BufferExtent::Points, size);
            DeclareBuffer(graph, PositionOct, loom::ResourceLifetime::Persistent, planet::BufferExtent::Points, size);
            DeclareBuffer(graph, JfaTileFlags, loom::ResourceLifetime::Frame, planet::BufferExtent::JfaTiles, size);

            if (JfaUsesFusedTail(config.HealpixOrder))
            {
                DeclareBuffer(graph, CoarseJfaA, loom::ResourceLifetime::Frame, planet::BufferExtent::EighthPoints, size);
                DeclareBuffer(graph, CoarseJfaB, loom::ResourceLifetime::Frame, planet::BufferExtent::EighthPoints, size);
            }
        }
        DeclareBuffer(graph, CellFronts, displayLifetime, planet::BufferExtent::CellsTimes2, size, frontSnapshotCpu);
        DeclareBuffer(graph, RiftJob, loom::ResourceLifetime::Frame, planet::BufferExtent::CollideJob, size, frontSnapshotCpu);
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
            seq.SetBindPrefix("Planet.");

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

            // 0b. Push unused pool tiles [InitialUsedTiles .. PoolTiles) onto FreeTiles
            const auto buildInitTilePool = [k_Module, tilePool](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::InitTilePoolCS;
                pass.Shader(k_Module, "InitTilePoolCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::TileAllocator, TileAllocator, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::FreeTiles, FreeTiles, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(std::max<int32_t>(1, static_cast<int32_t>(tilePool.PoolTiles)), 1, 1);
            };
            seq.AddDispatch(InitTilePoolPass, initPolicy, k_Queue, buildInitTilePool);

            // 0c. Octahedral pixel-centre positions for the JFA candidate tests (positions never change)
            if (!config.FrozenReferenceCrust)
            {
                const auto buildPositionOct = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::BuildPositionOctCS;
                    pass.Shader(k_Module, "BuildPositionOctCS");
                    pass.BindByName(ep::Bindings);
                    pass.Bind(ep::PositionOct, PositionOct, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(points, 1, 1);
                };
                seq.AddDispatch(BuildPositionOctPass, initPolicy, k_Queue, buildPositionOct);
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
                    seq.AddDispatch(key, loom::RunPolicy::OnTrigger, k_Queue, dumpState);
                }
            };

            // 1. OwnersCS
            seq.AddDispatch(OwnersPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::OwnersCS;
                pass.Shader(k_Module, "OwnersCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::Owners, Owners, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::PlateCapCenters, PlateCapCenters, loom::AccessModifier::ReadOnly);
                pass.DispatchThreads(points, 1, 1);
            });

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

            // 4. Gaps. The reference run gives every gap new crust. The other runs classify the gaps first, and give
            // new crust only where the plates spread apart (ClassifyGapsCS, FillSpreadingGapsCS).
            if (config.FrozenReferenceCrust)
            {
                seq.AddDispatch(FillGapsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::FillGapsCS;
                    pass.Shader(k_Module, "FillGapsCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                    pass.DispatchThreads(points, 1, 1);
                });
            }
            else
            {
                // the boundary motion class of each world point (spreading, transform, closing), smoothed along the
                // boundary; ClassifyGapsCS reads it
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

                seq.AddDispatch(ClassifyGapsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ClassifyGapsCS;
                    pass.Shader(k_Module, "ClassifyGapsCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.DispatchThreads(points, 1, 1);
                });

                seq.AddDispatch(FillSpreadingGapsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::FillSpreadingGapsCS;
                    pass.Shader(k_Module, "FillSpreadingGapsCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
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
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                    pass.Bind(ep::FrontTypes, FrontTypes, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(points, 1, 1);
                });
            }
            else
            {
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
                    pass.Bind(ep::PlateCapCenters, PlateCapCenters, loom::AccessModifier::ReadOnly);
                    pass.DispatchThreads(liveThreads, 1, 1);
                });
            }

            addStageDump(DumpAfterRemoveSubductedPass);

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
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::CollisionJob, CollisionJob, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::EscapeHistogram, EscapeHistogram, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::SuturePositionSum, SuturePositionSum, loom::AccessModifier::WriteOnly);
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
                pass.Bind(ep::BkeMask, BkeMask, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::BkeParent, BkeParent, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::BkeSeedFlag, BkeSeedFlag, loom::AccessModifier::WriteOnly);
                pass.DispatchIndirect(CollideDispatch, 0);
            });

            // 9. BkeStitchSeamsCS
            seq.AddDispatch(BkeStitchSeamsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::BkeStitchSeamsCS;
                pass.Shader(k_Module, "BkeStitchSeamsCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::BkeMask, BkeMask, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 0);
            });

            // 10. BkeFlattenCS
            seq.AddDispatch(BkeFlattenPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::BkeFlattenCS;
                pass.Shader(k_Module, "BkeFlattenCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::BkeMask, BkeMask, loom::AccessModifier::ReadOnly);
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
                pass.Bind(ep::BkeParent, BkeParent, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            // 12. CountTerraneCS
            seq.AddDispatch(CountTerranePass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::CountTerraneCS;
                pass.Shader(k_Module, "CountTerraneCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::BkeMask, BkeMask, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::BkeParent, BkeParent, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::BkeSeedFlag, BkeSeedFlag, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 12);
            });

            // 13. DecideTransferCS
            seq.AddDispatch(DecideTransferPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::DecideTransferCS;
                pass.Shader(k_Module, "DecideTransferCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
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
                pass.Bind(ep::BkeMask, BkeMask, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::BkeParent, BkeParent, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::BkeSeedFlag, BkeSeedFlag, loom::AccessModifier::ReadOnly);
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
                pass.Bind(ep::BkeMask, BkeMask, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::BkeParent, BkeParent, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::BkeSeedFlag, BkeSeedFlag, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::SuturePositionSum, SuturePositionSum, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            // 16. ComputeSutureCapSpreadCS
            seq.AddDispatch(ComputeSutureCapSpreadPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ComputeSutureCapSpreadCS;
                pass.Shader(k_Module, "ComputeSutureCapSpreadCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::SuturePoints, SuturePoints, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 36);
            });

            // 17. NearestSuturePointCS
            seq.AddDispatch(NearestSuturePointPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::NearestSuturePointCS;
                pass.Shader(k_Module, "NearestSuturePointCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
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
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::SutureDistance, SutureDistance, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(CollideDispatch, 24);
            });

            // 19. EscapePrefixSumCS
            seq.AddDispatch(EscapePrefixSumPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::EscapePrefixSumCS;
                pass.Shader(k_Module, "EscapePrefixSumCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::EscapeHistogram, EscapeHistogram, loom::AccessModifier::ReadOnly);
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
                pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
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

            addStageDump(DumpAfterCollisionPass);

            // 21a. Disconnected shard absorption and tiny-plate retirement (ShardAbsorb.slang).
            // Welds all non-conflicting eligible small shards and tiny plates per step in one O(PointCount) batch.
            if (!config.FrozenReferenceCrust)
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
                    pass.Bind(ep::ShardTargetPlate, ShardTargetPlate, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::ShardContCount, ShardContCount, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::ShardJob, ShardJob, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::ShardParent, ShardParent, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::ShardPlateTotals, ShardPlateTotals, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::ShardSize, ShardSize, loom::AccessModifier::WriteOnly);
                    pass.DispatchIndirect(ShardDispatch, 16);
                });

                seq.AddDispatch(ShardStitchSeamsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardStitchSeamsCS;
                    pass.Shader(k_Module, "ShardStitchSeamsCS");
                    pass.BindByName(ep::Bindings);
                    pass.DispatchIndirect(ShardDispatch, 16);
                });

                seq.AddDispatch(ShardFlattenAndCountPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardFlattenAndCountCS;
                    pass.Shader(k_Module, "ShardFlattenAndCountCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.DispatchIndirect(ShardDispatch, 32);
                });

                seq.AddDispatch(ShardPickHostsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardPickHostsCS;
                    pass.Shader(k_Module, "ShardPickHostsCS");
                    pass.BindByName(ep::Bindings);
                    pass.DispatchIndirect(ShardDispatch, 32);
                });

                seq.AddDispatch(ShardFinalizeBatchPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ShardFinalizeBatchCS;
                    pass.Shader(k_Module, "ShardFinalizeBatchCS");
                    pass.BindByName(ep::Bindings);
                    pass.DispatchIndirect(ShardDispatch, 48);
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

            // 22. CountLiveCellsCS
            seq.AddDispatch(CountLiveCellsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::CountLiveCellsCS;
                pass.Shader(k_Module, "CountLiveCellsCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.Bind(ep::LiveGroupCounts, LiveGroupCounts, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::PlateCapCenters, PlateCapCenters, loom::AccessModifier::ReadOnly);
                pass.DispatchThreads(liveThreads, 1, 1);
            });

            // 23. OffsetLiveCellsCS
            seq.AddDispatch(OffsetLiveCellsPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::OffsetLiveCellsCS;
                pass.Shader(k_Module, "OffsetLiveCellsCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::WriteOnly);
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
                pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::LiveGroupCounts, LiveGroupCounts, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::PlateCapCenters, PlateCapCenters, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                pass.DispatchThreads(liveThreads, 1, 1);
            });

            // 25-29. Front indexing (frozen --verify path) or world-grid HEALPix JFA+1 (active path)
            loom::ResourceKey<loom::Buffer> finalJfaBuffer = FrontJfaA;

            if (config.FrozenReferenceCrust)
            {
                // 25. CountFrontPointsCS (after RefreshOwnersAfterCollisionCS so PlateFrontPointCount matches post-collision Owners)
                const auto buildCountFrontPoints = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::CountFrontPointsCS;
                    pass.Shader(k_Module, "CountFrontPointsCS");
                    pass.BindByName(ep::Bindings);
                    pass.DispatchThreads(points, 1, 1);
                };
                seq.AddDispatch(CountFrontPointsPass, simPolicy, k_Queue, buildCountFrontPoints);

                // 26. OffsetFrontPointsCS
                const auto buildOffsetFrontPoints = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::OffsetFrontPointsCS;
                    pass.Shader(k_Module, "OffsetFrontPointsCS");
                    pass.BindByName(ep::Bindings);
                    pass.Bind(ep::PlateFrontPointOffset, PlateFrontPointOffset, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(1, 1, 1);
                };
                seq.AddDispatch(OffsetFrontPointsPass, simPolicy, k_Queue, buildOffsetFrontPoints);

                // 27. ScatterFrontPointsCS
                const auto buildScatterFrontPoints = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::ScatterFrontPointsCS;
                    pass.Shader(k_Module, "ScatterFrontPointsCS");
                    pass.BindByName(ep::Bindings);
                    pass.Bind(ep::FrontPoints, FrontPoints, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::PlateFrontPointOffset, PlateFrontPointOffset, loom::AccessModifier::ReadOnly);
                    pass.DispatchThreads(points, 1, 1);
                };
                seq.AddDispatch(ScatterFrontPointsPass, simPolicy, k_Queue, buildScatterFrontPoints);

                // 28. SortFrontPointsCS
                const auto buildSortFrontPoints = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::SortFrontPointsCS;
                    pass.Shader(k_Module, "SortFrontPointsCS");
                    pass.BindByName(ep::Bindings);
                    pass.Bind(ep::PlateFrontPointOffset, PlateFrontPointOffset, loom::AccessModifier::ReadOnly);
                    pass.DispatchThreads(plates * static_cast<int32_t>(planet::k_SortGroupSize), 1, 1);
                };
                seq.AddDispatch(SortFrontPointsPass, simPolicy, k_Queue, buildSortFrontPoints);

                // 29. BuildFrontTileCapsCS
                const auto buildFrontTileCaps = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::BuildFrontTileCapsCS;
                    pass.Shader(k_Module, "BuildFrontTileCapsCS");
                    pass.BindByName(ep::Bindings);
                    pass.Bind(ep::FrontPoints, FrontPoints, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::FrontTileCaps, FrontTileCaps, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::PlateFrontPointOffset, PlateFrontPointOffset, loom::AccessModifier::ReadOnly);
                    pass.DispatchIndirect(FrontTileDispatch, 0);
                };
                seq.AddDispatch(BuildFrontTileCapsPass, simPolicy, k_Queue, buildFrontTileCaps);
            }
            else
            {
                // 25. JfaSeedFrontsCS: seeds FrontJfaA with packed (plateId << 26) | seedPixel
                const auto buildJfaSeed = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::JfaSeedFrontsCS;
                    pass.Shader(k_Module, "JfaSeedFrontsCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::FrontJfaOut, FrontJfaA, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::JfaTileFlags, JfaTileFlags, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(points, 1, 1);
                };
                seq.AddDispatch(JfaSeedFrontsPass, simPolicy, k_Queue, buildJfaSeed);

                const uint32_t jfaStepCount = JfaStepCountForOrder(config.HealpixOrder);

                if (JfaUsesFusedTail(config.HealpixOrder))
                {
                    // 26. JfaCoarseSeedCS: two plate slots per 4x4 parent (order - 2) from the fine seeds in FrontJfaA
                    const int32_t coarseCells = points / 16;
                    const auto buildCoarseSeed = [k_Module, coarseCells](loom::DispatchBuilder& pass)
                    {
                        namespace ep = pl::JfaCoarseSeedCS;
                        pass.Shader(k_Module, "JfaCoarseSeedCS");
                        pass.BindByName(ep::Bindings);
                        pass.Bind(ep::FrontJfaIn, FrontJfaA, loom::AccessModifier::ReadOnly);
                        pass.Bind(ep::CoarseJfaOut, CoarseJfaA, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(coarseCells, 1, 1);
                    };
                    seq.AddDispatch(JfaCoarseSeedPass, simPolicy, k_Queue, buildCoarseSeed);

                    // 27..N. JfaCoarseStepCS ping-pong at order - 2 (coarseSide/2 .. 1, plus trailing 1)
                    for (uint32_t stepIndex = 0u; stepIndex < jfaStepCount; ++stepIndex)
                    {
                        const loom::ResourceKey<loom::Buffer> srcBuffer = (stepIndex % 2u == 0u) ? CoarseJfaA : CoarseJfaB;
                        const loom::ResourceKey<loom::Buffer> dstBuffer = (stepIndex % 2u == 0u) ? CoarseJfaB : CoarseJfaA;
                        const loom::ParamsKey<JfaCoarseStepParamsHost> paramsKey = JfaCoarseStepParams[stepIndex];
                        const auto buildCoarseStep = [k_Module, srcBuffer, dstBuffer, paramsKey, coarseCells](loom::DispatchBuilder& pass)
                        {
                            namespace ep = pl::JfaCoarseStepCS;
                            pass.Shader(k_Module, "JfaCoarseStepCS");
                            pass.BindByName(ep::Bindings);
                            pass.Bind(ep::CoarseJfaIn, srcBuffer, loom::AccessModifier::ReadOnly);
                            pass.Bind(ep::CoarseJfaOut, dstBuffer, loom::AccessModifier::WriteOnly);
                            pass.Params(paramsKey);
                            pass.DispatchThreads(coarseCells, 1, 1);
                        };
                        seq.AddDispatch(JfaStepPasses[stepIndex], simPolicy, k_Queue, buildCoarseStep);
                    }

                    // N+1. JfaTailCS: upsample (fine fronts keep themselves, others take the parent slot of their
                    // plate), then steps 4, 2, 1, 1 in groupshared memory, one 16x16 tile per group
                    const loom::ResourceKey<loom::Buffer> finalCoarse = (jfaStepCount % 2u == 0u) ? CoarseJfaA : CoarseJfaB;
                    const auto buildJfaTail = [k_Module, finalCoarse, points](loom::DispatchBuilder& pass)
                    {
                        namespace ep = pl::JfaTailCS;
                        pass.Shader(k_Module, "JfaTailCS");
                        pass.BindByName(ep::Bindings);
                        pass.Bind(ep::FrontJfaIn, FrontJfaA, loom::AccessModifier::ReadOnly);
                        pass.Bind(ep::CoarseJfaIn, finalCoarse, loom::AccessModifier::ReadOnly);
                        pass.Bind(ep::FrontJfaOut, FrontJfaB, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(points, 1, 1);
                    };
                    seq.AddDispatch(JfaTailPass, simPolicy, k_Queue, buildJfaTail);
                    finalJfaBuffer = FrontJfaB;
                }
                else
                {
                    // 26..N. JfaStepCS ping-pong (sideLength/2 .. 1, plus trailing 1 for JFA+1)
                    for (uint32_t stepIndex = 0u; stepIndex < jfaStepCount; ++stepIndex)
                    {
                        const loom::ResourceKey<loom::Buffer> srcBuffer = (stepIndex % 2u == 0u) ? FrontJfaA : FrontJfaB;
                        const loom::ResourceKey<loom::Buffer> dstBuffer = (stepIndex % 2u == 0u) ? FrontJfaB : FrontJfaA;
                        const loom::ParamsKey<JfaStepParamsHost> paramsKey = JfaStepParams[stepIndex];
                        const auto buildJfaStep = [k_Module, srcBuffer, dstBuffer, paramsKey, points](loom::DispatchBuilder& pass)
                        {
                            namespace ep = pl::JfaStepCS;
                            pass.Shader(k_Module, "JfaStepCS");
                            pass.BindByName(ep::Bindings);
                            pass.Bind(ep::FrontJfaIn, srcBuffer, loom::AccessModifier::ReadOnly);
                            pass.Bind(ep::FrontJfaOut, dstBuffer, loom::AccessModifier::WriteOnly);
                            pass.Params(paramsKey);
                            pass.DispatchThreads(points, 1, 1);
                        };
                        seq.AddDispatch(JfaStepPasses[stepIndex], simPolicy, k_Queue, buildJfaStep);
                    }

                    finalJfaBuffer = (jfaStepCount % 2u == 0u) ? FrontJfaA : FrontJfaB;
                }
            }

            // 30. SumPullCS
            seq.AddDispatch(SumPullPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::SumPullCS;
                pass.Shader(k_Module, "SumPullCS");
                pass.BindByName(ep::Bindings);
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
                    pass.Bind(ep::CollideScratchCounters, CollideScratchCounters, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::TelemetryCellSnap, TelemetryCellSnap, loom::AccessModifier::WriteOnly);
                    pass.DispatchIndirect(LiveDispatch, 0);
                };
                seq.AddDispatch(TelemetryPreUpliftPass, simPolicy, k_Queue, telemetryPreUplift);
            }

            // 31. FrontDistanceAndUpliftCS (frozen --verify) or FrontUpliftFromJfaCS (active)
            if (config.FrozenReferenceCrust)
            {
                const auto buildFrontDistanceAndUplift = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::FrontDistanceAndUpliftCS;
                    pass.Shader(k_Module, "FrontDistanceAndUpliftCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                    pass.Bind(ep::CellFronts, CellFronts, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::FrontPoints, FrontPoints, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::FrontTileCaps, FrontTileCaps, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::PlateFrontPointOffset, PlateFrontPointOffset, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                    pass.DispatchIndirect(LiveDispatch, 0);
                };
                seq.AddDispatch(FrontDistanceAndUpliftPass, simPolicy, k_Queue, buildFrontDistanceAndUplift);
            }
            else
            {
                const auto buildFrontUpliftFromJfa = [&, finalJfaBuffer](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::FrontUpliftFromJfaCS;
                    pass.Shader(k_Module, "FrontUpliftFromJfaCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                    pass.Bind(ep::CellFronts, CellFronts, loom::AccessModifier::WriteOnly);
                    pass.Bind(ep::FrontJfaIn, finalJfaBuffer, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                    pass.DispatchIndirect(LiveDispatch, 0);
                };
                seq.AddDispatch(FrontUpliftFromJfaPass, simPolicy, k_Queue, buildFrontUpliftFromJfa);
            }

            if (telemetryEnabled)
            {
                const auto telemetryPostUplift = [&](loom::DispatchBuilder& pass)
                {
                    namespace ep = pl::TelemetryPostUpliftCS;
                    pass.Shader(k_Module, "TelemetryPostUpliftCS");
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                    pass.DispatchIndirect(LiveDispatch, 0);
                };
                seq.AddDispatch(TelemetryPostUpliftPass, simPolicy, k_Queue, telemetryPostUplift);
            }

            // 32. ApplyMantlePlumesCS (after FrontDistanceAndUpliftCS, before MovePlatesAndClearCountersCS)
            seq.AddDispatch(ApplyMantlePlumesPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::ApplyMantlePlumesCS;
                pass.Shader(k_Module, "ApplyMantlePlumesCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWords, CrustFlags);
                pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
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
                    pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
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
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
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
                    pass.BindByName(ep::Bindings);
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
                    pass.BindByName(ep::Bindings);
                    pass.BindByName(ep::SomeVariantsBindings);
                    pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                    pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                    pass.Bind(ep::TelemetryCellSnap, TelemetryCellSnap, loom::AccessModifier::ReadOnly);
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
                pass.BindByName(ep::Bindings);
                pass.Bind(ep::PassiveMarginStats, PassiveMarginStats, loom::AccessModifier::WriteOnly);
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
                pass.Bind(ep::LiveCell, LiveCell, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::PlateLiveOffset, PlateLiveOffset, loom::AccessModifier::ReadOnly);
                pass.DispatchIndirect(LiveDispatch, 16);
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
                pass.DispatchIndirect(RiftDispatch, 0);
            });

            // 37. RefreshOwnersAfterRiftCS: points that showed a moved cell show the new plate
            seq.AddDispatch(RefreshOwnersAfterRiftPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::RefreshOwnersAfterRiftCS;
                pass.Shader(k_Module, "RefreshOwnersAfterRiftCS");
                pass.BindByName(ep::Bindings);
                pass.BindByName(ep::SomeVariantsBindings);
                pass.Bind(ep::SomeVariants::CrustFlagsWordsIn, CrustFlags);
                pass.DispatchIndirect(RiftDispatch, 0);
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
                    pass.Bind(ep::PlateContinentalCount, PlateContinentalCount, loom::AccessModifier::ReadOnly);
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

            addStageDump(DumpAfterRiftPass);

            // 37b. ReleaseEmptyTilesCS: unmap empty tiles, clear their flags, and push empty + returned tiles to FreeTiles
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

            // 38. MovePlatesAndClearCountersCS
            seq.AddDispatch(MovePlatesAndClearCountersPass, simPolicy, k_Queue, [&](loom::DispatchBuilder& pass)
            {
                namespace ep = pl::MovePlatesAndClearCountersCS;
                pass.Shader(k_Module, "MovePlatesAndClearCountersCS");
                pass.BindByName(ep::Bindings);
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

        const StepParamsHost stepParams
        {
            .PointCount = initial.PointCount,
            .PlateCount = initial.PlateCount,
            .TimeStepMy = dt,
            .HealpixOrder = order,
            .PoolTiles = tilePool.PoolTiles,
            .InitialUsedTiles = packed.UsedTiles,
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
               CreateAndSupplyStorage(graph, resources, planet_loom::CrustFlags, packed.CrustFlags, CrustFlags) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::CrustState, std::as_bytes(std::span{ packed.CrustState }), CrustState) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::TilePageTable, std::as_bytes(std::span{ packed.PageTable }), TilePageTable) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::Rotations, std::as_bytes(std::span{ initial.Rotations }), Rotations) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::PoleRates, std::as_bytes(std::span{ initial.PoleRates }), PoleRates) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::PlateRift, std::as_bytes(std::span{ zeroRift }), PlateRift) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::PlateCapCenters, std::as_bytes(std::span{ initial.Caps.Centres }), PlateCapCenters) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::PlateCapSpread, std::as_bytes(std::span{ initial.Caps.Spreads }), PlateCapSpread) &&
               CreateAndSupplyStorage(graph, resources, planet_loom::PreviousPlate, std::as_bytes(std::span{ initial.PreviousPlate }), PreviousPlate);

        if (supplied)
        {
            SetErosionSubstepParams(graph, order);

            if (UseJfa)
            {
                SetJfaStepParams(graph, order);
            }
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
            .PoolTiles = planet::ComputeTilePoolSize(initial.PointCount, initial.PlateCount, SparseTilePool).PoolTiles,
            .InitialUsedTiles = InitialUsedTiles,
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

        return UpdateStepDt(resources, initial, dt, order) &&
               UpdateUniforms(resources, initial.InitialTime, width, height, view, plumes, shaping) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, CrustFlags, planet_loom::CrustFlags.Name, packed.CrustFlags) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, CrustState, planet_loom::CrustState.Name, std::as_bytes(std::span{ packed.CrustState })) &&
               ResetStorageBuffer(resources, afterGraph, last.Submitted, TilePageTable, planet_loom::TilePageTable.Name, std::as_bytes(std::span{ packed.PageTable })) &&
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
        DestroyHandle(resources, TilePageTable);
        DestroyHandle(resources, Rotations);
        DestroyHandle(resources, PoleRates);
        DestroyHandle(resources, PlateRift);
        DestroyHandle(resources, PlateCapCenters);
        DestroyHandle(resources, PlateCapSpread);
        DestroyHandle(resources, PreviousPlate);
    }
}
