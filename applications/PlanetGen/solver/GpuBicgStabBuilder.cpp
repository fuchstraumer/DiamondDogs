#include "GpuBicgStabBuilder.hpp"
#include "GpuMgCycleBuilder.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "SequenceBuilder.hpp"
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace planet::solver
{
namespace
{
    [[nodiscard]] loom::PassKey MakePassKey(loom::GraphBuilder& graph,
                                            std::string_view key_prefix,
                                            std::string_view suffix);
}

void BuildGpuBicgInitGroup(loom::GraphBuilder& graph,
                           loom::SequenceBuilder& seq,
                           const GpuSolverConfig& config,
                           const GpuSolverHooks& hooks,
                           const GpuBicgBuffers& buffers,
                           const GpuBicgGroupKeys& groups)
{
    loom::PassGroupScope scope = seq.OpenGroup(groups.InitGroup);

    if (hooks.SetLevel != nullptr)
    {
        hooks.SetLevel(hooks.UserData, seq, 0);
    }

    const int32_t cellCount = config.LevelCells[0];
    const std::string initPrefix = std::format("{}BicgInit", groups.KeyPrefix);

    hooks.EmitInitResidual(hooks.UserData, graph, seq, initPrefix, buffers.B, buffers.X, buffers.R);
    hooks.EmitVecCopy(hooks.UserData,
                      seq,
                      MakePassKey(graph, groups.KeyPrefix, "BicgInitR0"),
                      buffers.R,
                      buffers.R0,
                      cellCount);
    hooks.EmitVecZero(hooks.UserData,
                      seq,
                      MakePassKey(graph, groups.KeyPrefix, "BicgInitZeroP"),
                      buffers.P,
                      cellCount);
    hooks.EmitVecZero(hooks.UserData,
                      seq,
                      MakePassKey(graph, groups.KeyPrefix, "BicgInitZeroV"),
                      buffers.V,
                      cellCount);
    hooks.EmitBicgScalars(hooks.UserData,
                          seq,
                          MakePassKey(graph, groups.KeyPrefix, "BicgInitScalars"),
                          k_BicgModeInit);
    hooks.EmitDotProduct(hooks.UserData,
                         seq,
                         MakePassKey(graph, groups.KeyPrefix, "BicgInitDotBBPartial"),
                         MakePassKey(graph, groups.KeyPrefix, "BicgInitDotBBFinish"),
                         buffers.B,
                         buffers.B,
                         k_BicgSlotBB);
    hooks.EmitDotProduct(hooks.UserData,
                         seq,
                         MakePassKey(graph, groups.KeyPrefix, "BicgInitDotRRPartial"),
                         MakePassKey(graph, groups.KeyPrefix, "BicgInitDotRRFinish"),
                         buffers.R,
                         buffers.R,
                         k_BicgSlotRR);

    if (hooks.EmitBicgUpdateXRDot2 != nullptr)
    {
        hooks.EmitBicgScalars(hooks.UserData,
                              seq,
                              MakePassKey(graph, groups.KeyPrefix, "BicgInitRhoNew"),
                              k_BicgModeCopyRRToRhoNew);
    }
}

void BuildGpuBicgIterGroup(loom::GraphBuilder& graph,
                           loom::SequenceBuilder& seq,
                           const GpuSolverConfig& config,
                           const GpuSolverHooks& hooks,
                           const GpuBicgBuffers& buffers,
                           const GpuBicgGroupKeys& groups)
{
    loom::PassGroupScope scope = seq.OpenGroup(groups.IterGroup);

    if (hooks.SetLevel != nullptr)
    {
        hooks.SetLevel(hooks.UserData, seq, 0);
    }

    const int32_t cellCount = config.LevelCells[0];

    if (hooks.EmitBicgUpdateXRDot2 == nullptr)
    {
        hooks.EmitDotProduct(hooks.UserData,
                             seq,
                             MakePassKey(graph, groups.KeyPrefix, "BicgDotR0RPartial"),
                             MakePassKey(graph, groups.KeyPrefix, "BicgDotR0RFinish"),
                             buffers.R0,
                             buffers.R,
                             k_BicgSlotRhoNew);
    }

    hooks.EmitBicgScalars(hooks.UserData,
                          seq,
                          MakePassKey(graph, groups.KeyPrefix, "BicgBeta"),
                          k_BicgModeBetaRho);

    if (hooks.EmitBicgUpdatePToMgB != nullptr)
    {
        hooks.EmitBicgUpdatePToMgB(hooks.UserData,
                                   seq,
                                   MakePassKey(graph, groups.KeyPrefix, "BicgUpdatePToMgB"),
                                   buffers.TopMgB);
    }
    else
    {
        hooks.EmitBicgUpdateP(hooks.UserData, seq, MakePassKey(graph, groups.KeyPrefix, "BicgUpdateP"));
        hooks.EmitVecCopy(hooks.UserData,
                          seq,
                          MakePassKey(graph, groups.KeyPrefix, "BicgCopyPToB"),
                          buffers.P,
                          buffers.TopMgB,
                          cellCount);
    }

    BuildGpuMgCycle(graph, seq, config, hooks, groups.KeyPrefix, "VcA");

    if (hooks.EmitApplyDot1 != nullptr)
    {
        hooks.EmitApplyDot1(hooks.UserData,
                            graph,
                            seq,
                            std::format("{}BicgApplyPh", groups.KeyPrefix),
                            buffers.TopMgX,
                            buffers.V,
                            buffers.R0,
                            k_BicgSlotR0V);
    }
    else
    {
        hooks.EmitVecCopy(hooks.UserData,
                          seq,
                          MakePassKey(graph, groups.KeyPrefix, "BicgCopyXToPh"),
                          buffers.TopMgX,
                          buffers.Ph,
                          cellCount);
        hooks.EmitApplyOp(hooks.UserData,
                          graph,
                          seq,
                          std::format("{}BicgApplyPh", groups.KeyPrefix),
                          buffers.Ph,
                          buffers.V);
        hooks.EmitDotProduct(hooks.UserData,
                             seq,
                             MakePassKey(graph, groups.KeyPrefix, "BicgDotR0VPartial"),
                             MakePassKey(graph, groups.KeyPrefix, "BicgDotR0VFinish"),
                             buffers.R0,
                             buffers.V,
                             k_BicgSlotR0V);
    }

    hooks.EmitBicgScalars(hooks.UserData,
                          seq,
                          MakePassKey(graph, groups.KeyPrefix, "BicgAlpha"),
                          k_BicgModeAlpha);

    if (hooks.EmitBicgUpdateSToMgB != nullptr)
    {
        hooks.EmitBicgUpdateSToMgB(hooks.UserData,
                                   seq,
                                   MakePassKey(graph, groups.KeyPrefix, "BicgUpdateSToMgB"),
                                   buffers.TopMgB);
    }
    else
    {
        hooks.EmitBicgUpdateS(hooks.UserData, seq, MakePassKey(graph, groups.KeyPrefix, "BicgUpdateS"));
        hooks.EmitVecCopy(hooks.UserData,
                          seq,
                          MakePassKey(graph, groups.KeyPrefix, "BicgCopySToB"),
                          buffers.S,
                          buffers.TopMgB,
                          cellCount);
    }

    BuildGpuMgCycle(graph, seq, config, hooks, groups.KeyPrefix, "VcB");

    if (hooks.EmitApplyDot2 != nullptr)
    {
        hooks.EmitApplyDot2(hooks.UserData,
                            graph,
                            seq,
                            std::format("{}BicgApplySh", groups.KeyPrefix),
                            buffers.TopMgX,
                            buffers.T,
                            buffers.S,
                            k_BicgSlotTS,
                            k_BicgSlotTT);
    }
    else
    {
        hooks.EmitVecCopy(hooks.UserData,
                          seq,
                          MakePassKey(graph, groups.KeyPrefix, "BicgCopyXToSh"),
                          buffers.TopMgX,
                          buffers.Sh,
                          cellCount);
        hooks.EmitApplyOp(hooks.UserData,
                          graph,
                          seq,
                          std::format("{}BicgApplySh", groups.KeyPrefix),
                          buffers.Sh,
                          buffers.T);
        hooks.EmitDotProduct(hooks.UserData,
                             seq,
                             MakePassKey(graph, groups.KeyPrefix, "BicgDotTSPartial"),
                             MakePassKey(graph, groups.KeyPrefix, "BicgDotTSFinish"),
                             buffers.T,
                             buffers.S,
                             k_BicgSlotTS);
        hooks.EmitDotProduct(hooks.UserData,
                             seq,
                             MakePassKey(graph, groups.KeyPrefix, "BicgDotTTPartial"),
                             MakePassKey(graph, groups.KeyPrefix, "BicgDotTTFinish"),
                             buffers.T,
                             buffers.T,
                             k_BicgSlotTT);
    }

    hooks.EmitBicgScalars(hooks.UserData,
                          seq,
                          MakePassKey(graph, groups.KeyPrefix, "BicgOmega"),
                          k_BicgModeOmega);

    if (hooks.EmitBicgUpdateXRDot2 != nullptr)
    {
        hooks.EmitBicgUpdateXRDot2(hooks.UserData,
                                   graph,
                                   seq,
                                   std::format("{}BicgUpdateXR", groups.KeyPrefix),
                                   k_BicgSlotRR,
                                   k_BicgSlotRhoNew);
    }
    else
    {
        hooks.EmitBicgUpdateXR(hooks.UserData, seq, MakePassKey(graph, groups.KeyPrefix, "BicgUpdateXR"));
        hooks.EmitDotProduct(hooks.UserData,
                             seq,
                             MakePassKey(graph, groups.KeyPrefix, "BicgDotRRPartial"),
                             MakePassKey(graph, groups.KeyPrefix, "BicgDotRRFinish"),
                             buffers.R,
                             buffers.R,
                             k_BicgSlotRR);
    }
}

void BuildGpuBicgRefineGroups(loom::GraphBuilder& graph,
                              loom::SequenceBuilder& seq,
                              const GpuSolverHooks& hooks,
                              const GpuBicgGroupKeys& groups)
{
    if (groups.RefineInitGroup.has_value() && hooks.EmitRefineResidual != nullptr)
    {
        loom::PassGroupScope scope = seq.OpenGroup(*groups.RefineInitGroup);

        if (hooks.SetLevel != nullptr)
        {
            hooks.SetLevel(hooks.UserData, seq, 0);
        }

        hooks.EmitRefineResidual(hooks.UserData, graph, seq, std::format("{}BicgRefineInit", groups.KeyPrefix));
    }

    if (groups.RefineAccumGroup.has_value() && hooks.EmitRefineAccumulate != nullptr)
    {
        loom::PassGroupScope scope = seq.OpenGroup(*groups.RefineAccumGroup);

        if (hooks.SetLevel != nullptr)
        {
            hooks.SetLevel(hooks.UserData, seq, 0);
        }

        hooks.EmitRefineAccumulate(hooks.UserData, graph, seq, std::format("{}BicgRefineAccum", groups.KeyPrefix));
    }
}

void BuildGpuBicgPassGroups(loom::GraphBuilder& graph,
                            loom::SequenceBuilder& seq,
                            const GpuSolverConfig& config,
                            const GpuSolverHooks& hooks,
                            const GpuBicgBuffers& buffers,
                            const GpuBicgGroupKeys& groups)
{
    BuildGpuBicgInitGroup(graph, seq, config, hooks, buffers, groups);
    BuildGpuBicgIterGroup(graph, seq, config, hooks, buffers, groups);
    BuildGpuBicgRefineGroups(graph, seq, hooks, groups);
}

namespace
{
    loom::PassKey MakePassKey(loom::GraphBuilder& graph,
                              std::string_view key_prefix,
                              std::string_view suffix)
    {
        const std::string fullName = std::format("{}{}", key_prefix, suffix);
        return loom::PassKey::FromName(graph, fullName);
    }
}
}
