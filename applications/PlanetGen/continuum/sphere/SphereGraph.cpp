#include "SphereGraph.hpp"
#include "Iteration.hpp"
#include "LoomKeys.hpp"
#include "ShaderLibrary.host.hpp"
#include "SphereConstants.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "LoomDiagnostic.hpp"
#include "PassBuilders.hpp"
#include "ResourceFlags.hpp"
#include "SequenceBuilder.hpp"
#include "SphereTypes.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <iostream>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace continuum::sphere
{

    namespace
    {
        struct GraphBufferSizes
        {
            int64_t CellF1;
            int64_t CellF2;
            int64_t CellF4;
            int64_t CellU4;
            int64_t EdgeU2;
            int64_t EdgeF1;
            int64_t EdgeF4;
            int64_t Partial;
        };

        GraphBufferSizes GetGraphBufferSizes(const GraphConfig& cfg)
        {
            const int64_t cellF1Bytes = static_cast<int64_t>(cfg.CellCount) * static_cast<int64_t>(sizeof(float));
            const int64_t cellF2Bytes = cellF1Bytes * 2;
            const int64_t cellF4Bytes = cellF1Bytes * 4;
            const int64_t cellU4Bytes = static_cast<int64_t>(cfg.CellCount) * static_cast<int64_t>(sizeof(uint32_t)) * 4;
            const int64_t edgeU2Bytes = static_cast<int64_t>(cfg.EdgeCount) * static_cast<int64_t>(sizeof(uint32_t)) * 2;
            const int64_t edgeF1Bytes = static_cast<int64_t>(cfg.EdgeCount) * static_cast<int64_t>(sizeof(float));
            const int64_t edgeF4Bytes = edgeF1Bytes * 4;
            const int64_t partialBytes = static_cast<int64_t>(cfg.PartialCount) * static_cast<int64_t>(sizeof(float));

            return GraphBufferSizes
            {
                .CellF1 = cellF1Bytes,
                .CellF2 = cellF2Bytes,
                .CellF4 = cellF4Bytes,
                .CellU4 = cellU4Bytes,
                .EdgeU2 = edgeU2Bytes,
                .EdgeF1 = edgeF1Bytes,
                .EdgeF4 = edgeF4Bytes,
                .Partial = partialBytes
            };
        }

        void DeclareSameSizedPersistentBuffers(loom::GraphBuilder& graph, const std::span<const loom::ResourceKey<loom::Buffer>> keys, int64_t byteSize)
        {
            for (const auto& key : keys)
            {
                graph.Import(loom::BufferImportDeclaration{ .Key = key, .ByteSize = byteSize });
            }
        }

        void ImportPersistentBuffers(loom::GraphBuilder& graph, const GraphConfig& cfg, const GraphBufferSizes& sizes)
        {
            using BufferKey = loom::ResourceKey<loom::Buffer>;
            graph.Import(loom::BufferImportDeclaration{ .Key = ParamsKey, .ByteSize = static_cast<int64_t>(sizeof(UniformsHost)) });

            auto F1SizedKeys = std::array<BufferKey, 12>
            {
                LipKey, ThicknessKey, VolcKey, TraitKey, DamageKey, BasinFillKey, LipDepositKey, BasinTargetKey,
                FlexureOffsetKey, DynamicTopoKey, EdotKey, OceanElevKey
            };
            DeclareSameSizedPersistentBuffers(graph, F1SizedKeys, sizes.CellF1);

            graph.Import(loom::BufferImportDeclaration{ .Key = OceanStateKey, .ByteSize = sizes.CellF2 });

            auto F4SizedKeys = std::array<BufferKey, 7>
            {
                CellPosKey, CellNbrWKey, DriveAKey, DriveBKey, DriveKey, VelKey, PtDvKey
            };
            DeclareSameSizedPersistentBuffers(graph, F4SizedKeys, sizes.CellF4);

            graph.Import(loom::BufferImportDeclaration{ .Key = CellEdgesKey, .ByteSize = sizes.CellU4 });
            graph.Import(loom::BufferImportDeclaration{ .Key = CellNbrsKey, .ByteSize = sizes.CellU4 });
            graph.Import(loom::BufferImportDeclaration{ .Key = EdgeCellsKey, .ByteSize = sizes.EdgeU2 });
            graph.Import(loom::BufferImportDeclaration{ .Key = EdgeNormalLenKey, .ByteSize = sizes.EdgeF4 });
            graph.Import(loom::BufferImportDeclaration{ .Key = EdgeMidDistKey, .ByteSize = sizes.EdgeF4 });

            graph.Import(loom::BufferImportDeclaration{ .Key = SeaStateKey, .ByteSize = static_cast<int64_t>(sizeof(float)) * 4 });
            graph.Import(loom::BufferImportDeclaration{ .Key = ArcBudgetKey, .ByteSize = static_cast<int64_t>(sizeof(float)) * 16 });
            graph.Import(loom::BufferImportDeclaration{ .Key = MantleSourcesKey, .ByteSize = cfg.MantleSourceBytes });
            graph.Import(loom::BufferImportDeclaration{ .Key = NormResultKey, .ByteSize = static_cast<int64_t>(sizeof(float)) });

            if (cfg.MarkerTileCount > 0)
            {
                const int64_t allocBytes = static_cast<int64_t>(k_MarkerAllocHeaderInts + cfg.MarkerPoolTiles)
                    * static_cast<int64_t>(sizeof(int32_t));
                graph.Import(loom::BufferImportDeclaration{ .Key = MarkerAllocatorKey, .ByteSize = allocBytes });
                graph.Import(loom::BufferImportDeclaration{ .Key = RockFamilyKey, .ByteSize = sizes.CellF1 * k_MarkerFamilyCount });
                graph.Import(loom::BufferImportDeclaration{ .Key = ResurfaceAgeKey, .ByteSize = sizes.CellF1 });
                graph.Import(loom::BufferImportDeclaration{ .Key = FoldFieldKey, .ByteSize = sizes.CellF4 });
                graph.Import(loom::BufferImportDeclaration{ .Key = MarkerHistoryKey, .ByteSize = sizes.CellF4 });
            }

        }

        void DeclarePersistentBuffer(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes, const GraphConfig& cfg)
        {
            graph.Declare(loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Persistent,
                .Size = loom::SizeSource::Bytes(bytes),
                .Cpu = cfg.PersistentCpuAccess,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
        }

        void DeclarePersistentCellBuffers(loom::GraphBuilder& graph, const GraphConfig& cfg, const GraphBufferSizes& sizes)
        {
            
            DeclarePersistentBuffer(graph, CellLandKey, sizes.CellF1, cfg);
            // Persistent graph-owned solve buffers (live across Prep -> PtBatch -> VelAndEdot)
            DeclarePersistentBuffer(graph, CellCoeffKey, sizes.CellF4, cfg);
            DeclarePersistentBuffer(graph, CellForceKey, sizes.CellF4, cfg);
            DeclarePersistentBuffer(graph, CellGradKey, sizes.CellF4, cfg);
            DeclarePersistentBuffer(graph, EdgeTractionKey, sizes.EdgeF4, cfg);
        }

        void DeclarePerFrameBuffer(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes)
        {
            graph.Declare(loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Frame,
                .Size = loom::SizeSource::Bytes(bytes),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
        }

        loom::PingPong<loom::Buffer> DeclarePerFramePingPong(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes)
        {
            return graph.DeclarePingPong(loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Frame,
                .Size = loom::SizeSource::Bytes(bytes),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
        }
    }

    bool MakeGraphConfig(const SphereMeshData& mesh,
                         const SphereSceneData& scene,
                         const MultigridData& mg,
                         const RunOptions& options,
                         GraphConfig& out_config)
    {
        const int32_t partialCount = (mesh.CellCount + k_ReduceThreads - 1) / k_ReduceThreads;
        const int32_t smoothSweeps = std::max(
            1,
            static_cast<int32_t>(std::ceil((k_LwKm * k_LwKm) / (2.0 * 0.18 * mesh.DxKm * mesh.DxKm))));
        const double hMeters = k_ChannelHMaxKm * 1000.0;
        const double kappaPerS = (k_RhoCrustKgPerM3 * k_GravityMPerS2) * (hMeters * hMeters * hMeters) / (12.0 * k_ChannelMuPaS);
        const double kFull = kappaPerS * 1e-6 * k_SecondsPerMy * k_ElevPerT;
        // Denudation shares the channel substeps; its peak coefficient is D * w_max.
        const double erosionPeak = options.ErosionDKm2PerMy * k_ErosionWMax;
        const int32_t channelSubsteps = std::max(
            1,
            static_cast<int32_t>(std::ceil(scene.DtMy * std::max(kFull, erosionPeak) / (0.18 * mesh.DxKm * mesh.DxKm))));

        int32_t flexureSweeps = 0;

        if (options.FlexureTeKm > 0.0)
        {
            const double teM = options.FlexureTeKm * 1000.0;
            const double rigidity = (k_FlexureYoungsModulusPa * teM * teM * teM)
                / (12.0 * (1.0 - (k_FlexurePoisson * k_FlexurePoisson)));
            const double restoring = k_RhoMantleKgPerM3 * k_GravityMPerS2;
            const double lambdaKm2 = std::sqrt(rigidity / restoring) * 1.0e-6;
            const double c2d = 4.0 * lambdaKm2 / (mesh.DxKm * mesh.DxKm);
            flexureSweeps = std::clamp(static_cast<int32_t>(std::ceil(12.0 * c2d)), 16, 320);

            if ((flexureSweeps & 1) != 0)
            {
                ++flexureSweeps;
            }
        }

        std::vector<int32_t> levelCells{ mesh.CellCount };
        std::vector<int32_t> levelEdges{ mesh.EdgeCount };
        std::vector<int32_t> levelRestrictEntries{ 0 };
        std::vector<int32_t> levelGalEntries;

        for (const SphereMeshData& coarse : mg.CoarseMeshes)
        {
            levelCells.push_back(coarse.CellCount);
            levelEdges.push_back(coarse.EdgeCount);
            levelRestrictEntries.push_back(static_cast<int32_t>(mg.RestrictList[levelCells.size() - 1u].size() / 2u));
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

        if (options.Solver == SolverKind::Multigrid && levelCells.back() != k_GalDirectCells)
        {
            std::println(stderr, "PlanetContinuumSphere: coarsest level has {} cells, GalDirectCS needs {}", levelCells.back(), k_GalDirectCells);
            return false;
        }

        if (options.Solver == SolverKind::Multigrid && mg.ColourCount >= k_GalMaxColours)
        {
            std::println(stderr, "PlanetContinuumSphere: probe colouring needs more than {} colours", k_GalMaxColours);
            return false;
        }

        const int32_t markerTileCount = (mesh.Order >= 3u) ? (mesh.CellCount >> k_MarkerTileShift) : 0;
        const int32_t markerPoolTiles = (mesh.Order <= 7u)
            ? markerTileCount
            : std::max(64, (markerTileCount * 4) / 5);
        const int32_t markerMigrateCap = std::max(16384, mesh.CellCount / 2);

        const int32_t forearcCells = std::max(1, static_cast<int32_t>(std::round(k_ForearcWidthKm / mesh.DxKm)));
        const int32_t forearcDilatePasses = forearcCells - 1;
        const int32_t arcPropPasses = std::clamp(static_cast<int32_t>(std::round(k_ArcReachKm / mesh.DxKm)), 1, 8);

        out_config = GraphConfig
        {
            .CellCount = mesh.CellCount,
            .EdgeCount = mesh.EdgeCount,
            .SmoothSweeps = smoothSweeps,
            .ChannelSubsteps = channelSubsteps,
            .ForearcDilatePasses = forearcDilatePasses,
            .ArcPropPasses = arcPropPasses,
            .Denude = options.DenudeTauMy > 0.0,
            .FlexureSweeps = flexureSweeps,
            .PartialCount = partialCount,
            .MarkerTileCount = markerTileCount,
            .MarkerPoolTiles = markerPoolTiles,
            .MarkerMigrateCap = markerMigrateCap,
            .SheetWidth = k_SheetWidth * options.SheetScale,
            .SheetHeight = k_SheetHeight * options.SheetScale,
            .MantleSourceBytes = static_cast<int64_t>(scene.MantleSourceRecords.size() * sizeof(float)),
            .LevelCells = std::move(levelCells),
            .LevelEdges = std::move(levelEdges),
            .LevelRestrictEntries = std::move(levelRestrictEntries),
            .LevelGalEntries = std::move(levelGalEntries),
            .LevelApEntries = std::move(levelApEntries),
            .ProbeColours = mg.ColourCount,
            .GalAssemble = options.GalAssemble,
            .FineSmoother = options.FineSmoother,
            .PersistentCpuAccess = options.DumpGroupsDir.empty() ? loom::CpuAccess::None : loom::CpuAccess::Readback,
            .DebugLevelCopies = !options.DumpGroupsDir.empty(),
        };

        return true;
    }

    void BuildGraph(loom::GraphBuilder& graph,
                    const GraphConfig& cfg,
                    std::vector<MgLevelKeys>& out_level_keys,
                    std::vector<DumpBuffer>& out_debug_dumps)
    {
        // Get sizes shared by most buffers
        const GraphBufferSizes sizes = GetGraphBufferSizes(cfg);
        // Import (provide) the cell and persistent buffers we made 
        ImportPersistentBuffers(graph, cfg, sizes);
        // Ask the backend to make (declare) the buffers we haven't made
        DeclarePersistentCellBuffers(graph, cfg, sizes);

        // Multigrid levels: level 0 shares the simulation's mesh, coefficient, gradient and traction keys. The
        // pseudo-transient solve has no levels.
        const int32_t levelCount = cfg.LevelGalEntries.empty() ? 0 : static_cast<int32_t>(cfg.LevelCells.size());
        const auto runtimeKey = [&graph](const std::string& name)
        {
            return loom::ResourceKey<loom::Buffer>::FromName(graph, name);
        };

        out_level_keys.clear();

        for (int32_t level = 0; level < levelCount; ++level)
        {
            const std::string prefix = (level == 0) ? std::string{ "Sphere." } : std::format("Sphere.L{}.", level);
            out_level_keys.push_back(MgLevelKeys
            {
                .Prefix = prefix,
                .Params = runtimeKey(prefix + "Params"),
                .CellPos = runtimeKey(prefix + "CellPos"),
                .CellEdges = runtimeKey(prefix + "CellEdges"),
                .EdgeCells = runtimeKey(prefix + "EdgeCells"),
                .EdgeNormalLen = runtimeKey(prefix + "EdgeNormalLen"),
                .EdgeMidDist = runtimeKey(prefix + "EdgeMidDist"),
                .CellCoeff = runtimeKey(prefix + "CellCoeff"),
                .CellGrad = runtimeKey(prefix + "CellGrad"),
                .EdgeTraction = runtimeKey(prefix + "EdgeTraction"),
                .MgX = runtimeKey(prefix + "MgX"),
                .MgB = runtimeKey(prefix + "MgB"),
                .MgR = runtimeKey(prefix + "MgR"),
                .GalXF = runtimeKey(prefix + "GalXF"),
                .GalBlocksH = runtimeKey(prefix + "GalBlocksH"),
                .GalRowScale = runtimeKey(prefix + "GalRowScale"),
                .GalRowStart = runtimeKey(prefix + "GalRowStart"),
                .GalCols = runtimeKey(prefix + "GalCols"),
                .GalBlocks = runtimeKey(prefix + "GalBlocks"),
                .GalRowOf = runtimeKey(prefix + "GalRowOf"),
                .GalFrameW = runtimeKey(prefix + "GalFrameW"),
                .ApRowStart = runtimeKey(prefix + "ApRowStart"),
                .ApCols = runtimeKey(prefix + "ApCols"),
                .ApRowOf = runtimeKey(prefix + "ApRowOf"),
                .ApBlocks = runtimeKey(prefix + "ApBlocks"),
                .GalInverse = runtimeKey(prefix + "GalInverse"),
                .GalSmoothInv = runtimeKey(prefix + "GalSmoothInv"),
                .ProlongIdx = runtimeKey(prefix + "ProlongIdx"),
                .ProlongW = runtimeKey(prefix + "ProlongW"),
                .ProlongNorm = runtimeKey(prefix + "ProlongNorm"),
                .RestrictStart = runtimeKey(prefix + "RestrictStart"),
                .RestrictList = runtimeKey(prefix + "RestrictList"),
            });
        }

        for (int32_t level = 0; level < levelCount; ++level)
        {
            const MgLevelKeys& keys = out_level_keys[static_cast<size_t>(level)];
            const int64_t cells = cfg.LevelCells[static_cast<size_t>(level)];
            const int64_t f1 = cells * static_cast<int64_t>(sizeof(float));
            const int64_t galEntries = cfg.LevelGalEntries[static_cast<size_t>(level)];

            // Coarse levels are Galerkin: they need positions, land masks and the transfer tables, not the mesh edges
            if (level > 0)
            {
                graph.Import(loom::BufferImportDeclaration{ .Key = keys.Params, .ByteSize = static_cast<int64_t>(sizeof(UniformsHost)) });
                graph.Import(loom::BufferImportDeclaration{ .Key = keys.CellPos, .ByteSize = f1 * 4 });
                graph.Import(loom::BufferImportDeclaration{ .Key = keys.RestrictStart, .ByteSize = (cells + 1) * 4 });
                graph.Import(loom::BufferImportDeclaration
                {
                    .Key = keys.RestrictList,
                    .ByteSize = static_cast<int64_t>(cfg.LevelRestrictEntries[static_cast<size_t>(level)]) * 8,
                });
                DeclarePersistentBuffer(graph, keys.CellCoeff, f1 * 4, cfg);
                graph.Import(loom::BufferImportDeclaration{ .Key = keys.GalRowOf, .ByteSize = galEntries * 4 });
            }
            else if (cfg.GalAssemble == GalAssembleKind::Probe)
            {
                graph.Import(loom::BufferImportDeclaration{ .Key = GalColourKey, .ByteSize = f1 });
                DeclarePersistentBuffer(graph, GalProbeXKey, f1 * 4, cfg);
                DeclarePersistentBuffer(graph, GalProbeYKey, f1 * 4, cfg);
            }

            graph.Import(loom::BufferImportDeclaration{ .Key = keys.GalRowStart, .ByteSize = (cells + 1) * 4 });
            graph.Import(loom::BufferImportDeclaration{ .Key = keys.GalCols, .ByteSize = galEntries * 4 });
            DeclarePersistentBuffer(graph, keys.GalBlocks, galEntries * 16, cfg);

            // The residual and the transfer tables exist on every level but the coarsest
            if (level + 1 < levelCount)
            {
                graph.Import(loom::BufferImportDeclaration{ .Key = keys.ProlongIdx, .ByteSize = f1 * 4 });
                graph.Import(loom::BufferImportDeclaration{ .Key = keys.ProlongW, .ByteSize = f1 * 4 });
                DeclarePersistentBuffer(graph, keys.ProlongNorm, f1, cfg);
                DeclarePersistentBuffer(graph, keys.MgR, f1 * 4, cfg);
                DeclarePersistentBuffer(graph, keys.GalFrameW, f1 * 16, cfg);
                const int64_t apEntries = cfg.LevelApEntries[static_cast<size_t>(level)];
                graph.Import(loom::BufferImportDeclaration{ .Key = keys.ApRowStart, .ByteSize = (cells + 1) * 4 });
                graph.Import(loom::BufferImportDeclaration{ .Key = keys.ApCols, .ByteSize = apEntries * 4 });
                graph.Import(loom::BufferImportDeclaration{ .Key = keys.ApRowOf, .ByteSize = apEntries * 4 });
                DeclarePersistentBuffer(graph, keys.ApBlocks, apEntries * 16, cfg);
                DeclarePersistentBuffer(graph, keys.GalSmoothInv, f1 * 4, cfg);

                if (level > 0 || cfg.FineSmoother == FineSmootherKind::Assembled)
                {
                    DeclarePersistentBuffer(graph, keys.GalXF, f1 * 2, cfg);
                    DeclarePersistentBuffer(graph, keys.GalBlocksH, galEntries * 8, cfg);
                    DeclarePersistentBuffer(graph, keys.GalRowScale, f1, cfg);
                }
            }

            DeclarePersistentBuffer(graph, keys.MgX, f1 * 4, cfg);
            DeclarePersistentBuffer(graph, keys.MgB, f1 * 4, cfg);

            // the coarsest level's dense inverse, built once per setup
            if (level + 1 == levelCount)
            {
                const int64_t unknowns = 2 * static_cast<int64_t>(k_GalDirectCells);
                DeclarePersistentBuffer(graph, keys.GalInverse, unknowns * unknowns * static_cast<int64_t>(sizeof(float)), cfg);
            }
        }

        if (levelCount > 0)
        {
            graph.Import(loom::BufferImportDeclaration{ .Key = BicgScalarsKey, .ByteSize = k_BicgScalarCount * static_cast<int64_t>(sizeof(float)) });

            for (const loom::ResourceKey<loom::Buffer> key : { BiRKey, BiR0Key, BiPKey, BiVKey, BiSKey, BiTKey, BiPhKey, BiShKey })
            {
                DeclarePersistentBuffer(graph, key, sizes.CellF4, cfg);
            }
        }

        // --dump-groups: one buffer per debug copy point in V-cycle B at k_DebugCopyLevel (the restrict output is on
        // the level below it)
        const bool debugCopies = cfg.DebugLevelCopies && k_DebugCopyLevel + 1 < levelCount;
        const std::array<std::string_view, 6> k_DebugCopyNames{ "InB", "AfterZeroX", "AfterPreX", "AfterPreR", "AfterResidualR", "AfterRestrictCoarseB" };
        std::vector<loom::ResourceKey<loom::Buffer>> debugKeys;
        out_debug_dumps.clear();

        if (debugCopies)
        {
            for (size_t i = 0; i < k_DebugCopyNames.size(); ++i)
            {
                const bool coarse = (i + 1u == k_DebugCopyNames.size());
                const int32_t level = coarse ? k_DebugCopyLevel + 1 : k_DebugCopyLevel;
                const int64_t bytes = static_cast<int64_t>(cfg.LevelCells[static_cast<size_t>(level)]) * 16;
                const std::string name = std::format("Sphere.Dbg.L{}.{}", k_DebugCopyLevel, k_DebugCopyNames[i]);
                const loom::ResourceKey<loom::Buffer> key = runtimeKey(name);
                DeclarePersistentBuffer(graph, key, bytes, cfg);
                debugKeys.push_back(key);
                out_debug_dumps.push_back(DumpBuffer{ name, key, bytes });
            }
        }

        // Frame-lifetime scratch buffers

        DeclarePerFrameBuffer(graph, ScaleKey, sizes.CellF1);
        DeclarePerFrameBuffer(graph, ThicknessStage1Key, sizes.CellF1);
        DeclarePerFrameBuffer(graph, VolcStage1Key, sizes.CellF1);
        DeclarePerFrameBuffer(graph, TraitStage1Key, sizes.CellF1);
        DeclarePerFrameBuffer(graph, DamageStage1Key, sizes.CellF1);
        DeclarePerFrameBuffer(graph, LipStage1Key, sizes.CellF1);
        DeclarePerFrameBuffer(graph, BasinFillStage1Key, sizes.CellF1);
        DeclarePerFrameBuffer(graph, ThicknessScratchKey, sizes.CellF1);
        DeclarePerFrameBuffer(graph, VolcScratchKey, sizes.CellF1);
        DeclarePerFrameBuffer(graph, TraitScratchKey, sizes.CellF1);
        DeclarePerFrameBuffer(graph, DamageScratchKey, sizes.CellF1);
        DeclarePerFrameBuffer(graph, LipScratchKey, sizes.CellF1);
        DeclarePerFrameBuffer(graph, BasinFillScratchKey, sizes.CellF1);
        const loom::PingPong<loom::Buffer> smoothRing = DeclarePerFramePingPong(graph, SmoothKey, sizes.CellF2);
        DeclarePerFrameBuffer(graph, AdvectRangeKey, sizes.CellF2);
        DeclarePerFrameBuffer(graph, OceanStateScratchKey, sizes.CellF2);
        DeclarePerFrameBuffer(graph, AdvectGradKey, sizes.CellF4);
        DeclarePerFrameBuffer(graph, EdgeFluxKey, sizes.EdgeF1);
        DeclarePerFrameBuffer(graph, PartialNormKey, sizes.Partial);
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

        DeclarePerFrameBuffer(graph, ArcAKey, sizes.CellF1);
        DeclarePerFrameBuffer(graph, ArcPartialKey, sizes.Partial * 4);
        // FlexureInit writes member 0 and FlexureCommit reads it, so member 0 is always used
        std::optional<loom::PingPong<loom::Buffer>> flexRing;
        loom::ResourceKey<loom::Buffer> flexInitial = FlexStateKey;

        if (cfg.FlexureSweeps > 0)
        {
            flexRing.emplace(DeclarePerFramePingPong(graph, FlexStateKey, sizes.CellF2));
            flexInitial = flexRing->Initial();
        }
        else
        {
            DeclarePerFrameBuffer(graph, FlexStateKey, sizes.CellF2);
        }

        
        DeclarePersistentBuffer(graph, ArcBKey, sizes.CellF1, cfg);
        DeclarePersistentBuffer(graph, HotspotDepositKey, sizes.CellF2, cfg);

        if (cfg.MarkerTileCount > 0)
        {
            const int64_t poolBytes = static_cast<int64_t>(cfg.MarkerPoolTiles)
                * static_cast<int64_t>(k_MarkerTileCapacity)
                * static_cast<int64_t>(k_MarkerRecordBytes);
            const int64_t tileU32Bytes = static_cast<int64_t>(cfg.MarkerTileCount) * static_cast<int64_t>(sizeof(uint32_t));
            const int64_t migrateRecBytes = static_cast<int64_t>(cfg.MarkerMigrateCap) * static_cast<int64_t>(k_MarkerRecordBytes);
            const int64_t migrateCellBytes = static_cast<int64_t>(cfg.MarkerMigrateCap) * static_cast<int64_t>(sizeof(uint32_t));

            DeclarePersistentBuffer(graph, MarkerPoolKey, poolBytes, cfg);
            DeclarePersistentBuffer(graph, MarkerPageTableKey, tileU32Bytes, cfg);
            DeclarePersistentBuffer(graph, MarkerTileCountKey, tileU32Bytes, cfg);

            DeclarePerFrameBuffer(graph, MarkerMigrateBufKey, migrateRecBytes);
            DeclarePerFrameBuffer(graph, MarkerMigrateCellKey, migrateCellBytes);
            DeclarePerFrameBuffer(graph, MarkerTileNeedKey, tileU32Bytes);
            DeclarePerFrameBuffer(graph, MarkerTraitRawKey, sizes.CellF1);
        }

        DeclarePerFrameBuffer(graph, FlexBaseKey, sizes.CellF1);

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

        const auto makeKey = [&](std::string_view name) -> loom::PassKey
        {
            return loom::PassKey::FromName(graph, name);
        };

        constexpr loom::RunPolicy k_Trigger = loom::RunPolicy::OnTrigger;
        constexpr loom::QueueAffinity k_Queue = loom::QueueAffinity::Graphics;

        const auto buildSequence = [&](loom::SequenceBuilder& seq)
        {
            // Every pass binds by name under "Sphere." (the multigrid passes use their level's prefix, then restore it).
            // Explicit binds remain only for history reads, ping-pong slots, aliases, and other levels' buffers.
            namespace sc = shaders::ContinuumSphere;
            seq.SetBindPrefix("Sphere.");

            // -----------------------------------------------------------------
            // Group 1: PrepGroup
            // -----------------------------------------------------------------
            {
                loom::PassGroupScope scope = seq.OpenGroup(PrepGroup);

                const auto mantleDrive = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "MantleDriveCS");
                    pass.BindByName(sc::MantleDriveCS::Bindings);
                    pass.BindFrameStart("ThicknessIn", ThicknessKey);
                    pass.Params(MantleDrivePushKey);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                const auto prepCells = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "PrepCellsCS");
                    pass.BindByName(sc::PrepCellsCS::Bindings);
                    pass.BindFrameStart("ThicknessIn", ThicknessKey);
                    pass.BindFrameStart("TraitIn", TraitKey);
                    pass.BindFrameStart("DamageIn", DamageKey);
                    pass.BindFrameStart("EdotIn", EdotKey);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                const auto prepForce = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "PrepForceCS");
                    pass.BindByName(sc::PrepForceCS::Bindings);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                const auto cellLand = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "CellLandCS");
                    pass.BindByName(sc::CellLandCS::Bindings);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                const auto rhsNorm = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "RhsNormCS");
                    pass.BindByName(sc::RhsNormCS::Bindings);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                const auto rhsFinish = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "ReduceNormFinishCS");
                    pass.BindByName(sc::ReduceNormFinishCS::Bindings);
                    pass.StaticParams(ReduceFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount) });
                    pass.DispatchThreads(k_ReduceThreads, 1, 1);
                };

                seq.AddDispatch(makeKey("Sphere.MantleDrive"), k_Trigger, k_Queue, mantleDrive);
                seq.AddDispatch(makeKey("Sphere.PrepCells"), k_Trigger, k_Queue, prepCells);
                seq.AddDispatch(makeKey("Sphere.PrepCellLand"), k_Trigger, k_Queue, cellLand);
                seq.AddDispatch(makeKey("Sphere.PrepForce"), k_Trigger, k_Queue, prepForce);
                seq.AddDispatch(makeKey("Sphere.RhsNorm"), k_Trigger, k_Queue, rhsNorm);
                seq.AddDispatch(makeKey("Sphere.RhsNormFinish"), k_Trigger, k_Queue, rhsFinish);
            }

            // -----------------------------------------------------------------
            // Group 2: PtBatchGroup (32 PT iters + residual norm)
            // -----------------------------------------------------------------
            {
                loom::PassGroupScope scope = seq.OpenGroup(PtBatchGroup);

                const auto ptGrad = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "PtCellGradCS");
                    pass.BindByName(sc::PtCellGradCS::Bindings);
                    pass.Bind("VelIn", VelKey);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                const auto ptTraction = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "PtEdgeTractionCS");
                    pass.BindByName(sc::PtEdgeTractionCS::Bindings);
                    pass.Bind("VelIn", VelKey);
                    pass.DispatchThreads(cfg.EdgeCount, 1, 1);
                };

                const auto ptUpdate = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "PtUpdateCS");
                    pass.BindByName(sc::PtUpdateCS::Bindings);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                // One pseudo-transient iteration is three passes: gradient, tractions, update
                const auto ptIteration = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
                {
                    switch (iteration.Index % 3u)
                    {
                    case 0u:
                        ptGrad(pass);
                        break;
                    case 1u:
                        ptTraction(pass);
                        break;
                    default:
                        ptUpdate(pass);
                        break;
                    }
                };

                seq.AddIterated(makeKey("Sphere.PtIter"), static_cast<uint32_t>(k_PtBatchSize) * 3u, k_Trigger, k_Queue, ptIteration);

                // Final stress/grad refresh + residual norm
                seq.AddDispatch(makeKey("Sphere.PtGradFinal"), k_Trigger, k_Queue, ptGrad);
                seq.AddDispatch(makeKey("Sphere.PtTractionFinal"), k_Trigger, k_Queue, ptTraction);

                const auto ptResid = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "PtResidualNormCS");
                    pass.BindByName(sc::PtResidualNormCS::Bindings);
                    pass.Bind("VelIn", VelKey);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                const auto ptResidFinish = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "ReduceNormFinishCS");
                    pass.BindByName(sc::ReduceNormFinishCS::Bindings);
                    pass.StaticParams(ReduceFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount) });
                    pass.DispatchThreads(k_ReduceThreads, 1, 1);
                };

                seq.AddDispatch(makeKey("Sphere.PtResidNorm"), k_Trigger, k_Queue, ptResid);
                seq.AddDispatch(makeKey("Sphere.PtResidFinish"), k_Trigger, k_Queue, ptResidFinish);
            }

            // -----------------------------------------------------------------
            // Groups 2b: multigrid-preconditioned BiCGStab (MgSetup, BicgInit, BicgIter, SolveFinal)
            // Each multigrid pass binds by name under its level's prefix; explicit binds are for the slots that read
            // another level or a BiCGStab vector.
            // -----------------------------------------------------------------
            if (levelCount > 0)
            {
                const auto levelKeys = [&](int32_t level) -> const MgLevelKeys&
                {
                    return out_level_keys[static_cast<size_t>(level)];
                };

                const auto cellsOf = [&](int32_t level)
                {
                    return cfg.LevelCells[static_cast<size_t>(level)];
                };

                const auto edgesOf = [&](int32_t level)
                {
                    return cfg.LevelEdges[static_cast<size_t>(level)];
                };

                const auto setLevel = [&](int32_t level)
                {
                    seq.SetBindPrefix(levelKeys(level).Prefix);
                };

                // Binds the shader's "<side><root>In" slots (side "Fine" or "Coarse") to "<level prefix><root>" of
                // `level`. BindByName finds no key for these names, so a pass that skips this fails with LM103.
                const auto bindOtherLevel = [&](loom::DispatchBuilder& pass, std::span<const std::string_view> names,
                                                std::string_view side, const MgLevelKeys& level)
                {
                    for (const std::string_view name : names)
                    {
                        if (!name.starts_with(side) || !name.ends_with("In"))
                        {
                            continue;
                        }

                        const std::string_view rootName = name.substr(side.size(), name.size() - side.size() - 2u);
                        pass.Bind(name, runtimeKey(level.Prefix + std::string(rootName)));
                    }
                };

                const auto addByName = [&](const std::string& name, std::string_view entry,
                                           std::span<const std::string_view> bindings, int32_t threads)
                {
                    const auto build = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", entry);
                        pass.BindByName(bindings);
                        pass.DispatchThreads(threads, 1, 1);
                    };

                    seq.AddDispatch(makeKey(name), k_Trigger, k_Queue, build);
                };

                // Gradient and edge tractions of a level 0 vector (the BiCGStab products and the final velocity)
                const auto addTractionsOf = [&](const std::string& name, loom::ResourceKey<loom::Buffer> vec)
                {
                    const auto grad = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "PtCellGradCS");
                        pass.BindByName(sc::PtCellGradCS::Bindings);
                        pass.Bind("VelIn", vec);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    const auto traction = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "PtEdgeTractionCS");
                        pass.BindByName(sc::PtEdgeTractionCS::Bindings);
                        pass.Bind("VelIn", vec);
                        pass.DispatchThreads(cfg.EdgeCount, 1, 1);
                    };

                    seq.AddDispatch(makeKey(name + "Grad"), k_Trigger, k_Queue, grad);
                    seq.AddDispatch(makeKey(name + "Traction"), k_Trigger, k_Queue, traction);
                };

                // Block Jacobi sweeps on one level. Level 0 is matrix-free: gradient, tractions, update. Coarse levels
                // are Galerkin: residual, update.
                const auto addSweeps = [&](const std::string& name, int32_t level, uint32_t sweeps)
                {
                    const int32_t cells = cellsOf(level);
                    const int32_t edges = edgesOf(level);
                    const auto fineSweep = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
                    {
                        switch (iteration.Index % 3u)
                        {
                        case 0u:
                            pass.Shader("ContinuumSphere", "PtCellGradCS");
                            pass.BindByName(sc::PtCellGradCS::Bindings);
                            pass.DispatchThreads(cells, 1, 1);
                            break;
                        case 1u:
                            pass.Shader("ContinuumSphere", "PtEdgeTractionCS");
                            pass.BindByName(sc::PtEdgeTractionCS::Bindings);
                            pass.DispatchThreads(edges, 1, 1);
                            break;
                        default:
                            pass.Shader("ContinuumSphere", "GalJacobiFineCS");
                            pass.BindByName(sc::GalJacobiFineCS::Bindings);
                            pass.StaticParams(GalJacobiFineParams{ .omega = k_GalJacobiOmega });
                            pass.DispatchThreads(cells, 1, 1);
                            break;
                        }
                    };

                    const auto coarseSweep = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
                    {
                        switch (iteration.Index % 2u)
                        {
                        case 0u:
                            pass.Shader("ContinuumSphere", "GalToFrameCS");
                            pass.BindByName(sc::GalToFrameCS::Bindings);
                            pass.DispatchThreads(cells, 1, 1);
                            break;
                        default:
                            pass.Shader("ContinuumSphere", "GalSweepCS");
                            pass.BindByName(sc::GalSweepCS::Bindings);
                            pass.StaticParams(GalSweepParams{ .omega = k_GalJacobiOmega });
                            pass.DispatchThreads(cells * k_GalRowLanes, 1, 1);
                            break;
                        }
                    };

                    if (level == 0 && cfg.FineSmoother == FineSmootherKind::MatrixFree)
                    {
                        seq.AddIterated(makeKey(name), sweeps * 3u, k_Trigger, k_Queue, fineSweep);
                    }
                    else
                    {
                        seq.AddIterated(makeKey(name), sweeps * 2u, k_Trigger, k_Queue, coarseSweep);
                    }
                };

                const auto addCopy = [&](const std::string& name, loom::ResourceKey<loom::Buffer> src,
                                         loom::ResourceKey<loom::Buffer> dst)
                {
                    const auto build = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "VecCopyCS");
                        pass.BindByName(sc::VecCopyCS::Bindings);
                        pass.Bind("VecSrcIn", src);
                        pass.Bind("VecDstOut", dst, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    seq.AddDispatch(makeKey(name), k_Trigger, k_Queue, build);
                };

                const auto addZero = [&](const std::string& name, loom::ResourceKey<loom::Buffer> vec)
                {
                    const auto build = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "MgZeroCS");
                        pass.BindByName(sc::MgZeroCS::Bindings);
                        pass.Bind("MgX", vec);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    seq.AddDispatch(makeKey(name), k_Trigger, k_Queue, build);
                };

                const auto addApply = [&](const std::string& name, loom::ResourceKey<loom::Buffer> x,
                                          loom::ResourceKey<loom::Buffer> y)
                {
                    addTractionsOf(name, x);
                    const auto build = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "ApplyOpCS");
                        pass.BindByName(sc::ApplyOpCS::Bindings);
                        pass.Bind("OpXIn", x);
                        pass.Bind("OpOut", y, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    seq.AddDispatch(makeKey(name + "Apply"), k_Trigger, k_Queue, build);
                };

                const auto addDot = [&](const std::string& name, loom::ResourceKey<loom::Buffer> a,
                                        loom::ResourceKey<loom::Buffer> b, uint32_t slot)
                {
                    const auto partial = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "DotPartialCS");
                        pass.BindByName(sc::DotPartialCS::Bindings);
                        pass.Bind("DotAIn", a);
                        pass.Bind("DotBIn", b);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    const auto finish = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "DotFinishCS");
                        pass.BindByName(sc::DotFinishCS::Bindings);
                        pass.StaticParams(DotFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount), .slot = slot });
                        pass.DispatchThreads(k_ReduceThreads, 1, 1);
                    };

                    seq.AddDispatch(makeKey(name + "Partial"), k_Trigger, k_Queue, partial);
                    seq.AddDispatch(makeKey(name + "Finish"), k_Trigger, k_Queue, finish);
                };

                const auto addScalars = [&](const std::string& name, uint32_t mode)
                {
                    const auto build = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "BicgScalarsCS");
                        pass.BindByName(sc::BicgScalarsCS::Bindings);
                        pass.StaticParams(BicgScalarsParams{ .mode = mode });
                        pass.DispatchThreads(1, 1, 1);
                    };

                    seq.AddDispatch(makeKey(name), k_Trigger, k_Queue, build);
                };

                // z = M^-1 b: one V-cycle, b in level 0's MgB, z in level 0's MgX
                // --dump-groups: copy one vector of the current level (the bind prefix) into a debug buffer
                const auto addDebugCopy = [&](const std::string& name, loom::ResourceKey<loom::Buffer> src,
                                              size_t slot, int32_t cells)
                {
                    const loom::ResourceKey<loom::Buffer> dst = debugKeys[slot];
                    const auto build = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "VecCopyCS");
                        pass.BindByName(sc::VecCopyCS::Bindings);
                        pass.Bind("VecSrcIn", src);
                        pass.Bind("VecDstOut", dst, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cells, 1, 1);
                    };

                    seq.AddDispatch(makeKey(name), k_Trigger, k_Queue, build);
                };

                const auto addVCycle = [&](const std::string& tag)
                {
                    for (int32_t level = 0; level + 1 < levelCount; ++level)
                    {
                        const std::string at = std::format("Sphere.{}L{}", tag, level);
                        const MgLevelKeys& fine = levelKeys(level);
                        const bool copies = debugCopies && tag == "VcB" && level == k_DebugCopyLevel;
                        setLevel(level);

                        if (copies)
                        {
                            addDebugCopy(at + "DbgInB", fine.MgB, 0u, cellsOf(level));
                        }

                        addByName(at + "Zero", "MgZeroCS", sc::MgZeroCS::Bindings, cellsOf(level));

                        if (copies)
                        {
                            addDebugCopy(at + "DbgAfterZeroX", fine.MgX, 1u, cellsOf(level));
                        }

                        addSweeps(at + "Pre", level, k_MgPreSweeps);

                        if (copies)
                        {
                            addDebugCopy(at + "DbgAfterPreX", fine.MgX, 2u, cellsOf(level));
                            addDebugCopy(at + "DbgAfterPreR", fine.MgR, 3u, cellsOf(level));
                        }

                        if (level == 0 && cfg.FineSmoother == FineSmootherKind::MatrixFree)
                        {
                            addByName(at + "ResGrad", "PtCellGradCS", sc::PtCellGradCS::Bindings, cellsOf(level));
                            addByName(at + "ResTraction", "PtEdgeTractionCS", sc::PtEdgeTractionCS::Bindings, edgesOf(level));
                            addByName(at + "Residual", "MgResidualCS", sc::MgResidualCS::Bindings, cellsOf(level));
                        }
                        else
                        {
                            addByName(at + "ToFrame", "GalToFrameCS", sc::GalToFrameCS::Bindings, cellsOf(level));
                            addByName(at + "Residual", "GalResidualCS", sc::GalResidualCS::Bindings, cellsOf(level) * k_GalRowLanes);
                        }

                        if (copies)
                        {
                            addDebugCopy(at + "DbgAfterResidualR", fine.MgR, 4u, cellsOf(level));
                        }

                        setLevel(level + 1);
                        const int32_t coarseCells = cellsOf(level + 1);
                        const auto restrictPass = [&](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ContinuumSphere", "MgRestrictCS");
                            pass.BindByName(sc::MgRestrictCS::Bindings);
                            bindOtherLevel(pass, sc::MgRestrictCS::Bindings, "Fine", fine);
                            pass.DispatchThreads(coarseCells, 1, 1);
                        };

                        seq.AddDispatch(makeKey(at + "Restrict"), k_Trigger, k_Queue, restrictPass);

                        if (copies)
                        {
                            addDebugCopy(at + "DbgAfterRestrictCoarseB", levelKeys(level + 1).MgB, 5u, coarseCells);
                        }
                    }

                    const int32_t coarsest = levelCount - 1;
                    const std::string atCoarsest = std::format("Sphere.{}L{}", tag, coarsest);
                    setLevel(coarsest);
                    addByName(atCoarsest + "Direct", "GalDirectCS", sc::GalDirectCS::Bindings, k_GalDirectThreads);

                    for (int32_t level = levelCount - 2; level >= 0; --level)
                    {
                        const std::string at = std::format("Sphere.{}L{}", tag, level);
                        const MgLevelKeys& coarse = levelKeys(level + 1);
                        setLevel(level);
                        const int32_t cells = cellsOf(level);
                        const auto prolongPass = [&](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ContinuumSphere", "MgProlongAddCS");
                            pass.BindByName(sc::MgProlongAddCS::Bindings);
                            bindOtherLevel(pass, sc::MgProlongAddCS::Bindings, "Coarse", coarse);
                            pass.DispatchThreads(cells, 1, 1);
                        };

                        seq.AddDispatch(makeKey(at + "Prolong"), k_Trigger, k_Queue, prolongPass);
                        addSweeps(at + "Post", level, k_MgPostSweeps);
                    }

                    setLevel(0);
                };

                // MgSetup: coarse land masks, prolongation weight sums, the probed level 0 blocks, then R A P per level
                {
                    loom::PassGroupScope scope = seq.OpenGroup(MgSetupGroup);
                    setLevel(0);

                    for (int32_t level = 1; level < levelCount; ++level)
                    {
                        const MgLevelKeys& fine = levelKeys(level - 1);
                        setLevel(level);
                        const int32_t cells = cellsOf(level);
                        const auto coarsen = [&](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ContinuumSphere", "MgCoarsenCS");
                            pass.BindByName(sc::MgCoarsenCS::Bindings);
                            bindOtherLevel(pass, sc::MgCoarsenCS::Bindings, "Fine", fine);
                            pass.DispatchThreads(cells, 1, 1);
                        };

                        seq.AddDispatch(makeKey(std::format("Sphere.MgSetupCoarsenL{}", level)), k_Trigger, k_Queue, coarsen);

                        const MgLevelKeys& coarse = levelKeys(level);
                        setLevel(level - 1);
                        const int32_t fineCells = cellsOf(level - 1);
                        const auto norm = [&](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ContinuumSphere", "MgProlongNormCS");
                            pass.BindByName(sc::MgProlongNormCS::Bindings);
                            bindOtherLevel(pass, sc::MgProlongNormCS::Bindings, "Coarse", coarse);
                            pass.DispatchThreads(fineCells, 1, 1);
                        };

                        seq.AddDispatch(makeKey(std::format("Sphere.MgSetupNormL{}", level - 1)), k_Trigger, k_Queue, norm);
                    }

                    // Probe the level 0 operator: per colour and frame axis, set the probe vector, apply the operator,
                    // scatter the result into the blocks of the rows it reaches
                    setLevel(0);
                    const int32_t cells0 = cellsOf(0);
                    const int32_t edges0 = edgesOf(0);
                    const auto probe = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
                    {
                        const uint32_t probeIndex = iteration.Index / 5u;
                        const uint32_t colour = probeIndex / 2u;
                        const uint32_t comp = probeIndex % 2u;

                        switch (iteration.Index % 5u)
                        {
                        case 0u:
                            pass.Shader("ContinuumSphere", "GalProbeSetCS");
                            pass.BindByName(sc::GalProbeSetCS::Bindings);
                            pass.StaticParams(GalProbeSetParams{ .colour = colour, .comp = comp });
                            pass.DispatchThreads(cells0, 1, 1);
                            break;
                        case 1u:
                            pass.Shader("ContinuumSphere", "PtCellGradCS");
                            pass.BindByName(sc::PtCellGradCS::Bindings);
                            pass.Bind("VelIn", GalProbeXKey);
                            pass.DispatchThreads(cells0, 1, 1);
                            break;
                        case 2u:
                            pass.Shader("ContinuumSphere", "PtEdgeTractionCS");
                            pass.BindByName(sc::PtEdgeTractionCS::Bindings);
                            pass.Bind("VelIn", GalProbeXKey);
                            pass.DispatchThreads(edges0, 1, 1);
                            break;
                        case 3u:
                            pass.Shader("ContinuumSphere", "ApplyOpCS");
                            pass.BindByName(sc::ApplyOpCS::Bindings);
                            pass.Bind("OpXIn", GalProbeXKey);
                            pass.Bind("OpOut", GalProbeYKey, loom::AccessModifier::WriteOnly);
                            pass.DispatchThreads(cells0, 1, 1);
                            break;
                        default:
                            pass.Shader("ContinuumSphere", "GalProbeScatterCS");
                            pass.BindByName(sc::GalProbeScatterCS::Bindings);
                            pass.StaticParams(GalProbeScatterParams{ .colour = colour, .comp = comp });
                            pass.DispatchThreads(cells0, 1, 1);
                            break;
                        }
                    };

                    const auto assemble = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "GalAssembleL0CS");
                        pass.BindByName(sc::GalAssembleL0CS::Bindings);
                        pass.DispatchThreads(cells0, 1, 1);
                    };

                    if (cfg.GalAssemble == GalAssembleKind::Probe)
                    {
                        seq.AddIterated(makeKey("Sphere.MgSetupProbe"), cfg.ProbeColours * 2u * 5u, k_Trigger, k_Queue, probe);
                    }
                    else
                    {
                        seq.AddDispatch(makeKey("Sphere.MgSetupAssembleL0"), k_Trigger, k_Queue, assemble);
                    }

                    for (int32_t level = 1; level < levelCount; ++level)
                    {
                        const MgLevelKeys& fine = levelKeys(level - 1);
                        const MgLevelKeys& coarse = levelKeys(level);

                        // the frame and weight factors of the fine level, one thread per fine cell
                        setLevel(level - 1);
                        const int32_t fineCells = cellsOf(level - 1);
                        const auto frameWeights = [&](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ContinuumSphere", "GalFrameWeightsCS");
                            pass.BindByName(sc::GalFrameWeightsCS::Bindings);
                            bindOtherLevel(pass, sc::GalFrameWeightsCS::Bindings, "Fine", fine);
                            bindOtherLevel(pass, sc::GalFrameWeightsCS::Bindings, "Coarse", coarse);
                            pass.DispatchThreads(fineCells, 1, 1);
                        };

                        seq.AddDispatch(makeKey(std::format("Sphere.MgSetupFrameWL{}", level - 1)), k_Trigger, k_Queue, frameWeights);

                        // A P on the fine level, one thread per block
                        const int32_t apEntries = cfg.LevelApEntries[static_cast<size_t>(level - 1)];
                        const auto ap = [&](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ContinuumSphere", "GalApCS");
                            pass.BindByName(sc::GalApCS::Bindings);
                            pass.DispatchThreads(apEntries, 1, 1);
                        };

                        seq.AddDispatch(makeKey(std::format("Sphere.MgSetupApL{}", level - 1)), k_Trigger, k_Queue, ap);

                        // R (A P), one thread per block of the coarse operator
                        setLevel(level);
                        const int32_t entries = cfg.LevelGalEntries[static_cast<size_t>(level)];
                        const auto rap = [&](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ContinuumSphere", "GalRapCS");
                            pass.BindByName(sc::GalRapCS::Bindings);
                            bindOtherLevel(pass, sc::GalRapCS::Bindings, "Fine", fine);
                            pass.DispatchThreads(entries, 1, 1);
                        };

                        seq.AddDispatch(makeKey(std::format("Sphere.MgSetupRapL{}", level)), k_Trigger, k_Queue, rap);
                    }

                    // the l1 smoother block of every level that smooths (all but the coarsest)
                    for (int32_t level = 0; level + 1 < levelCount; ++level)
                    {
                        setLevel(level);
                        const int32_t smoothCells = cellsOf(level);
                        const auto smoothInv = [&](loom::DispatchBuilder& pass)
                        {
                            pass.Shader("ContinuumSphere", "GalSmoothInvCS");
                            pass.BindByName(sc::GalSmoothInvCS::Bindings);
                            pass.DispatchThreads(smoothCells, 1, 1);
                        };

                        seq.AddDispatch(makeKey(std::format("Sphere.MgSetupSmoothL{}", level)), k_Trigger, k_Queue, smoothInv);

                        // the 16-bit copy that GalResidualCS streams, on every level that uses it
                        if (level > 0 || cfg.FineSmoother == FineSmootherKind::Assembled)
                        {
                            const auto packHalf = [&](loom::DispatchBuilder& pass)
                            {
                                pass.Shader("ContinuumSphere", "GalPackHalfCS");
                                pass.BindByName(sc::GalPackHalfCS::Bindings);
                                pass.DispatchThreads(smoothCells, 1, 1);
                            };

                            seq.AddDispatch(makeKey(std::format("Sphere.MgSetupPackL{}", level)), k_Trigger, k_Queue, packHalf);
                        }
                    }

                    // the coarsest matrix, inverted once; each V-cycle applies it (GalDirectCS)
                    setLevel(levelCount - 1);
                    const auto invert = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "GalInvertCS");
                        pass.BindByName(sc::GalInvertCS::Bindings);
                        pass.DispatchThreads(k_GalDirectThreads, 1, 1);
                    };

                    seq.AddDispatch(makeKey("Sphere.MgSetupInvert"), k_Trigger, k_Queue, invert);

                    setLevel(0);
                }

                // BicgInit: r = f - A x (x = the last step's velocity), r0 = r, p = v = 0, the scalars, (f, f), (r, r)
                {
                    loom::PassGroupScope scope = seq.OpenGroup(BicgInitGroup);
                    setLevel(0);
                    addTractionsOf("Sphere.BicgInitVel", VelKey);
                    const auto residual = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "MgResidualCS");
                        pass.BindByName(sc::MgResidualCS::Bindings);
                        pass.Bind("MgBIn", CellForceKey);
                        pass.Bind("MgXIn", VelKey);
                        pass.Bind("MgROut", BiRKey, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    seq.AddDispatch(makeKey("Sphere.BicgInitResidual"), k_Trigger, k_Queue, residual);
                    addCopy("Sphere.BicgInitR0", BiRKey, BiR0Key);
                    addZero("Sphere.BicgInitZeroP", BiPKey);
                    addZero("Sphere.BicgInitZeroV", BiVKey);
                    addScalars("Sphere.BicgInitScalars", 0u);
                    addDot("Sphere.BicgInitDotFF", CellForceKey, CellForceKey, k_SlotFF);
                    addDot("Sphere.BicgInitDotRR", BiRKey, BiRKey, k_SlotRR);
                }

                // BicgIter: one preconditioned BiCGStab iteration (van der Vorst 1992)
                {
                    loom::PassGroupScope scope = seq.OpenGroup(BicgIterGroup);
                    setLevel(0);
                    const MgLevelKeys& top = levelKeys(0);
                    addDot("Sphere.BicgDotR0R", BiR0Key, BiRKey, k_SlotRhoNew);
                    addScalars("Sphere.BicgBeta", 1u);
                    addByName("Sphere.BicgUpdateP", "BicgUpdatePCS", sc::BicgUpdatePCS::Bindings, cfg.CellCount);
                    addCopy("Sphere.BicgCopyPToB", BiPKey, top.MgB);
                    addVCycle("VcA");
                    addCopy("Sphere.BicgCopyXToPh", top.MgX, BiPhKey);
                    addApply("Sphere.BicgApplyPh", BiPhKey, BiVKey);
                    addDot("Sphere.BicgDotR0V", BiR0Key, BiVKey, k_SlotR0V);
                    addScalars("Sphere.BicgAlpha", 2u);
                    addByName("Sphere.BicgUpdateS", "BicgUpdateSCS", sc::BicgUpdateSCS::Bindings, cfg.CellCount);
                    addCopy("Sphere.BicgCopySToB", BiSKey, top.MgB);
                    addVCycle("VcB");
                    addCopy("Sphere.BicgCopyXToSh", top.MgX, BiShKey);
                    addApply("Sphere.BicgApplySh", BiShKey, BiTKey);
                    addDot("Sphere.BicgDotTS", BiTKey, BiSKey, k_SlotTS);
                    addDot("Sphere.BicgDotTT", BiTKey, BiTKey, k_SlotTT);
                    addScalars("Sphere.BicgOmega", 3u);
                    addByName("Sphere.BicgUpdateXR", "BicgUpdateXRCS", sc::BicgUpdateXRCS::Bindings, cfg.CellCount);
                    addDot("Sphere.BicgDotRR", BiRKey, BiRKey, k_SlotRR);
                }

                // SolveFinal: the gradient of the solved velocity, which PostSolveStrainCS reads
                {
                    loom::PassGroupScope scope = seq.OpenGroup(SolveFinalGroup);
                    setLevel(0);
                    const auto grad = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "PtCellGradCS");
                        pass.BindByName(sc::PtCellGradCS::Bindings);
                        pass.Bind("VelIn", VelKey);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    seq.AddDispatch(makeKey("Sphere.SolveFinalGrad"), k_Trigger, k_Queue, grad);
                }

                seq.SetBindPrefix("Sphere.");
            }

            // -----------------------------------------------------------------
            // Group 3: VelAndEdotGroup
            // -----------------------------------------------------------------
            {
                loom::PassGroupScope scope = seq.OpenGroup(VelAndEdotGroup);

                const auto postStrain = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "PostSolveStrainCS");
                    pass.BindByName(sc::PostSolveStrainCS::Bindings);
                    pass.Bind("SmoothOut", smoothRing.Initial(), loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };
                seq.AddDispatch(makeKey("Sphere.PostSolveStrain"), k_Trigger, k_Queue, postStrain);

                const auto smoothPass = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
                {
                    pass.Shader("ContinuumSphere", "SmoothEdotCS");
                    pass.BindByName(sc::SmoothEdotCS::Bindings);
                    pass.Bind("SmoothIn", smoothRing.Read(iteration));
                    pass.Bind("SmoothOut", smoothRing.Write(iteration), loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };
                seq.AddIterated(makeKey("Sphere.SmoothEdot"), static_cast<uint32_t>(cfg.SmoothSweeps), k_Trigger, k_Queue, smoothPass);

                const auto updateEdot = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "UpdateEdotCS");
                    pass.BindByName(sc::UpdateEdotCS::Bindings);
                    pass.BindFrameStart("ThicknessIn", ThicknessKey);
                    pass.Bind("SmoothIn", smoothRing.Last());
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };
                seq.AddDispatch(makeKey("Sphere.UpdateEdot"), k_Trigger, k_Queue, updateEdot);
            }

            // -----------------------------------------------------------------
            // Group 4: TransportGroup (SSP-RK2 advection + Channel flow + Plumes)
            // -----------------------------------------------------------------
            {
                loom::PassGroupScope scope = seq.OpenGroup(TransportGroup);

                const auto bindBaseOrBuf = [](loom::DispatchBuilder& pass,
                                              std::string_view slot,
                                              loom::ResourceKey<loom::Buffer> buf)
                {
                    if (buf == ThicknessKey || buf == VolcKey || buf == TraitKey || buf == LipKey || buf == BasinFillKey)
                    {
                        pass.BindFrameStart(slot, buf);
                    }
                    else
                    {
                        pass.Bind(slot, buf);
                    }
                };

                const auto addAdvectStage = [&](std::string_view tag,
                                                loom::ResourceKey<loom::Buffer> tIn,
                                                loom::ResourceKey<loom::Buffer> vIn,
                                                loom::ResourceKey<loom::Buffer> trIn,
                                                loom::ResourceKey<loom::Buffer> dmgIn,
                                                loom::ResourceKey<loom::Buffer> lipIn,
                                                loom::ResourceKey<loom::Buffer> fillIn,
                                                loom::ResourceKey<loom::Buffer> tOut,
                                                loom::ResourceKey<loom::Buffer> vOut,
                                                loom::ResourceKey<loom::Buffer> trOut,
                                                loom::ResourceKey<loom::Buffer> dmgOut,
                                                loom::ResourceKey<loom::Buffer> lipOut,
                                                loom::ResourceKey<loom::Buffer> fillOut,
                                                uint32_t isStage2)
                {
                    const auto gradPass = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "AdvectGradCS");
                        pass.BindByName(sc::AdvectGradCS::Bindings);
                        bindBaseOrBuf(pass, "ThicknessIn", tIn);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    const auto fluxPass = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "AdvectEdgeFluxCS");
                        pass.BindByName(sc::AdvectEdgeFluxCS::Bindings);
                        pass.Bind("VelIn", VelKey);
                        bindBaseOrBuf(pass, "ThicknessIn", tIn);
                        pass.DispatchThreads(cfg.EdgeCount, 1, 1);
                    };

                    const auto posPass = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "AdvectPositivityCS");
                        pass.BindByName(sc::AdvectPositivityCS::Bindings);
                        bindBaseOrBuf(pass, "ThicknessIn", tIn);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    const auto applyPass = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "AdvectApplyCS");
                        pass.BindByName(sc::AdvectApplyCS::Bindings);
                        bindBaseOrBuf(pass, "ThicknessIn", tIn);
                        bindBaseOrBuf(pass, "VolcIn", vIn);
                        bindBaseOrBuf(pass, "TraitIn", trIn);
                        pass.Bind("DamageIn", dmgIn);
                        bindBaseOrBuf(pass, "LipIn", lipIn);
                        bindBaseOrBuf(pass, "BasinFillIn", fillIn);
                        pass.BindFrameStart("ThicknessBaseIn", ThicknessKey);
                        pass.BindFrameStart("VolcBaseIn", VolcKey);
                        pass.BindFrameStart("TraitBaseIn", TraitKey);
                        pass.BindFrameStart("LipBaseIn", LipKey);
                        pass.BindFrameStart("BasinFillBaseIn", BasinFillKey);
                        pass.Bind("ThicknessOut", tOut, loom::AccessModifier::WriteOnly);
                        pass.Bind("VolcOut", vOut, loom::AccessModifier::WriteOnly);
                        pass.Bind("TraitOut", trOut, loom::AccessModifier::WriteOnly);
                        pass.Bind("DamageOut", dmgOut, loom::AccessModifier::WriteOnly);
                        pass.Bind("LipOut", lipOut, loom::AccessModifier::WriteOnly);
                        pass.Bind("BasinFillOut", fillOut, loom::AccessModifier::WriteOnly);
                        pass.StaticParams(AdvectApplyPushParams{ .isStage2 = isStage2 });
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };

                    seq.AddDispatch(makeKey(std::format("Sphere.AdvectGrad_{}", tag)), k_Trigger, k_Queue, gradPass);
                    seq.AddDispatch(makeKey(std::format("Sphere.AdvectFlux_{}", tag)), k_Trigger, k_Queue, fluxPass);
                    seq.AddDispatch(makeKey(std::format("Sphere.AdvectPos_{}", tag)), k_Trigger, k_Queue, posPass);
                    seq.AddDispatch(makeKey(std::format("Sphere.AdvectApply_{}", tag)), k_Trigger, k_Queue, applyPass);
                };

                // SSP-RK2 Stage 1: Base -> Stage1
                addAdvectStage("S1",
                               ThicknessKey, VolcKey, TraitKey, DamageKey, LipKey, BasinFillKey,
                               ThicknessStage1Key, VolcStage1Key, TraitStage1Key, DamageStage1Key, LipStage1Key,
                               BasinFillStage1Key,
                               0u);

                // SSP-RK2 Stage 2: Stage1 + Base -> Scratch
                addAdvectStage("S2",
                               ThicknessStage1Key, VolcStage1Key, TraitStage1Key, DamageStage1Key, LipStage1Key,
                               BasinFillStage1Key,
                               ThicknessScratchKey, VolcScratchKey, TraitScratchKey, DamageScratchKey, LipScratchKey,
                               BasinFillScratchKey,
                               1u);

                // Explicit Clark & Royden channel flow substeps ping-ponging Scratch <-> Stage1
                // The six state buffers are the advect stages' outputs, so they cannot be ring members: each substep
                // picks its source set by parity. Substep s reads set (s % 2) and writes the other set.
                struct StateSet
                {
                    loom::ResourceKey<loom::Buffer> Thickness;
                    loom::ResourceKey<loom::Buffer> Volc;
                    loom::ResourceKey<loom::Buffer> Trait;
                    loom::ResourceKey<loom::Buffer> Damage;
                    loom::ResourceKey<loom::Buffer> Lip;
                    loom::ResourceKey<loom::Buffer> BasinFill;
                };

                const std::array<StateSet, 2> channelSets
                {
                    StateSet{ ThicknessScratchKey, VolcScratchKey, TraitScratchKey, DamageScratchKey, LipScratchKey, BasinFillScratchKey },
                    StateSet{ ThicknessStage1Key, VolcStage1Key, TraitStage1Key, DamageStage1Key, LipStage1Key, BasinFillStage1Key },
                };

                // One substep is two passes: edge flux, then apply
                const auto channelSubstep = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
                {
                    const uint32_t substep = iteration.Index / 2u;
                    const StateSet& src = channelSets[substep % 2u];
                    const StateSet& dst = channelSets[(substep + 1u) % 2u];

                    if ((iteration.Index % 2u) == 0u)
                    {
                        pass.Shader("ContinuumSphere", "ChannelFluxCS");
                        pass.BindByName(sc::ChannelFluxCS::Bindings);
                        pass.Bind("ThicknessIn", src.Thickness);
                        pass.DispatchThreads(cfg.EdgeCount, 1, 1);
                        return;
                    }

                    pass.Shader("ContinuumSphere", "ChannelApplyCS");
                    pass.BindByName(sc::ChannelApplyCS::Bindings);
                    pass.Bind("ThicknessIn", src.Thickness);
                    pass.Bind("VolcIn", src.Volc);
                    pass.Bind("TraitIn", src.Trait);
                    pass.Bind("DamageIn", src.Damage);
                    pass.Bind("LipIn", src.Lip);
                    pass.Bind("BasinFillIn", src.BasinFill);
                    pass.Bind("ThicknessOut", dst.Thickness, loom::AccessModifier::WriteOnly);
                    pass.Bind("VolcOut", dst.Volc, loom::AccessModifier::WriteOnly);
                    pass.Bind("TraitOut", dst.Trait, loom::AccessModifier::WriteOnly);
                    pass.Bind("DamageOut", dst.Damage, loom::AccessModifier::WriteOnly);
                    pass.Bind("LipOut", dst.Lip, loom::AccessModifier::WriteOnly);
                    pass.Bind("BasinFillOut", dst.BasinFill, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                const uint32_t channelSubsteps = static_cast<uint32_t>(cfg.ChannelSubsteps);
                seq.AddIterated(makeKey("Sphere.Channel"), channelSubsteps * 2u, k_Trigger, k_Queue, channelSubstep);
                const StateSet& channelFinal = channelSets[channelSubsteps % 2u];

                // Copy final state back into persistent Thickness/Volc/Trait/Damage/Lip/BasinFill
                const auto copyBack = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "CopyStateCS");
                    pass.BindByName(sc::CopyStateCS::Bindings);
                    pass.Bind("ThicknessIn", channelFinal.Thickness);
                    pass.Bind("VolcIn", channelFinal.Volc);
                    pass.Bind("TraitIn", channelFinal.Trait);
                    pass.Bind("DamageIn", channelFinal.Damage);
                    pass.Bind("LipIn", channelFinal.Lip);
                    pass.Bind("BasinFillIn", channelFinal.BasinFill);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };
                seq.AddDispatch(makeKey("Sphere.CopyState"), k_Trigger, k_Queue, copyBack);

                // Crust deposited by the mantle sources (plumes, flood basalts)
                const auto depositPass = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "MantleDepositCS");
                    pass.BindByName(sc::MantleDepositCS::Bindings);
                    pass.BindFrameStart("OceanStateIn", OceanStateKey);
                    pass.BindFrameStart("OceanElevIn", OceanElevKey);
                    pass.BindFrameStart("FlexureOffsetIn", FlexureOffsetKey);
                    pass.Params(MantleDepositPushKey);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };
                seq.AddDispatch(makeKey("Sphere.MantleDeposit"), k_Trigger, k_Queue, depositPass);

                // Oceanic age advection, ridge birth, subduction trenches, and coastal arc seeding.
                // Pick the starting arc buffer so the final propagated buffer is always persistent ArcBKey.
                const loom::ResourceKey<loom::Buffer> initialArcKey = ((cfg.ArcPropPasses % 2) == 1) ? ArcAKey : ArcBKey;
                const auto oceanStep = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "OceanStepCS");
                    pass.BindByName(sc::OceanStepCS::Bindings);
                    pass.Bind("VelIn", VelKey);
                    pass.BindFrameStart("OceanStateIn", OceanStateKey);
                    pass.Bind("ArcOut", initialArcKey, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };
                seq.AddDispatch(makeKey("Sphere.OceanStep"), k_Trigger, k_Queue, oceanStep);

                // Dilate forearc band to physical ~60 km width (min 1 cell) so o7 and o8 agree. Pass i writes
                // DilateA (even i) or DilateB (odd i) and reads what pass i - 1 wrote; pass 0 reads OceanStateScratch.
                // No pass writes OceanStateScratch, so it keeps OceanStepCS's undilated margin flag for the
                // denudation passes (HasOceanNeighbour). A ring cannot do this: its first source must be a member.
                const std::array<loom::ResourceKey<loom::Buffer>, 2> dilateOut{ OceanStateDilateAKey, OceanStateDilateBKey };
                const auto forearcDilate = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
                {
                    const loom::ResourceKey<loom::Buffer> src = (iteration.Index == 0u) ? OceanStateScratchKey : dilateOut[(iteration.Index - 1u) % 2u];
                    pass.Shader("ContinuumSphere", "ForearcDilateCS");
                    pass.BindByName(sc::ForearcDilateCS::Bindings);
                    pass.Bind("OceanStateIn", src);
                    pass.Bind("OceanStateOut", dilateOut[iteration.Index % 2u], loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                const uint32_t dilatePasses = static_cast<uint32_t>(cfg.ForearcDilatePasses);

                if (dilatePasses > 0u)
                {
                    seq.AddIterated(makeKey("Sphere.ForearcDilate"), dilatePasses, k_Trigger, k_Queue, forearcDilate);
                }

                const loom::ResourceKey<loom::Buffer> oceanSrc = (dilatePasses > 0u) ? dilateOut[(dilatePasses - 1u) % 2u] : OceanStateScratchKey;

                // Propagate coastal subduction arc signal ~160 km inland (min 1 cell)
                loom::ResourceKey<loom::Buffer> arcSrc = initialArcKey;
                loom::ResourceKey<loom::Buffer> arcDst = (initialArcKey == ArcAKey) ? ArcBKey : ArcAKey;

                for (int32_t sw = 0; sw < cfg.ArcPropPasses; ++sw)
                {
                    const auto arcProp = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "ArcPropagateCS");
                        pass.BindByName(sc::ArcPropagateCS::Bindings);
                        pass.Bind("ArcIn", arcSrc);
                        pass.Bind("ArcOut", arcDst, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };
                    seq.AddDispatch(makeKey(std::format("Sphere.ArcProp_{}", sw)), k_Trigger, k_Queue, arcProp);
                    std::swap(arcSrc, arcDst);
                }

                // Commit OceanState/OceanElev, deposit bounded volcanic arcs, and reduce (arcAdded, forearcWeight)
                const auto arcDeposit = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "ArcDepositCS");
                    pass.BindByName(sc::ArcDepositCS::Bindings);
                    pass.Bind("OceanStateIn", oceanSrc);
                    pass.Bind("ArcIn", arcSrc);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };
                seq.AddDispatch(makeKey("Sphere.ArcDeposit"), k_Trigger, k_Queue, arcDeposit);

                const auto arcBudgetFinish = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "ArcBudgetFinishCS");
                    pass.BindByName(sc::ArcBudgetFinishCS::Bindings);
                    pass.StaticParams(ArcBudgetFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount) });
                    pass.DispatchThreads(k_ReduceThreads, 1, 1);
                };
                seq.AddDispatch(makeKey("Sphere.ArcBudgetFinish"), k_Trigger, k_Queue, arcBudgetFinish);

                // Forearc subduction crust sink weighted by (v_sub - 12 km/My), balancing r * V_arc per step
                const auto forearcSink = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "ForearcSinkCS");
                    pass.BindByName(sc::ForearcSinkCS::Bindings);
                    pass.Bind("OceanStateIn", oceanSrc);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };
                seq.AddDispatch(makeKey("Sphere.ForearcSink"), k_Trigger, k_Queue, forearcSink);

                const auto forearcSinkFinish = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "ForearcSinkFinishCS");
                    pass.BindByName(sc::ForearcSinkFinishCS::Bindings);
                    pass.StaticParams(ForearcSinkFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount) });
                    pass.DispatchThreads(k_ReduceThreads, 1, 1);
                };
                seq.AddDispatch(makeKey("Sphere.ForearcSinkFinish"), k_Trigger, k_Queue, forearcSinkFinish);

                // Land denudation sink (--denude-tau-my): freeboard relaxes toward the reference sea level
                if (cfg.Denude)
                {
                    const auto denudeSink = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "DenudeSinkCS");
                        pass.BindByName(sc::DenudeSinkCS::Bindings);
                        pass.Bind("OceanStateIn", OceanStateScratchKey);
                        pass.BindFrameStart("FlexureOffsetIn", FlexureOffsetKey);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };
                    seq.AddDispatch(makeKey("Sphere.DenudeSink"), k_Trigger, k_Queue, denudeSink);

                    const auto denudeSinkFinish = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "DenudeSinkFinishCS");
                        pass.BindByName(sc::DenudeSinkFinishCS::Bindings);
                        pass.StaticParams(DenudeSinkFinishParams{ .partialCount = static_cast<uint32_t>(cfg.PartialCount) });
                        pass.DispatchThreads(k_ReduceThreads, 1, 1);
                    };
                    seq.AddDispatch(makeKey("Sphere.DenudeSinkFinish"), k_Trigger, k_Queue, denudeSinkFinish);

                    const auto denudeDeposit = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "DenudeDepositCS");
                        pass.BindByName(sc::DenudeDepositCS::Bindings);
                        pass.Bind("OceanStateIn", OceanStateScratchKey);
                        pass.BindFrameStart("FlexureOffsetIn", FlexureOffsetKey);
                        pass.DispatchThreads(cfg.CellCount, 1, 1);
                    };
                    seq.AddDispatch(makeKey("Sphere.DenudeDeposit"), k_Trigger, k_Queue, denudeDeposit);
                }
            }

            // -----------------------------------------------------------------
            // Group 4a-init & 4a-step: Sparse 8x8 Tiled Marker-in-Cell (LD1/LD2/LD3/LD6)
            // -----------------------------------------------------------------
            if (cfg.MarkerTileCount > 0)
            {
                const auto addMarkerPass = [&](const char* pass_name,
                                               std::string_view entry,
                                               std::span<const std::string_view> bindings,
                                               int32_t threads)
                {
                    const auto build = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", entry);
                        pass.BindByName(bindings);
                        pass.DispatchThreads(threads, 1, 1);
                    };

                    seq.AddDispatch(makeKey(pass_name), k_Trigger, k_Queue, build);
                };

                {
                    loom::PassGroupScope scope = seq.OpenGroup(MarkerInitGroup);
                    addMarkerPass("Sphere.MarkerInitPool", "MarkerInitPoolCS", sc::MarkerInitPoolCS::Bindings, std::max(cfg.MarkerTileCount, cfg.MarkerPoolTiles));
                    addMarkerPass("Sphere.MarkerSeedTiles", "MarkerSeedTilesCS", sc::MarkerSeedTilesCS::Bindings, cfg.MarkerTileCount * k_MarkerTileCells);
                    addMarkerPass("Sphere.MarkerInitSmoothTrait", "MarkerSmoothTraitCS", sc::MarkerSmoothTraitCS::Bindings, cfg.CellCount);
                }

                {
                    loom::PassGroupScope scope = seq.OpenGroup(MarkerStepGroup);

                    const auto clearFrame = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "MarkerClearFrameCS");
                        pass.BindByName(sc::MarkerClearFrameCS::Bindings);
                        pass.Bind("MarkerTileNeedRW", MarkerTileNeedKey, loom::AccessModifier::WriteOnly);
                        pass.DispatchThreads(cfg.MarkerTileCount, 1, 1);
                    };

                    const auto advectMarkers = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "MarkerAdvectCS");
                        pass.BindByName(sc::MarkerAdvectCS::Bindings);
                        pass.Bind("VelIn", VelKey);
                        pass.DispatchThreads(cfg.MarkerTileCount * k_MarkerTileCells, 1, 1);
                    };

                    const auto sortAndP2G = [&](loom::DispatchBuilder& pass)
                    {
                        pass.Shader("ContinuumSphere", "MarkerTileSortAndP2GCS");
                        pass.BindByName(sc::MarkerTileSortAndP2GCS::Bindings);
                        pass.Bind("ArcIn", ArcBKey);
                        pass.Params(MarkerTileSortPushKey);
                        pass.DispatchThreads(cfg.MarkerTileCount * k_MarkerTileCells, 1, 1);
                    };

                    seq.AddDispatch(makeKey("Sphere.MarkerClearFrame"), k_Trigger, k_Queue, clearFrame);
                    seq.AddDispatch(makeKey("Sphere.MarkerAdvect"), k_Trigger, k_Queue, advectMarkers);
                    addMarkerPass("Sphere.MarkerAllocTiles", "MarkerAllocTilesCS", sc::MarkerAllocTilesCS::Bindings, cfg.MarkerTileCount);
                    addMarkerPass("Sphere.MarkerMigrate", "MarkerMigrateCS", sc::MarkerMigrateCS::Bindings, cfg.MarkerMigrateCap);
                    seq.AddDispatch(makeKey("Sphere.MarkerTileSortAndP2G"), k_Trigger, k_Queue, sortAndP2G);
                    addMarkerPass("Sphere.MarkerSmoothTrait", "MarkerSmoothTraitCS", sc::MarkerSmoothTraitCS::Bindings, cfg.CellCount);
                    addMarkerPass("Sphere.MarkerReleaseEmpty", "MarkerReleaseEmptyTilesCS", sc::MarkerReleaseEmptyTilesCS::Bindings, cfg.MarkerTileCount);
                }
            }

            // -----------------------------------------------------------------
            // Group 4b: FlexureGroup (post-step elastic plate flexural isostasy)
            // -----------------------------------------------------------------
            {
                loom::PassGroupScope scope = seq.OpenGroup(FlexureGroup);

                const auto flexInit = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "FlexureInitCS");
                    pass.BindByName(sc::FlexureInitCS::Bindings);
                    pass.Bind("FlexStateOut", flexInitial, loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };
                seq.AddDispatch(makeKey("Sphere.FlexureInit"), k_Trigger, k_Queue, flexInit);

                const auto flexStep = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
                {
                    pass.Shader("ContinuumSphere", "FlexureStepCS");
                    pass.BindByName(sc::FlexureStepCS::Bindings);
                    pass.Bind("FlexStateIn", flexRing->Read(iteration));
                    pass.Bind("FlexStateOut", flexRing->Write(iteration), loom::AccessModifier::WriteOnly);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };

                if (cfg.FlexureSweeps > 0)
                {
                    seq.AddIterated(makeKey("Sphere.FlexureStep"), static_cast<uint32_t>(cfg.FlexureSweeps), k_Trigger, k_Queue, flexStep);
                }

                const auto flexCommit = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "FlexureCommitCS");
                    pass.BindByName(sc::FlexureCommitCS::Bindings);
                    pass.Bind("FlexStateIn", flexRing.has_value() ? flexRing->Last() : flexInitial);
                    pass.DispatchThreads(cfg.CellCount, 1, 1);
                };
                seq.AddDispatch(makeKey("Sphere.FlexureCommit"), k_Trigger, k_Queue, flexCommit);
            }

            // -----------------------------------------------------------------
            // Group 5: RenderSheetGroup (GPU 2x2 diagnostic sheet for FrameCapture)
            // -----------------------------------------------------------------
            {
                loom::PassGroupScope scope = seq.OpenGroup(RenderSheetGroup);

                const auto renderSheet = [&](loom::DispatchBuilder& pass)
                {
                    pass.Shader("ContinuumSphere", "RenderSheetCS");
                    pass.BindByName(sc::RenderSheetCS::Bindings);
                    pass.Bind("VelIn", VelKey);
                    pass.Params(RenderSheetPushKey);
                    pass.DispatchThreads(static_cast<int32_t>(cfg.SheetWidth),
                                         static_cast<int32_t>(cfg.SheetHeight),
                                         1);
                };
                seq.AddDispatch(makeKey("Sphere.RenderSheet"), k_Trigger, k_Queue, renderSheet);
            }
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
