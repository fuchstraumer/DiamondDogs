#include "GpuMgCycleBuilder.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "SequenceBuilder.hpp"
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace planet::solver
{
namespace
{
    void EmitDebugCopyIfEnabled(const GpuSolverHooks& hooks,
                                loom::GraphBuilder& graph,
                                loom::SequenceBuilder& seq,
                                std::string_view tag,
                                int32_t level,
                                GpuMgDebugPoint point);
    void EmitResidualAndRestrict(loom::GraphBuilder& graph,
                                 loom::SequenceBuilder& seq,
                                 const GpuSolverHooks& hooks,
                                 const std::string& pass_prefix,
                                 std::string_view tag,
                                 int32_t level,
                                 bool emit_debug_copies);
    void EmitLevelCycle(loom::GraphBuilder& graph,
                        loom::SequenceBuilder& seq,
                        const GpuSolverConfig& config,
                        const GpuSolverHooks& hooks,
                        std::string_view key_prefix,
                        std::string_view tag,
                        int32_t level,
                        std::vector<int32_t>& level_visits);
}

void BuildGpuMgCycle(loom::GraphBuilder& graph,
                     loom::SequenceBuilder& seq,
                     const GpuSolverConfig& config,
                     const GpuSolverHooks& hooks,
                     std::string_view key_prefix,
                     std::string_view tag)
{
    if (config.LevelCount <= 0)
    {
        return;
    }

    std::vector<int32_t> levelVisits(static_cast<size_t>(config.LevelCount), 0);
    EmitLevelCycle(graph, seq, config, hooks, key_prefix, tag, 0, levelVisits);

    if (hooks.SetLevel != nullptr)
    {
        hooks.SetLevel(hooks.UserData, seq, 0);
    }
}

namespace
{
    void EmitDebugCopyIfEnabled(const GpuSolverHooks& hooks,
                                loom::GraphBuilder& graph,
                                loom::SequenceBuilder& seq,
                                std::string_view tag,
                                int32_t level,
                                GpuMgDebugPoint point)
    {
        if (hooks.EmitMgDebugCopy != nullptr)
        {
            hooks.EmitMgDebugCopy(hooks.UserData, graph, seq, tag, level, point);
        }
    }

    void EmitResidualAndRestrict(loom::GraphBuilder& graph,
                                 loom::SequenceBuilder& seq,
                                 const GpuSolverHooks& hooks,
                                 const std::string& pass_prefix,
                                 std::string_view tag,
                                 int32_t level,
                                 bool emit_debug_copies)
    {
        if (hooks.EmitMgResidual != nullptr)
        {
            hooks.EmitMgResidual(hooks.UserData, graph, seq, pass_prefix, level);
        }

        if (emit_debug_copies)
        {
            EmitDebugCopyIfEnabled(hooks, graph, seq, tag, level, GpuMgDebugPoint::AfterResidualR);
        }

        if (hooks.SetLevel != nullptr)
        {
            hooks.SetLevel(hooks.UserData, seq, level + 1);
        }

        const loom::PassKey restrictKey = loom::PassKey::FromName(graph, pass_prefix + "Restrict");
        hooks.EmitMgRestrict(hooks.UserData, seq, restrictKey, level, level + 1);

        if (emit_debug_copies)
        {
            EmitDebugCopyIfEnabled(hooks, graph, seq, tag, level, GpuMgDebugPoint::AfterRestrictCoarseB);
        }
    }

    void EmitLevelCycle(loom::GraphBuilder& graph,
                        loom::SequenceBuilder& seq,
                        const GpuSolverConfig& config,
                        const GpuSolverHooks& hooks,
                        std::string_view key_prefix,
                        std::string_view tag,
                        int32_t level,
                        std::vector<int32_t>& level_visits)
    {
        const size_t levelIndex = static_cast<size_t>(level);
        const int32_t visit = level_visits[levelIndex];
        level_visits[levelIndex] = visit + 1;

        const std::string at = (visit == 0)
            ? std::format("{}{}L{}", key_prefix, tag, level)
            : std::format("{}{}L{}V{}", key_prefix, tag, level, visit);

        if (hooks.SetLevel != nullptr)
        {
            hooks.SetLevel(hooks.UserData, seq, level);
        }

        if (level + 1 == config.LevelCount)
        {
            const loom::PassKey directKey = loom::PassKey::FromName(graph, at + "Direct");
            hooks.EmitMgCoarsestSolve(hooks.UserData, seq, directKey, level);
            return;
        }

        const bool firstVisit = (visit == 0);

        if (firstVisit)
        {
            EmitDebugCopyIfEnabled(hooks, graph, seq, tag, level, GpuMgDebugPoint::InB);
        }

        const loom::PassKey zeroKey = loom::PassKey::FromName(graph, at + "Zero");
        hooks.EmitMgZeroX(hooks.UserData, seq, zeroKey, level);

        if (firstVisit)
        {
            EmitDebugCopyIfEnabled(hooks, graph, seq, tag, level, GpuMgDebugPoint::AfterZeroX);
        }

        if (config.PreSweeps > 0)
        {
            const loom::PassKey preKey = loom::PassKey::FromName(graph, at + "Pre");
            hooks.EmitMgPreSmooth(hooks.UserData, seq, preKey, level, config.PreSweeps);
        }

        if (firstVisit)
        {
            EmitDebugCopyIfEnabled(hooks, graph, seq, tag, level, GpuMgDebugPoint::AfterPreX);
            EmitDebugCopyIfEnabled(hooks, graph, seq, tag, level, GpuMgDebugPoint::AfterPreR);
        }

        EmitResidualAndRestrict(graph, seq, hooks, at, tag, level, firstVisit);

        EmitLevelCycle(graph, seq, config, hooks, key_prefix, tag, level + 1, level_visits);

        if (hooks.SetLevel != nullptr)
        {
            hooks.SetLevel(hooks.UserData, seq, level);
        }

        const loom::PassKey prolongKey = loom::PassKey::FromName(graph, at + "Prolong");
        hooks.EmitMgProlongAdd(hooks.UserData, seq, prolongKey, level, level + 1);

        const bool runSecondCoarseVisit =
            (config.CycleKind == GpuCycleKind::WCycle)
            && (level >= config.WCycleStartLevel);

        if (runSecondCoarseVisit)
        {
            const std::string wPrefix = at + "W";
            EmitResidualAndRestrict(graph, seq, hooks, wPrefix, tag, level, false);

            EmitLevelCycle(graph, seq, config, hooks, key_prefix, tag, level + 1, level_visits);

            if (hooks.SetLevel != nullptr)
            {
                hooks.SetLevel(hooks.UserData, seq, level);
            }

            const loom::PassKey wProlongKey = loom::PassKey::FromName(graph, wPrefix + "Prolong");
            hooks.EmitMgProlongAdd(hooks.UserData, seq, wProlongKey, level, level + 1);
        }

        if (config.PostSweeps > 0)
        {
            const loom::PassKey postKey = loom::PassKey::FromName(graph, at + "Post");
            hooks.EmitMgPostSmooth(hooks.UserData, seq, postKey, level, config.PostSweeps);
        }
    }
}
}
