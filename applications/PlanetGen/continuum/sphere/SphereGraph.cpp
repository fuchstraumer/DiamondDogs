#include "SphereGraph.hpp"
#include "Declarations.hpp"
#include "Iteration.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomKeys.hpp"
#include "ResourceFlags.hpp"
#include "SequenceBuilder.hpp"
#include "SphereConstants.hpp"
#include "SphereGraphCommon.hpp"
#include "SphereMgGmres.hpp"
#include "SpherePlateDrift.hpp"
#include "SphereRain.hpp"
#include "SphereScene.hpp"
#include "SphereSeaMud.hpp"
#include "SphereTypes.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <iostream>
#include <optional>
#include <print>
#include <utility>
#include <vector>

namespace continuum::sphere
{
    namespace
    {
        using detail::DeclarePerFrameBuffer;
        using detail::DeclarePerFramePingPong;
        using detail::DeclarePersistentBuffer;
        using detail::DeclareSameSizedPersistentBuffers;
        using detail::GraphBufferSizes;

        void ImportPersistentBuffers(loom::GraphBuilder& graph, const GraphConfig& cfg, const GraphBufferSizes& sizes)
        {
            using BufferKey = loom::ResourceKey<loom::Buffer>;
            graph.Import(loom::BufferImportDeclaration{ .Key = ParamsKey, .ByteSize = static_cast<int64_t>(sizeof(UniformsHost)) });

            const auto f1SizedKeys = std::array<BufferKey, 21>
            {
                LipKey, ThicknessKey, VolcKey, TraitKey, DamageKey, CrustHeatKey, MaficKey, BasinFillKey, LipDepositKey, BasinTargetKey,
                ConnectedOceanKey, FlexureOffsetKey, DynamicTopoKey, EdotKey, OceanElevKey, TerraneSeedKey, RiverWearKey,
                WaveWearKey, MudShareKey, SeaMudSourceKey, SeaMudKey
            };
            DeclareSameSizedPersistentBuffers(graph, f1SizedKeys, sizes.CellF1);

            graph.Import(loom::BufferImportDeclaration{ .Key = OceanStateKey, .ByteSize = sizes.CellF2 });
            graph.Import(loom::BufferImportDeclaration{ .Key = RainKey, .ByteSize = static_cast<int64_t>(RainCells(k_RainOrder) * sizeof(float)) });

            const auto f4SizedKeys = std::array<BufferKey, 10>
            {
                CellPosKey, CellNbrWKey, DriveAKey, DriveBKey, DriveKey, FloorFlowKey, VelKey, ArcBKey, VolcanoLavaKey, SlabKey
            };
            DeclareSameSizedPersistentBuffers(graph, f4SizedKeys, sizes.CellF4);

            graph.Import(loom::BufferImportDeclaration{ .Key = CellEdgesKey, .ByteSize = sizes.CellU4 });
            graph.Import(loom::BufferImportDeclaration{ .Key = CellNbrsKey, .ByteSize = sizes.CellU4 });
            graph.Import(loom::BufferImportDeclaration{ .Key = EdgeCellsKey, .ByteSize = sizes.EdgeU2 });
            const int64_t cornerU4 = static_cast<int64_t>(cfg.CornerCount) * 4 * static_cast<int64_t>(sizeof(uint32_t));
            graph.Import(loom::BufferImportDeclaration{ .Key = CornerCellsKey, .ByteSize = cornerU4 });
            graph.Import(loom::BufferImportDeclaration{ .Key = CellCornersKey, .ByteSize = sizes.CellU4 });
            graph.Import(loom::BufferImportDeclaration{ .Key = EdgeNormalLenKey, .ByteSize = sizes.EdgeF4 });
            graph.Import(loom::BufferImportDeclaration{ .Key = EdgeMidDistKey, .ByteSize = sizes.EdgeF4 });

            graph.Import(loom::BufferImportDeclaration{ .Key = SeaStateKey, .ByteSize = static_cast<int64_t>(sizeof(float)) * 4 });
            graph.Import(loom::BufferImportDeclaration{ .Key = ArcBudgetKey, .ByteSize = static_cast<int64_t>(sizeof(float)) * 16 });
            graph.Import(loom::BufferImportDeclaration{ .Key = MantleSourcesKey, .ByteSize = cfg.MantleSourceBytes });
            graph.Import(loom::BufferImportDeclaration{ .Key = PlateTurnKey, .ByteSize = static_cast<int64_t>(k_PlateTurnCells * 4u * sizeof(float)) });

            graph.Import(loom::BufferImportDeclaration{ .Key = RockFamilyKey, .ByteSize = sizes.CellF1 * k_MarkerFamilyCount });

            if (cfg.MarkerTileCount > 0)
            {
                const int64_t allocBytes = static_cast<int64_t>(k_MarkerAllocHeaderInts + cfg.MarkerPoolTiles)
                    * static_cast<int64_t>(sizeof(int32_t));
                graph.Import(loom::BufferImportDeclaration{ .Key = MarkerPoolKey, .ByteSize = sizes.MarkerPool });
                graph.Import(loom::BufferImportDeclaration{ .Key = MarkerPageTableKey, .ByteSize = sizes.MarkerTileU1 });
                graph.Import(loom::BufferImportDeclaration{ .Key = MarkerTileCountKey, .ByteSize = sizes.MarkerTileU1 });
                graph.Import(loom::BufferImportDeclaration{ .Key = MarkerAllocatorKey, .ByteSize = allocBytes });
                graph.Import(loom::BufferImportDeclaration{ .Key = FoldFieldKey, .ByteSize = sizes.CellF4 });
                graph.Import(loom::BufferImportDeclaration{ .Key = MarkerHistoryKey, .ByteSize = sizes.CellF4 });
                graph.Import(loom::BufferImportDeclaration{ .Key = VolcHistoryKey, .ByteSize = sizes.CellF4 });
                graph.Import(loom::BufferImportDeclaration{ .Key = TectHistoryKey, .ByteSize = sizes.CellF4 });
                graph.Import(loom::BufferImportDeclaration{ .Key = RockTimesKey, .ByteSize = sizes.CellF4 });
            }
        }

        void DeclarePersistentCellBuffers(loom::GraphBuilder& graph, const GraphConfig& cfg, const GraphBufferSizes& sizes)
        {
            DeclarePersistentBuffer(graph, CellLandKey, sizes.CellF1, cfg);
            // Persistent graph-owned solve buffers (live across Prep -> the solve -> VelAndEdot)
            DeclarePersistentBuffer(graph, CellCoeffKey, sizes.CellF4, cfg);
            DeclarePersistentBuffer(graph, CellForceKey, sizes.CellF4, cfg);
            DeclarePersistentBuffer(graph, CellGradKey, sizes.CellF4, cfg);
            const int64_t cornerF1 = static_cast<int64_t>(cfg.CornerCount) * static_cast<int64_t>(sizeof(float));
            DeclarePersistentBuffer(graph, CornerForceKey, cornerF1 * 8, cfg);
            DeclarePersistentBuffer(graph, CornerPowerKey, cornerF1, cfg);
            DeclarePersistentBuffer(graph, HotspotDepositKey, sizes.CellF2, cfg);
            DeclarePersistentBuffer(graph, WearStepKey, sizes.CellF1, cfg);
            DeclarePersistentBuffer(graph, ChannelMovedKey, sizes.CellF1, cfg);
        }

        loom::PingPong<loom::Buffer> DeclarePerFrameBuffers(loom::GraphBuilder& graph,
                                                            const GraphConfig& cfg,
                                                            const GraphBufferSizes& sizes)
        {
            // Frame-lifetime scratch buffers
            const int64_t sourceCount = cfg.MantleSourceBytes / static_cast<int64_t>(k_MantleSourceStride * 4u * sizeof(float));
            DeclarePerFrameBuffer(graph, MantleAwakeKey, (sourceCount + 1) * 2 * static_cast<int64_t>(sizeof(uint32_t)));
            DeclarePerFrameBuffer(graph, MantleSamplesKey, sourceCount * k_MantleSamplesPerSource * 4 * static_cast<int64_t>(sizeof(float)));
            DeclarePerFrameBuffer(graph, ScaleKey, sizes.CellF1);
            DeclarePerFrameBuffer(graph, ThicknessStage1Key, sizes.CellF1);
            DeclarePerFrameBuffer(graph, VolcStage1Key, sizes.CellF1);
            DeclarePerFrameBuffer(graph, TraitStage1Key, sizes.CellF1);
            DeclarePerFrameBuffer(graph, DamageStage1Key, sizes.CellF1);
            DeclarePerFrameBuffer(graph, CrustHeatStage1Key, sizes.CellF1);
            DeclarePerFrameBuffer(graph, MaficStage1Key, sizes.CellF1);
            DeclarePerFrameBuffer(graph, LipStage1Key, sizes.CellF1);
            DeclarePerFrameBuffer(graph, BasinFillStage1Key, sizes.CellF1);
            DeclarePerFrameBuffer(graph, ThicknessScratchKey, sizes.CellF1);
            DeclarePerFrameBuffer(graph, VolcScratchKey, sizes.CellF1);
            DeclarePerFrameBuffer(graph, TraitScratchKey, sizes.CellF1);
            DeclarePerFrameBuffer(graph, DamageScratchKey, sizes.CellF1);
            DeclarePerFrameBuffer(graph, CrustHeatScratchKey, sizes.CellF1);
            DeclarePerFrameBuffer(graph, MaficScratchKey, sizes.CellF1);
            DeclarePerFrameBuffer(graph, LipScratchKey, sizes.CellF1);
            DeclarePerFrameBuffer(graph, BasinFillScratchKey, sizes.CellF1);
            const loom::PingPong<loom::Buffer> smoothRing = DeclarePerFramePingPong(graph, SmoothKey, sizes.CellF2);
            DeclarePerFrameBuffer(graph, AdvectRangeKey, sizes.CellF2);
            DeclarePerFrameBuffer(graph, OceanStateScratchKey, sizes.CellF2);
            DeclarePerFrameBuffer(graph, AdvectGradKey, sizes.CellF4);
            DeclarePerFrameBuffer(graph, EdgeFluxKey, sizes.EdgeF1);
            // A declared resource that no pass uses gets no usage flags, and Realize fails on it: declare a buffer or ring
            // only when a pass uses it
            if (cfg.ForearcDilatePasses > 0)
            {
                DeclarePerFrameBuffer(graph, OceanStateDilateAKey, sizes.CellF2);
            }

            if (cfg.ForearcDilatePasses > 1)
            {
                DeclarePerFrameBuffer(graph, OceanStateDilateBKey, sizes.CellF2);
            }

            if (cfg.Slab)
            {
                DeclarePerFrameBuffer(graph, SlabNextKey, sizes.CellF4);
            }

            if (cfg.SeaMud)
            {
                DeclarePerFrameBuffer(graph, SeaMudNextKey, sizes.CellF1);
            }

            DeclarePerFrameBuffer(graph, ArcAKey, sizes.CellF4);
            DeclarePerFrameBuffer(graph, ArcPartialKey, sizes.Partial * 4);
            return smoothRing;
        }

        void DeclareFlexureBuffers(loom::GraphBuilder& graph,
                                   const GraphConfig& cfg,
                                   const GraphBufferSizes& sizes,
                                   std::optional<loom::PingPong<loom::Buffer>>& flex_ring,
                                   loom::ResourceKey<loom::Buffer>& flex_initial)
        {
            if (cfg.FlexureSweeps > 0)
            {
                flex_ring.emplace(DeclarePerFramePingPong(graph, FlexStateKey, sizes.CellF2));
                flex_initial = flex_ring->Initial();
            }
            else
            {
                DeclarePerFrameBuffer(graph, FlexStateKey, sizes.CellF2);
            }

            DeclarePerFrameBuffer(graph, FlexBaseKey, sizes.CellF1);
        }

        void DeclareMarkerBuffers(loom::GraphBuilder& graph,
                                  const GraphConfig& cfg,
                                  const GraphBufferSizes& sizes)
        {
            if (cfg.MarkerTileCount <= 0)
            {
                return;
            }

            const int64_t migrateRecBytes = static_cast<int64_t>(cfg.MarkerMigrateCap) * static_cast<int64_t>(k_MarkerRecordBytes);
            const int64_t migrateCellBytes = static_cast<int64_t>(cfg.MarkerMigrateCap) * static_cast<int64_t>(sizeof(uint32_t));

            DeclarePerFrameBuffer(graph, MarkerMigrateBufKey, migrateRecBytes);
            DeclarePerFrameBuffer(graph, MarkerMigrateCellKey, migrateCellBytes);
            DeclarePerFrameBuffer(graph, MarkerTileNeedKey, sizes.MarkerTileU1);
            DeclarePerFrameBuffer(graph, MarkerTraitRawKey, sizes.CellF1);
        }

        struct FrameResourceRings
        {
            loom::PingPong<loom::Buffer> SmoothRing;
            std::optional<loom::PingPong<loom::Buffer>> FlexRing;
            loom::ResourceKey<loom::Buffer> FlexInitial = FlexStateKey;
        };

        FrameResourceRings ImportAndDeclareResources(loom::GraphBuilder& graph,
                                                     const GraphConfig& cfg,
                                                     std::vector<MgLevelKeys>& out_level_keys,
                                                     std::vector<DumpBuffer>& out_debug_dumps,
                                                     std::vector<loom::ResourceKey<loom::Buffer>>& out_debug_keys)
        {
            const GraphBufferSizes sizes = detail::GetGraphBufferSizes(cfg);
            ImportPersistentBuffers(graph, cfg, sizes);
            DeclarePersistentCellBuffers(graph, cfg, sizes);

            detail::ImportAndDeclareSolverBuffers(graph, cfg, sizes, out_level_keys, out_debug_dumps, out_debug_keys);

            FrameResourceRings rings
            {
                .SmoothRing = DeclarePerFrameBuffers(graph, cfg, sizes),
                .FlexRing = std::nullopt,
                .FlexInitial = FlexStateKey,
            };
            DeclareFlexureBuffers(graph, cfg, sizes, rings.FlexRing, rings.FlexInitial);
            DeclareMarkerBuffers(graph, cfg, sizes);

            // GPU map sheet image for FrameCapture
            graph.Declare(loom::ImageDeclaration
            {
                .Key = SheetImageKey,
                .Lifetime = loom::ResourceLifetime::Persistent,
                .Format = lodestone::TextureFormat::RGBA8Unorm,
                .Extent = loom::ExtentSource::Fixed(static_cast<int32_t>(cfg.SheetWidth),
                                                    static_cast<int32_t>(cfg.SheetHeight),
                                                    1),
                .Mips = loom::MipSource::One(),
                .Layers = loom::LayerSource::Fixed(1),
                .Cpu = loom::CpuAccess::Readback,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });

            return rings;
        }
    }

    bool MakeGraphConfig(const SphereMeshData& mesh,
                         const SphereSceneData& scene,
                         const MultigridData& mg,
                         const RunOptions& options,
                         GraphConfig& out_config)
    {
        const size_t sourceCount = scene.MantleSourceRecords.size() / (size_t{ k_MantleSourceStride } * 4u);

        if (sourceCount > k_MaxMantleSources)
        {
            std::cerr << std::format("PlanetContinuumSphere: {} mantle sources, at most {} fit. Use a shorter span.\n", sourceCount, k_MaxMantleSources);
            return false;
        }

        const int32_t partialCount = (mesh.CellCount + k_ReduceThreads - 1) / k_ReduceThreads;
        const int32_t smoothSweeps = std::max(
            1,
            static_cast<int32_t>(std::ceil((k_StrainBlurKm * k_StrainBlurKm) / (2.0 * 0.18 * mesh.DxKm * mesh.DxKm))));
        const double hMeters = k_ChannelHMaxKm * 1000.0;
        const planet::PlanetConstants& world = options.World;
        const double kappaPerS = (world.CrustDensityKgPerM3 * world.GravityMPerS2) * (hMeters * hMeters * hMeters)
            / (12.0 * k_ChannelMuPaS);
        const double kFull = kappaPerS * 1e-6 * k_SecondsPerMy * world.CrustBuoyancy;
        const int32_t channelSubsteps = std::max(
            1,
            static_cast<int32_t>(std::ceil(scene.Time.StepMy() * kFull * SoftestRockFlow(scene, options) / (0.18 * mesh.DxKm * mesh.DxKm))));

        int32_t flexureSweeps = 0;

        if (world.ElasticThicknessKm > 0.0)
        {
            const double teM = world.ElasticThicknessKm * 1000.0;
            const double rigidity = (k_FlexureYoungsModulusPa * teM * teM * teM)
                / (12.0 * (1.0 - (k_FlexurePoisson * k_FlexurePoisson)));
            const double restoring = world.MantleDensityKgPerM3 * world.GravityMPerS2;
            const double lambdaKm2 = std::sqrt(rigidity / restoring) * 1.0e-6;
            const double c2d = 4.0 * lambdaKm2 / (mesh.DxKm * mesh.DxKm);
            flexureSweeps = std::clamp(static_cast<int32_t>(std::ceil(12.0 * c2d)), 16, 320);

            if ((flexureSweeps & 1) != 0)
            {
                ++flexureSweeps;
            }
        }

        std::vector<int32_t> levelCells{ mesh.CellCount };
        std::vector<int32_t> levelRestrictEntries{ 0 };
        std::vector<int32_t> levelGalEntries;

        levelCells.reserve(mg.CoarseMeshes.size() + 1);
        levelRestrictEntries.reserve(mg.CoarseMeshes.size() + 1);

        for (const SphereMeshData& coarse : mg.CoarseMeshes)
        {
            levelCells.push_back(coarse.CellCount);
            levelRestrictEntries.push_back(static_cast<int32_t>(mg.RestrictList[levelCells.size() - 1u].size()));
        }

        levelGalEntries.reserve(mg.GalCols.size());
        for (const std::vector<uint32_t>& cols : mg.GalCols)
        {
            levelGalEntries.push_back(static_cast<int32_t>(cols.size()));
        }

        std::vector<int32_t> levelApEntries;
        levelApEntries.reserve(mg.ApCols.size());
        for (const std::vector<uint32_t>& cols : mg.ApCols)
        {
            levelApEntries.push_back(static_cast<int32_t>(cols.size()));
        }

        std::vector<int32_t> levelRapTerms;
        levelRapTerms.reserve(mg.RapTerms.size());
        for (const std::vector<uint16_t>& terms : mg.RapTerms)
        {
            levelRapTerms.push_back(static_cast<int32_t>(terms.size()));
        }

        if (levelCells.back() != k_GalDirectCells)
        {
            std::println(stderr, "PlanetContinuumSphere: coarsest level has {} cells, GalDirectCS needs {}", levelCells.back(), k_GalDirectCells);
            return false;
        }

        if (mg.ColourCount >= k_GalMaxColours)
        {
            std::println(stderr, "PlanetContinuumSphere: probe colouring needs more than {} colours", k_GalMaxColours);
            return false;
        }

        const int32_t markerTileCount = (mesh.Order >= 3u) ? (mesh.CellCount >> k_MarkerTileShift) : 0;
        // Room for every tile: with less, crust that spreads over the whole planet loses its markers
        const int32_t markerPoolTiles = markerTileCount;
        const int32_t markerMigrateCap = std::max(16384, mesh.CellCount / 2);

        const int32_t forearcCells = std::max(1, static_cast<int32_t>(std::round(k_ForearcWidthKm / mesh.DxKm)));
        const int32_t forearcDilatePasses = forearcCells - 1;

        // Size propagation reach for the shallowest young-slab dip (0 My ocean age -> baseDip - 19.25 deg).
        const double minDipDeg = std::clamp(options.SlabDipDeg - 19.25, 15.0, 70.0);
        const double minDipRad = minDipDeg * (std::numbers::pi / 180.0);
        const double maxPeakDistKm = options.SlabDepthKm / std::tan(minDipRad);
        const double reachKm = maxPeakDistKm + (2.5 * options.ArcBandWidthKm);
        const int32_t arcPropPasses = std::clamp(static_cast<int32_t>(std::ceil((1.42 * reachKm) / mesh.DxKm)), 2, 48);

        // Multigrid levels: level 0 shares the simulation's mesh, coefficient, gradient and traction keys.
        const int32_t levelCount = static_cast<int32_t>(levelCells.size());

        out_config = GraphConfig
        {
            .CellCount = mesh.CellCount,
            .EdgeCount = mesh.EdgeCount,
            .SmoothSweeps = smoothSweeps,
            .ChannelSubsteps = channelSubsteps,
            .ForearcDilatePasses = forearcDilatePasses,
            .ArcPropPasses = arcPropPasses,
            .Denude = options.Wear > 0.0,
            .Slab = options.SlabPull > 0.0 || options.QuietCoast > 0.0,
            .SeaMud = HasSeaMud(options),
            .FlexureSweeps = flexureSweeps,
            .PartialCount = partialCount,
            .MarkerTileCount = markerTileCount,
            .MarkerPoolTiles = markerPoolTiles,
            .MarkerMigrateCap = markerMigrateCap,
            .SheetWidth = k_SheetWidth,
            .SheetHeight = k_SheetHeight,
            .MantleSourceBytes = static_cast<int64_t>(scene.MantleSourceRecords.size() * sizeof(float)),
            .LevelCells = std::move(levelCells),
            .LevelRestrictEntries = std::move(levelRestrictEntries),
            .LevelGalEntries = std::move(levelGalEntries),
            .LevelApEntries = std::move(levelApEntries),
            .LevelRapTerms = std::move(levelRapTerms),
            .ProbeColours = mg.ColourCount,
            .CornerCount = static_cast<int32_t>(mesh.CornerCells.size() / 4u),
            .GalAssemble = options.GalAssemble,
            .PersistentCpuAccess = options.DumpGroupsDir.empty() ? loom::CpuAccess::None : loom::CpuAccess::Readback,
            .DebugLevelCopies = !options.DumpGroupsDir.empty(),
            .LevelCount = levelCount
        };

        return true;
    }

    void BuildGraph(loom::GraphBuilder& graph,
                    const GraphConfig& cfg,
                    std::vector<MgLevelKeys>& out_level_keys,
                    std::vector<DumpBuffer>& out_debug_dumps)
    {
        std::vector<loom::ResourceKey<loom::Buffer>> debugKeys;
        const FrameResourceRings rings = ImportAndDeclareResources(graph, cfg, out_level_keys, out_debug_dumps, debugKeys);

        const auto buildSequence = [&](loom::SequenceBuilder& seq)
        {
            // Every pass binds by name under "Sphere." (the multigrid passes use their level's prefix, then restore it).
            // Explicit binds remain only for history reads, ping-pong slots, aliases, and other levels' buffers.
            seq.SetBindPrefix("Sphere.");

            detail::BuildPrepPassGroup(cfg, seq);

            detail::BuildSolverPassGroups(graph, cfg, seq, out_level_keys, debugKeys);

            detail::BuildVelAndEdotPassGroup(cfg, seq, rings.SmoothRing);
            detail::BuildTransportPassGroup(graph, cfg, seq);
            detail::BuildMarkerPassGroups(cfg, seq);
            detail::BuildFlexurePassGroup(cfg, seq, rings.FlexRing, rings.FlexInitial);
            detail::BuildRenderSheetPassGroup(cfg, seq);
        };

        graph.AddSequence(MainSequence, buildSequence);
    }

    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("{} {}: {} (pass '{}', resource '{}')\n",
                                     loom::ToString(diagnostic.Code), loom::ToString(diagnostic.Severity),
                                     loom::SummaryOf(diagnostic.Code), diagnostic.Pass.Name, diagnostic.Resource.Name);
        }
    }
}
