#include "ClimateGpuGraph.hpp"
#include "ClimateGpuEnergyWinds.hpp"
#include "ClimateGpuMoisture.hpp"
#include "ClimateGpuOps.hpp"
#include "ClimateGpuTypes.hpp"
#include "Declarations.hpp"
#include "GpuBicgStabBuilder.hpp"
#include "GpuSolverTypes.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "SequenceBuilder.hpp"
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

namespace planet::climate::gpu
{
namespace
{
    constexpr int32_t k_DefaultBicgRestartIters = 20;
    constexpr int32_t k_DefaultMaxIterations = 120;
    constexpr double k_DefaultRelativeTolerance = 1e-6;
    constexpr int32_t k_DefaultMaxRefinementPasses = 6;

    void DeclarePersistent(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes);
    void ImportBuffer(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes);
    void ImportAndDeclareScalarBuffers(loom::GraphBuilder& graph,
                                       const ClimateGpuGraphConfig& config,
                                       std::vector<ClimateScalarLevelKeys>& out_levels);
    void ImportAndDeclareBlock2Buffers(loom::GraphBuilder& graph,
                                       const ClimateGpuGraphConfig& config,
                                       std::vector<ClimateBlock2LevelKeys>& out_levels);
    [[nodiscard]] planet::solver::GpuSolverConfig MakeBaseSolverConfig(const ClimateGpuGraphConfig& config) noexcept;
}

void BuildClimateSolverGraph(loom::GraphBuilder& graph,
                             const ClimateGpuGraphConfig& config,
                             ClimateGpuGraphLayout& out_layout)
{
    out_layout.Config = config;
    out_layout.ScalarLevels.clear();
    out_layout.Block2Levels.clear();

    if (config.EnableScalar)
    {
        ImportAndDeclareScalarBuffers(graph, config, out_layout.ScalarLevels);
    }

    if (config.EnableBlock2)
    {
        ImportAndDeclareBlock2Buffers(graph, config, out_layout.Block2Levels);
    }

    const bool fullPipeline = config.EnableBlock2 && config.EnableScalar;
    const int32_t ringCount = 4 * (1 << static_cast<int32_t>(config.Order)) - 1;
    const ClimateEnergyWindsConfig ewCfg
    {
        .CellCount = config.LevelCells[0],
        .RingCount = ringCount,
        .PartialCount = config.PartialCount,
        .LonBinCount = k_EwLonBinCount,
    };

    if (fullPipeline)
    {
        DeclareClimateEnergyWindsBuffers(graph, ewCfg);
        DeclareClimateMoistureBuffers(graph, config.LevelCells[0], config.PartialCount);
    }

    const planet::solver::GpuSolverConfig solverCfg = MakeBaseSolverConfig(out_layout.Config);

    const auto buildSequence = [&](loom::SequenceBuilder& seq)
    {
        if (fullPipeline)
        {
            EmitClimateEnergyWindsPreSolveGroups(graph, seq, ewCfg, out_layout);
            EmitClimateMoisturePreSolveGroups(graph, seq, config.LevelCells[0], out_layout.Block2Levels[0]);
        }

        if (config.EnableScalar)
        {
            ClimateScalarHookContext scalarCtx
            {
                .Config = &out_layout.Config,
                .Levels = out_layout.ScalarLevels,
            };
            const planet::solver::GpuSolverHooks hooks = MakeClimateScalarHooks(scalarCtx);
            const planet::solver::GpuBicgBuffers bufs = MakeClimateScalarBicgBuffers(out_layout.ScalarLevels[0]);
            const planet::solver::GpuBicgGroupKeys groups = MakeClimateScalarGroupKeys();

            BuildClimateScalarSetupGroup(graph, seq, scalarCtx);
            planet::solver::BuildGpuBicgPassGroups(graph, seq, solverCfg, hooks, bufs, groups);
        }

        if (config.EnableBlock2)
        {
            ClimateBlock2HookContext block2Ctx
            {
                .Config = &out_layout.Config,
                .Levels = out_layout.Block2Levels,
            };
            const planet::solver::GpuSolverHooks hooks = MakeClimateBlock2Hooks(block2Ctx);
            const planet::solver::GpuBicgBuffers bufs = MakeClimateBlock2BicgBuffers(out_layout.Block2Levels[0]);
            const planet::solver::GpuBicgGroupKeys groups = MakeClimateBlock2GroupKeys();

            BuildClimateBlock2SetupGroup(graph, seq, block2Ctx);
            planet::solver::BuildGpuBicgPassGroups(graph, seq, solverCfg, hooks, bufs, groups);
        }

        if (fullPipeline)
        {
            EmitClimateEnergyWindsPostSolveGroups(graph, seq, ewCfg);
            EmitClimateMoisturePostSolveGroups(graph, seq, config.LevelCells[0]);
        }
    };

    graph.AddSequence(ClimateSolverSequence, buildSequence);
}

namespace
{
    void DeclarePersistent(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes)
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

    void ImportBuffer(loom::GraphBuilder& graph, loom::ResourceKey<loom::Buffer> key, int64_t bytes)
    {
        graph.Import(loom::BufferImportDeclaration
        {
            .Key = key,
            .ByteSize = bytes,
        });
    }

    void ImportAndDeclareScalarBuffers(loom::GraphBuilder& graph,
                                       const ClimateGpuGraphConfig& config,
                                       std::vector<ClimateScalarLevelKeys>& out_levels)
    {
        const auto runtimeKey = [&graph](const std::string& name)
        {
            return loom::ResourceKey<loom::Buffer>::FromName(graph, name);
        };

        out_levels.reserve(static_cast<size_t>(config.LevelCount));

        for (int32_t level = 0; level < config.LevelCount; ++level)
        {
            const std::string prefix = (level == 0)
                ? std::string{ k_ClimateScalarKeyPrefix }
                : std::format("{}L{}.", k_ClimateScalarKeyPrefix, level);

            out_levels.push_back(ClimateScalarLevelKeys
            {
                .Prefix = prefix,
                .SolverUniforms = runtimeKey(prefix + "SolverUniforms"),
                .Diag = runtimeKey(prefix + "Diag"),
                .Nbr03 = runtimeKey(prefix + "Nbr03"),
                .Nbr47 = runtimeKey(prefix + "Nbr47"),
                .Off03 = runtimeKey(prefix + "Off03"),
                .Off47 = runtimeKey(prefix + "Off47"),
                .OffH = runtimeKey(prefix + "OffH"),
                .RowScale = runtimeKey(prefix + "RowScale"),
                .ActiveMask = runtimeKey(prefix + "ActiveMask"),
                .MgX = runtimeKey(prefix + "MgX"),
                .MgXScratch = runtimeKey(prefix + "MgXScratch"),
                .MgB = runtimeKey(prefix + "MgB"),
                .DirectInverse = runtimeKey(prefix + "DirectInverse"),
            });
        }

        for (int32_t level = 0; level < config.LevelCount; ++level)
        {
            const ClimateScalarLevelKeys& keys = out_levels[static_cast<size_t>(level)];
            const int64_t cells = static_cast<int64_t>(config.LevelCells[static_cast<size_t>(level)]);
            const int64_t f1Bytes = cells * static_cast<int64_t>(sizeof(float));
            const int64_t f4Bytes = f1Bytes * 4;
            const int64_t u1Bytes = cells * static_cast<int64_t>(sizeof(uint32_t));
            const int64_t u4Bytes = u1Bytes * 4;

            ImportBuffer(graph, keys.SolverUniforms, static_cast<int64_t>(sizeof(ClimateGpuUniforms)));

            if (level == 0)
            {
                const int64_t dummyU4Bytes = static_cast<int64_t>(sizeof(uint32_t) * 4u);
                ImportBuffer(graph, keys.Diag, f1Bytes);
                ImportBuffer(graph, keys.Nbr03, dummyU4Bytes);
                ImportBuffer(graph, keys.Nbr47, dummyU4Bytes);
                ImportBuffer(graph, keys.Off03, f4Bytes);
                ImportBuffer(graph, keys.Off47, f4Bytes);
                ImportBuffer(graph, keys.ActiveMask, u1Bytes);
            }
            else
            {
                DeclarePersistent(graph, keys.Diag, f1Bytes);
                DeclarePersistent(graph, keys.Nbr03, u4Bytes);
                DeclarePersistent(graph, keys.Nbr47, u4Bytes);
                DeclarePersistent(graph, keys.Off03, f4Bytes);
                DeclarePersistent(graph, keys.Off47, f4Bytes);
                DeclarePersistent(graph, keys.ActiveMask, u1Bytes);
            }

            if (level + 1 < config.LevelCount)
            {
                DeclarePersistent(graph, keys.OffH, u4Bytes);
                DeclarePersistent(graph, keys.RowScale, f1Bytes);
            }

            DeclarePersistent(graph, keys.MgX, f1Bytes);
            DeclarePersistent(graph, keys.MgXScratch, f1Bytes);
            DeclarePersistent(graph, keys.MgB, f1Bytes);

            if (level + 1 == config.LevelCount)
            {
                const int64_t invBytes = static_cast<int64_t>(k_ClimateDirectCells)
                    * static_cast<int64_t>(k_ClimateDirectCells)
                    * static_cast<int64_t>(sizeof(float));
                DeclarePersistent(graph, keys.DirectInverse, invBytes);
            }
        }

        const int64_t fineCells = static_cast<int64_t>(config.LevelCells[0]);
        const int64_t fineF1Bytes = fineCells * static_cast<int64_t>(sizeof(float));
        const int64_t fineF2Bytes = fineF1Bytes * 2;
        // Sized for 2x PartialCount float2 entries so fused ApplyDot2 writes both dot partials in one buffer.
        const int64_t partialBytes = static_cast<int64_t>(config.PartialCount) * static_cast<int64_t>(sizeof(float)) * 4;
        const int64_t scalarBytes = static_cast<int64_t>(planet::solver::k_BicgScalarCount) * static_cast<int64_t>(sizeof(float));

        ImportBuffer(graph, ClimateScalarOuterXKey, fineF2Bytes);
        ImportBuffer(graph, ClimateScalarOuterBKey, fineF1Bytes);
        ImportBuffer(graph, ClimateScalarBicgScalarsKey, scalarBytes);
        DeclarePersistent(graph, ClimateScalarPartialDotKey, partialBytes);

        for (const loom::ResourceKey<loom::Buffer> key :
             {
                 ClimateScalarBiXKey,
                 ClimateScalarBiBKey,
                 ClimateScalarBiRKey,
                 ClimateScalarBiR0Key,
                 ClimateScalarBiPKey,
                 ClimateScalarBiVKey,
                 ClimateScalarBiSKey,
                 ClimateScalarBiTKey,
                 ClimateScalarBiPhKey,
                 ClimateScalarBiShKey,
             })
        {
            DeclarePersistent(graph, key, fineF1Bytes);
        }
    }

    void ImportAndDeclareBlock2Buffers(loom::GraphBuilder& graph,
                                       const ClimateGpuGraphConfig& config,
                                       std::vector<ClimateBlock2LevelKeys>& out_levels)
    {
        const auto runtimeKey = [&graph](const std::string& name)
        {
            return loom::ResourceKey<loom::Buffer>::FromName(graph, name);
        };

        out_levels.reserve(static_cast<size_t>(config.LevelCount));

        for (int32_t level = 0; level < config.LevelCount; ++level)
        {
            const std::string prefix = (level == 0)
                ? std::string{ k_ClimateBlock2KeyPrefix }
                : std::format("{}L{}.", k_ClimateBlock2KeyPrefix, level);

            out_levels.push_back(ClimateBlock2LevelKeys
            {
                .Prefix = prefix,
                .SolverUniforms = runtimeKey(prefix + "SolverUniforms"),
                .Diag = runtimeKey(prefix + "Diag"),
                .Nbr03 = runtimeKey(prefix + "Nbr03"),
                .Nbr47 = runtimeKey(prefix + "Nbr47"),
                .Off00_03 = runtimeKey(prefix + "Off00_03"),
                .Off00_47 = runtimeKey(prefix + "Off00_47"),
                .Off11_03 = runtimeKey(prefix + "Off11_03"),
                .Off11_47 = runtimeKey(prefix + "Off11_47"),
                .Off00H = runtimeKey(prefix + "Off00H"),
                .Off11H = runtimeKey(prefix + "Off11H"),
                .RowScale = runtimeKey(prefix + "RowScale"),
                .MgX = runtimeKey(prefix + "MgX"),
                .MgXScratch = runtimeKey(prefix + "MgXScratch"),
                .MgB = runtimeKey(prefix + "MgB"),
                .DirectInverse = runtimeKey(prefix + "DirectInverse"),
            });
        }

        for (int32_t level = 0; level < config.LevelCount; ++level)
        {
            const ClimateBlock2LevelKeys& keys = out_levels[static_cast<size_t>(level)];
            const int64_t cells = static_cast<int64_t>(config.LevelCells[static_cast<size_t>(level)]);
            const int64_t f2Bytes = cells * static_cast<int64_t>(sizeof(float)) * 2;
            const int64_t f4Bytes = f2Bytes * 2;
            const int64_t u4Bytes = cells * static_cast<int64_t>(sizeof(uint32_t)) * 4;

            ImportBuffer(graph, keys.SolverUniforms, static_cast<int64_t>(sizeof(ClimateGpuUniforms)));

            if (level == 0)
            {
                const int64_t dummyU4Bytes = static_cast<int64_t>(sizeof(uint32_t) * 4u);
                ImportBuffer(graph, keys.Diag, f4Bytes);
                ImportBuffer(graph, keys.Nbr03, dummyU4Bytes);
                ImportBuffer(graph, keys.Nbr47, dummyU4Bytes);
                ImportBuffer(graph, keys.Off00_03, f4Bytes);
                ImportBuffer(graph, keys.Off00_47, f4Bytes);
                ImportBuffer(graph, keys.Off11_03, f4Bytes);
                ImportBuffer(graph, keys.Off11_47, f4Bytes);
            }
            else
            {
                DeclarePersistent(graph, keys.Diag, f4Bytes);
                DeclarePersistent(graph, keys.Nbr03, u4Bytes);
                DeclarePersistent(graph, keys.Nbr47, u4Bytes);
                DeclarePersistent(graph, keys.Off00_03, f4Bytes);
                DeclarePersistent(graph, keys.Off00_47, f4Bytes);
                DeclarePersistent(graph, keys.Off11_03, f4Bytes);
                DeclarePersistent(graph, keys.Off11_47, f4Bytes);
            }

            if (level + 1 < config.LevelCount)
            {
                DeclarePersistent(graph, keys.Off00H, u4Bytes);
                DeclarePersistent(graph, keys.Off11H, u4Bytes);
                DeclarePersistent(graph, keys.RowScale, f2Bytes);
            }

            DeclarePersistent(graph, keys.MgX, f2Bytes);
            DeclarePersistent(graph, keys.MgXScratch, f2Bytes);
            DeclarePersistent(graph, keys.MgB, f2Bytes);

            if (level + 1 == config.LevelCount)
            {
                const int64_t unknowns = 2 * static_cast<int64_t>(k_ClimateDirectCells);
                const int64_t invBytes = unknowns * unknowns * static_cast<int64_t>(sizeof(float));
                DeclarePersistent(graph, keys.DirectInverse, invBytes);
            }
        }

        const int64_t fineCells = static_cast<int64_t>(config.LevelCells[0]);
        const int64_t fineF2Bytes = fineCells * static_cast<int64_t>(sizeof(float)) * 2;
        const int64_t fineF4Bytes = fineF2Bytes * 2;
        // Sized for 2x PartialCount float2 entries so fused ApplyDot2 writes both dot partials in one buffer.
        const int64_t partialBytes = static_cast<int64_t>(config.PartialCount) * static_cast<int64_t>(sizeof(float)) * 4;
        const int64_t scalarBytes = static_cast<int64_t>(planet::solver::k_BicgScalarCount) * static_cast<int64_t>(sizeof(float));

        ImportBuffer(graph, ClimateBlock2OuterXKey, fineF4Bytes);
        ImportBuffer(graph, ClimateBlock2OuterBKey, fineF2Bytes);
        ImportBuffer(graph, ClimateBlock2BicgScalarsKey, scalarBytes);
        DeclarePersistent(graph, ClimateBlock2PartialDotKey, partialBytes);

        for (const loom::ResourceKey<loom::Buffer> key :
             {
                 ClimateBlock2BiXKey,
                 ClimateBlock2BiBKey,
                 ClimateBlock2BiRKey,
                 ClimateBlock2BiR0Key,
                 ClimateBlock2BiPKey,
                 ClimateBlock2BiVKey,
                 ClimateBlock2BiSKey,
                 ClimateBlock2BiTKey,
                 ClimateBlock2BiPhKey,
                 ClimateBlock2BiShKey,
             })
        {
            DeclarePersistent(graph, key, fineF2Bytes);
        }
    }

    planet::solver::GpuSolverConfig MakeBaseSolverConfig(const ClimateGpuGraphConfig& config) noexcept
    {
        return planet::solver::GpuSolverConfig
        {
            .LevelCount = config.LevelCount,
            .LevelCells = config.LevelCells,
            .PreSweeps = config.PreSweeps,
            .PostSweeps = config.PostSweeps,
            .CycleKind = config.CycleKind,
            .WCycleStartLevel = config.WCycleStartLevel,
            .BicgRestartIters = k_DefaultBicgRestartIters,
            .MaxIterations = k_DefaultMaxIterations,
            .RelativeTolerance = k_DefaultRelativeTolerance,
            .MaxRefinementPasses = k_DefaultMaxRefinementPasses,
            .VerboseStats = false,
        };
    }
}
}
