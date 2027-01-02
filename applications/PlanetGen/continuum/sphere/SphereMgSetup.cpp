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
#include <algorithm>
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
        // Levels whose smoothers are long enough to fill the time of the inversion
        constexpr int32_t k_SmootherLevelsBesideInversion = 2;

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
                    .ApEntry = runtimeKey(prefix + "ApEntry"),
                    .ApTerms = runtimeKey(prefix + "ApTerms"),
                    .RapTermStart = runtimeKey(prefix + "RapTermStart"),
                    .RapTerms = runtimeKey(prefix + "RapTerms"),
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
                        .ByteSize = static_cast<int64_t>(cfg.LevelRestrictEntries[static_cast<size_t>(level)]) * 4,
                    });
                    DeclarePersistentBuffer(graph, keys.CellCoeff, levelF1 * 4, cfg);
                    graph.Import(loom::BufferImportDeclaration{ .Key = keys.GalRowOf, .ByteSize = galEntries * 4 });
                    graph.Import(loom::BufferImportDeclaration{ .Key = keys.RapTermStart, .ByteSize = (galEntries + 1) * 4 });
                    graph.Import(loom::BufferImportDeclaration
                    {
                        .Key = keys.RapTerms,
                        .ByteSize = static_cast<int64_t>(cfg.LevelRapTerms[static_cast<size_t>(level)]) * static_cast<int64_t>(sizeof(uint16_t)),
                    });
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
                    DeclarePersistentBuffer(graph, keys.GalFrameW, levelF1 * 4, cfg);
                    const int64_t apEntries = cfg.LevelApEntries[static_cast<size_t>(level)];
                    graph.Import(loom::BufferImportDeclaration{ .Key = keys.ApRowStart, .ByteSize = (cells + 1) * 4 });
                    graph.Import(loom::BufferImportDeclaration{ .Key = keys.ApEntry, .ByteSize = (apEntries + 1) * 4 });
                    graph.Import(loom::BufferImportDeclaration{ .Key = keys.ApTerms, .ByteSize = galEntries * 4 });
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

        const auto addLandBits = [&ctx](int32_t level)
        {
            const int32_t words = static_cast<int32_t>(LandWords(ctx.CellsOf(level)));
            ctx.SetLevel(level);
            AddSphereDispatch(ctx.Seq, ctx.RuntimePassKey(std::format("Sphere.MgSetupLandL{}", level)), "MgLandBitsCS", sc::MgLandBitsCS::Bindings, words);
        };

        const auto addCoarsen = [&ctx](int32_t level)
        {
            const auto coarsen = [&ctx, level](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "MgCoarsenCS");
                pass.BindByName(sc::MgCoarsenCS::Bindings);
                BindOtherLevel(ctx, pass, sc::MgCoarsenCS::Bindings, "Fine", ctx.Level(level - 1));
                pass.DispatchThreads(ctx.CellsOf(level), 1, 1);
            };
            ctx.SetLevel(level);
            ctx.Seq.AddDispatch(ctx.RuntimePassKey(std::format("Sphere.MgSetupCoarsenL{}", level)), k_Trigger, k_Queue, coarsen);
        };

        // The land bits of a level and the coarsening to the next level read the same cells
        for (int32_t level = 0; level < ctx.Cfg.LevelCount; ++level)
        {
            loom::ParallelScope parallel = ctx.Seq.OpenParallel();
            addLandBits(level);

            if (level + 1 < ctx.Cfg.LevelCount)
            {
                addCoarsen(level + 1);
            }
        }

        // the coarsest level has no sweeps and no prolongation, and GalDirectCS writes its zeros
        const auto addClearAndNorm = [&ctx](int32_t level)
        {
            const auto norm = [&ctx, level](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "MgProlongNormCS");
                pass.BindByName(sc::MgProlongNormCS::Bindings);
                BindOtherLevel(ctx, pass, sc::MgProlongNormCS::Bindings, "Coarse", ctx.Level(level + 1));
                pass.DispatchThreads(ctx.CellsOf(level), 1, 1);
            };

            const auto clear = [&ctx, level](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "MgClearOceanCS");
                pass.BindByName(sc::MgClearOceanCS::Bindings);
                pass.Bind("SweepXOut", ctx.Level(level).MgXMid, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(ctx.CellsOf(level), 1, 1);
            };
            ctx.SetLevel(level);
            ctx.Seq.AddDispatch(ctx.RuntimePassKey(std::format("Sphere.MgSetupNormL{}", level)), k_Trigger, k_Queue, norm);
            ctx.Seq.AddDispatch(ctx.RuntimePassKey(std::format("Sphere.MgSetupOceanL{}", level)), k_Trigger, k_Queue, clear);
        };

        {
            loom::ParallelScope parallel = ctx.Seq.OpenParallel();

            for (int32_t level = 0; level + 1 < ctx.Cfg.LevelCount; ++level)
            {
                addClearAndNorm(level);
            }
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

        // the frame and weight factors of a fine level, one thread per fine cell
        const auto addFrameWeights = [&ctx](int32_t level)
        {
            const auto frameWeights = [&ctx, level](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "GalFrameWeightsCS");
                pass.BindByName(sc::GalFrameWeightsCS::Bindings);
                BindOtherLevel(ctx, pass, sc::GalFrameWeightsCS::Bindings, "Fine", ctx.Level(level));
                BindOtherLevel(ctx, pass, sc::GalFrameWeightsCS::Bindings, "Coarse", ctx.Level(level + 1));
                pass.DispatchThreads(ctx.CellsOf(level), 1, 1);
            };
            ctx.SetLevel(level);
            ctx.Seq.AddDispatch(ctx.RuntimePassKey(std::format("Sphere.MgSetupFrameWL{}", level)), k_Trigger, k_Queue, frameWeights);
        };

        {
            loom::ParallelScope parallel = ctx.Seq.OpenParallel();
            ctx.SetLevel(0);

            if (ctx.Cfg.GalAssemble != GalAssembleKind::Probe)
            {
                AddSphereDispatch(ctx.Seq, MgSetupAssembleL0PassKey, "GalAssembleCornersCS", sc::GalAssembleCornersCS::Bindings, cells0);
            }

            for (int32_t level = 0; level + 1 < ctx.Cfg.LevelCount; ++level)
            {
                addFrameWeights(level);
            }
        }

        // the l1 smoother block of a level, and the 16-bit copy of its matrix that GalResidualCS streams
        const auto addSmoother = [&ctx](int32_t level)
        {
            const int32_t cells = ctx.CellsOf(level);
            ctx.SetLevel(level);
            AddSphereDispatch(ctx.Seq,
                              ctx.RuntimePassKey(std::format("Sphere.MgSetupSmoothL{}", level)),
                              "GalSmoothInvCS", sc::GalSmoothInvCS::Bindings, cells);
            AddSphereDispatch(ctx.Seq,
                              ctx.RuntimePassKey(std::format("Sphere.MgSetupPackL{}", level)),
                              "GalPackHalfCS", sc::GalPackHalfCS::Bindings, cells);
        };

        const int32_t largeLevels = std::min(k_SmootherLevelsBesideInversion, ctx.Cfg.LevelCount - 1);

        for (int32_t level = 1; level < ctx.Cfg.LevelCount; ++level)
        {
            // A P on the fine level, one thread per block
            {
                loom::ParallelScope parallel = ctx.Seq.OpenParallel();
                const int32_t apEntries = ctx.Cfg.LevelApEntries[static_cast<size_t>(level - 1)];
                ctx.SetLevel(level - 1);
                AddSphereDispatch(ctx.Seq,
                                  ctx.RuntimePassKey(std::format("Sphere.MgSetupApL{}", level - 1)),
                                  "GalApCS", sc::GalApCS::Bindings, apEntries);

                if (level - 1 >= largeLevels)
                {
                    addSmoother(level - 1);
                }
            }

            // R (A P), one thread per block of the coarse operator
            const int32_t entries = ctx.Cfg.LevelGalEntries[static_cast<size_t>(level)];
            const auto rap = [&ctx, level, entries](loom::DispatchBuilder& pass)
            {
                pass.Shader("ContinuumSphere", "GalRapCS");
                pass.BindByName(sc::GalRapCS::Bindings);
                BindOtherLevel(ctx, pass, sc::GalRapCS::Bindings, "Fine", ctx.Level(level - 1));
                pass.DispatchThreads(entries, 1, 1);
            };
            ctx.SetLevel(level);
            ctx.Seq.AddDispatch(ctx.RuntimePassKey(std::format("Sphere.MgSetupRapL{}", level)), k_Trigger, k_Queue, rap);
        }

        // The coarsest matrix, inverted once; each V-cycle applies it (GalBottomCS). One workgroup that takes long: it
        // goes first, and the smoothers of the large levels fill the other SMs.
        loom::ParallelScope parallel = ctx.Seq.OpenParallel();
        ctx.SetLevel(ctx.Cfg.LevelCount - 1);
        AddSphereDispatch(ctx.Seq, MgSetupInvertPassKey, "GalInvertCS", sc::GalInvertCS::Bindings, k_GalDirectThreads);

        for (int32_t level = 0; level < largeLevels; ++level)
        {
            addSmoother(level);
        }

        ctx.SetLevel(0);
    }
}
