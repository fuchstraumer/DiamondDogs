#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "Iteration.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibrary.host.hpp"
#include "SphereConstants.hpp"
#include "SphereGraphCommon.hpp"
#include "SphereMgGmres.hpp"
#include "SphereTypes.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace continuum::sphere::detail
{
    namespace
    {
        [[nodiscard]] constexpr int64_t LandWords(int64_t cells) noexcept
        {
            return (cells + 31) / 32;
        }

        void ImportAndDeclareLevelBuffers(loom::GraphBuilder& graph,
                                          const GraphConfig& cfg,
                                          const GraphBufferSizes& sizes,
                                          std::vector<MgLevelKeys>& out_level_keys)
        {
            const auto runtimeKey = [&graph](const std::string& name)
            {
                return loom::ResourceKey<loom::Buffer>::FromName(graph, name);
            };

            out_level_keys.clear();
            for (int32_t level = 0; level < cfg.LevelCount; ++level)
            {
                const std::string prefix = (level == 0) ? std::string{ "Sphere." } : std::format("Sphere.L{}.", level);
                out_level_keys.push_back(MgLevelKeys
                {
                    .Prefix = prefix,
                    .Params = runtimeKey(prefix + "Params"),
                    .CellPos = runtimeKey(prefix + "CellPos"),
                    .CellCoeff = runtimeKey(prefix + "CellCoeff"),
                    .LandBits = runtimeKey(prefix + "LandBits"),
                    .MgX = runtimeKey(prefix + "MgX"),
                    .MgB = runtimeKey(prefix + "MgB"),
                    .MgR = runtimeKey(prefix + "MgR"),
                    .MgXMid = runtimeKey(prefix + "MgXMid"),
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

            for (int32_t level = 0; level < cfg.LevelCount; ++level)
            {
                const MgLevelKeys& keys = out_level_keys[static_cast<size_t>(level)];
                const int64_t cells = cfg.LevelCells[static_cast<size_t>(level)];
                const int64_t levelF1 = cells * static_cast<int64_t>(sizeof(float));
                const int64_t galEntries = cfg.LevelGalEntries[static_cast<size_t>(level)];
                DeclarePersistentBuffer(graph, keys.LandBits, LandWords(cells) * static_cast<int64_t>(sizeof(uint32_t)), cfg);

                // Coarse levels are Galerkin: they need positions, land masks and the transfer tables, not the mesh edges
                if (level > 0)
                {
                    graph.Import(loom::BufferImportDeclaration{ .Key = keys.Params, .ByteSize = static_cast<int64_t>(sizeof(UniformsHost)) });
                    graph.Import(loom::BufferImportDeclaration{ .Key = keys.CellPos, .ByteSize = levelF1 * 4 });
                    graph.Import(loom::BufferImportDeclaration{ .Key = keys.RestrictStart, .ByteSize = (cells + 1) * 4 });
                    graph.Import(loom::BufferImportDeclaration
                    {
                        .Key = keys.RestrictList,
                        .ByteSize = static_cast<int64_t>(cfg.LevelRestrictEntries[static_cast<size_t>(level)]) * 8,
                    });
                    DeclarePersistentBuffer(graph, keys.CellCoeff, levelF1 * 4, cfg);
                    graph.Import(loom::BufferImportDeclaration{ .Key = keys.GalRowOf, .ByteSize = galEntries * 4 });
                }
                else if (cfg.GalAssemble == GalAssembleKind::Probe)
                {
                    graph.Import(loom::BufferImportDeclaration{ .Key = GalColourKey, .ByteSize = levelF1 });
                    DeclarePersistentBuffer(graph, GalProbeXKey, levelF1 * 4, cfg);
                    DeclarePersistentBuffer(graph, GalProbeYKey, levelF1 * 4, cfg);
                }

                graph.Import(loom::BufferImportDeclaration{ .Key = keys.GalRowStart, .ByteSize = (cells + 1) * 4 });
                graph.Import(loom::BufferImportDeclaration{ .Key = keys.GalCols, .ByteSize = galEntries * 4 });
                DeclarePersistentBuffer(graph, keys.GalBlocks, galEntries * 16, cfg);

                // The residual and the transfer tables exist on every level but the coarsest
                if (level + 1 < cfg.LevelCount)
                {
                    graph.Import(loom::BufferImportDeclaration{ .Key = keys.ProlongIdx, .ByteSize = levelF1 * 4 });
                    graph.Import(loom::BufferImportDeclaration{ .Key = keys.ProlongW, .ByteSize = levelF1 * 4 });
                    DeclarePersistentBuffer(graph, keys.ProlongNorm, levelF1, cfg);
                    DeclarePersistentBuffer(graph, keys.MgR, levelF1 * 2, cfg);
                    DeclarePersistentBuffer(graph, keys.GalFrameW, levelF1 * 16, cfg);
                    const int64_t apEntries = cfg.LevelApEntries[static_cast<size_t>(level)];
                    graph.Import(loom::BufferImportDeclaration{ .Key = keys.ApRowStart, .ByteSize = (cells + 1) * 4 });
                    graph.Import(loom::BufferImportDeclaration{ .Key = keys.ApCols, .ByteSize = apEntries * 4 });
                    graph.Import(loom::BufferImportDeclaration{ .Key = keys.ApRowOf, .ByteSize = apEntries * 4 });
                    DeclarePersistentBuffer(graph, keys.ApBlocks, apEntries * 16, cfg);
                    DeclarePersistentBuffer(graph, keys.GalSmoothInv, levelF1 * 4, cfg);
                    DeclarePersistentBuffer(graph, keys.MgXMid, levelF1 * 2, cfg);
                    DeclarePersistentBuffer(graph, keys.GalBlocksH, galEntries * 8, cfg);
                    DeclarePersistentBuffer(graph, keys.GalRowScale, levelF1, cfg);
                }

                DeclarePersistentBuffer(graph, keys.MgX, levelF1 * 2, cfg);
                DeclarePersistentBuffer(graph, keys.MgB, levelF1 * 2, cfg);

                // the coarsest level's dense inverse, built once per setup
                if (level + 1 == cfg.LevelCount)
                {
                    const int64_t unknowns = 2 * static_cast<int64_t>(k_GalDirectCells);
                    DeclarePersistentBuffer(graph, keys.GalInverse, unknowns * unknowns * static_cast<int64_t>(sizeof(float)), cfg);
                }
            }
        }

        void DeclareDebugDumpBuffers(loom::GraphBuilder& graph,
                                     const GraphConfig& cfg,
                                     std::vector<DumpBuffer>& out_debug_dumps,
                                     std::vector<loom::ResourceKey<loom::Buffer>>& out_debug_keys)
        {
            // --dump-groups: one buffer per debug copy point in V-cycle B at k_DebugCopyLevel (the restrict output is on
            // the level below it)
            const bool debugCopies = cfg.DebugLevelCopies && k_DebugCopyLevel + 1 < cfg.LevelCount;
            const std::array<std::string_view, 5> k_DebugCopyNames{ "InB", "AfterZeroX", "AfterPreX", "AfterResidualR", "AfterRestrictCoarseB" };
            out_debug_dumps.clear();
            out_debug_keys.clear();

            if (!debugCopies)
            {
                return;
            }

            for (size_t i = 0; i < k_DebugCopyNames.size(); ++i)
            {
                const bool coarse = (i + 1u == k_DebugCopyNames.size());
                const int32_t level = coarse ? k_DebugCopyLevel + 1 : k_DebugCopyLevel;
                const int64_t bytes = static_cast<int64_t>(cfg.LevelCells[static_cast<size_t>(level)]) * 8;
                const std::string name = std::format("Sphere.Dbg.L{}.{}", k_DebugCopyLevel, k_DebugCopyNames[i]);
                const loom::ResourceKey<loom::Buffer> key = loom::ResourceKey<loom::Buffer>::FromName(graph, name);
                DeclarePersistentBuffer(graph, key, bytes, cfg);
                out_debug_keys.push_back(key);
                out_debug_dumps.push_back(DumpBuffer{ name, key, bytes });
            }
        }
    }

    void ImportAndDeclareSolverBuffers(loom::GraphBuilder& graph,
                                       const GraphConfig& cfg,
                                       const GraphBufferSizes& sizes,
                                       std::vector<MgLevelKeys>& out_level_keys,
                                       std::vector<DumpBuffer>& out_debug_dumps,
                                       std::vector<loom::ResourceKey<loom::Buffer>>& out_debug_keys)
    {
        ImportAndDeclareLevelBuffers(graph, cfg, sizes, out_level_keys);

        graph.Import(loom::BufferImportDeclaration
        {
            .Key = GmresScalarsKey,
            .ByteSize = k_GmresScalarCount * static_cast<int64_t>(sizeof(float))
        });

        const int64_t partialBytes = static_cast<int64_t>(cfg.PartialCount) * k_GmresSumVectors * 4 * static_cast<int64_t>(sizeof(float));
        DeclarePersistentBuffer(graph, GmresVKey, sizes.CellF2 * k_GmresSize, cfg);
        DeclarePersistentBuffer(graph, GmresZKey, sizes.CellF2 * k_GmresSize, cfg);
        DeclarePersistentBuffer(graph, GmresWKey, sizes.CellF2, cfg);
        DeclarePersistentBuffer(graph, GmresStep3Key, sizes.CellF4, cfg);
        DeclarePerFrameBuffer(graph, GmresPartialsKey, partialBytes);

        DeclareDebugDumpBuffers(graph, cfg, out_debug_dumps, out_debug_keys);
    }

    // MgSetup: coarse land masks, prolongation weight sums, the probed level 0 blocks, then R A P per level
    void BuildMgSetupGroup(const MgBuildContext& ctx)
    {
        namespace sc = shaders::ContinuumSphere;
        loom::PassGroupScope scope = ctx.Seq.OpenGroup(MgSetupGroup);
        ctx.SetLevel(0);

        const auto addLandMasks = [&ctx](int32_t level)
        {
            const int32_t words = static_cast<int32_t>(LandWords(ctx.CellsOf(level)));
            AddSphereDispatch(ctx.Seq, ctx.RuntimePassKey(std::format("Sphere.MgSetupLandL{}", level)), "MgLandBitsCS", sc::MgLandBitsCS::Bindings, words);

            // the coarsest level has no sweeps, and GalDirectCS writes its zeros
            if (level + 1 == ctx.Cfg.LevelCount)
            {
                return;
            }

            const auto clear = [&ctx, level](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "MgClearOceanCS");
                pass.BindByName(sc::MgClearOceanCS::Bindings);
                pass.Bind("SweepXOut", ctx.Level(level).MgXMid, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(ctx.CellsOf(level), 1, 1);
            };
            ctx.Seq.AddDispatch(ctx.RuntimePassKey(std::format("Sphere.MgSetupOceanL{}", level)), k_Trigger, k_Queue, clear);
        };
        addLandMasks(0);

        for (int32_t level = 1; level < ctx.Cfg.LevelCount; ++level)
        {
            const MgLevelKeys& fine = ctx.Level(level - 1);
            ctx.SetLevel(level);
            const int32_t cells = ctx.CellsOf(level);
            const auto coarsen = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "MgCoarsenCS");
                pass.BindByName(sc::MgCoarsenCS::Bindings);
                BindOtherLevel(ctx, pass, sc::MgCoarsenCS::Bindings, "Fine", fine);
                pass.DispatchThreads(cells, 1, 1);
            };
            ctx.Seq.AddDispatch(ctx.RuntimePassKey(std::format("Sphere.MgSetupCoarsenL{}", level)), k_Trigger, k_Queue, coarsen);
            addLandMasks(level);

            const MgLevelKeys& coarse = ctx.Level(level);
            ctx.SetLevel(level - 1);
            const int32_t fineCells = ctx.CellsOf(level - 1);
            const auto norm = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "MgProlongNormCS");
                pass.BindByName(sc::MgProlongNormCS::Bindings);
                BindOtherLevel(ctx, pass, sc::MgProlongNormCS::Bindings, "Coarse", coarse);
                pass.DispatchThreads(fineCells, 1, 1);
            };
            ctx.Seq.AddDispatch(ctx.RuntimePassKey(std::format("Sphere.MgSetupNormL{}", level - 1)), k_Trigger, k_Queue, norm);
        }

        // Probe the level 0 operator: per colour and frame axis, set the probe vector, apply the operator,
        // scatter the result into the blocks of the rows it reaches
        ctx.SetLevel(0);
        const int32_t cells0 = ctx.CellsOf(0);
        const int32_t corners0 = ctx.Cfg.CornerCount;
        const auto probe = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
        {
            const uint32_t probeIndex = iteration.Index / 4u;
            const uint32_t colour = probeIndex / 2u;
            const uint32_t comp = probeIndex % 2u;

            switch (iteration.Index % 4u)
            {
            case 0u:
                pass.Shader("ContinuumSphere", "GalProbeSetCS");
                pass.BindByName(sc::GalProbeSetCS::Bindings);
                pass.StaticParams(GalProbeSetParams{ .colour = colour, .comp = comp });
                pass.DispatchThreads(cells0, 1, 1);
                break;
            case 1u:
                EmitCornerForce(pass, corners0, GalProbeXKey);
                break;
            case 2u:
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

        if (ctx.Cfg.GalAssemble == GalAssembleKind::Probe)
        {
            ctx.Seq.AddIterated(MgSetupProbePassKey, ctx.Cfg.ProbeColours * 2u * 4u, k_Trigger, k_Queue, probe);
        }
        else
        {
            AddSphereDispatch(ctx.Seq, MgSetupAssembleL0PassKey, "GalAssembleCornersCS", sc::GalAssembleCornersCS::Bindings, cells0);
        }

        for (int32_t level = 1; level < ctx.Cfg.LevelCount; ++level)
        {
            const MgLevelKeys& fine = ctx.Level(level - 1);
            const MgLevelKeys& coarse = ctx.Level(level);

            // the frame and weight factors of the fine level, one thread per fine cell
            ctx.SetLevel(level - 1);
            const int32_t fineCells = ctx.CellsOf(level - 1);
            const auto frameWeights = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "GalFrameWeightsCS");
                pass.BindByName(sc::GalFrameWeightsCS::Bindings);
                BindOtherLevel(ctx, pass, sc::GalFrameWeightsCS::Bindings, "Fine", fine);
                BindOtherLevel(ctx, pass, sc::GalFrameWeightsCS::Bindings, "Coarse", coarse);
                pass.DispatchThreads(fineCells, 1, 1);
            };
            ctx.Seq.AddDispatch(ctx.RuntimePassKey(std::format("Sphere.MgSetupFrameWL{}", level - 1)), k_Trigger, k_Queue, frameWeights);

            // A P on the fine level, one thread per block
            const int32_t apEntries = ctx.Cfg.LevelApEntries[static_cast<size_t>(level - 1)];
            AddSphereDispatch(ctx.Seq,
                              ctx.RuntimePassKey(std::format("Sphere.MgSetupApL{}", level - 1)),
                              "GalApCS", sc::GalApCS::Bindings, apEntries);

            // R (A P), one thread per block of the coarse operator
            ctx.SetLevel(level);
            const int32_t entries = ctx.Cfg.LevelGalEntries[static_cast<size_t>(level)];
            const auto rap = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "GalRapCS");
                pass.BindByName(sc::GalRapCS::Bindings);
                BindOtherLevel(ctx, pass, sc::GalRapCS::Bindings, "Fine", fine);
                pass.DispatchThreads(entries, 1, 1);
            };
            ctx.Seq.AddDispatch(ctx.RuntimePassKey(std::format("Sphere.MgSetupRapL{}", level)), k_Trigger, k_Queue, rap);
        }

        // the l1 smoother block of every level that smooths (all but the coarsest)
        for (int32_t level = 0; level + 1 < ctx.Cfg.LevelCount; ++level)
        {
            ctx.SetLevel(level);
            const int32_t smoothCells = ctx.CellsOf(level);
            AddSphereDispatch(ctx.Seq,
                              ctx.RuntimePassKey(std::format("Sphere.MgSetupSmoothL{}", level)),
                              "GalSmoothInvCS", sc::GalSmoothInvCS::Bindings, smoothCells);

            // the 16-bit copy that GalResidualCS streams
            AddSphereDispatch(ctx.Seq,
                              ctx.RuntimePassKey(std::format("Sphere.MgSetupPackL{}", level)),
                              "GalPackHalfCS", sc::GalPackHalfCS::Bindings, smoothCells);
        }

        // the coarsest matrix, inverted once; each V-cycle applies it (GalDirectCS)
        ctx.SetLevel(ctx.Cfg.LevelCount - 1);
        AddSphereDispatch(ctx.Seq, MgSetupInvertPassKey, "GalInvertCS", sc::GalInvertCS::Bindings, k_GalDirectThreads);

        ctx.SetLevel(0);
    }
}
