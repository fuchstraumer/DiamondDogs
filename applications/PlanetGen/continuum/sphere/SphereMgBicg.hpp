#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_MG_BICG_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_MG_BICG_HPP

#include "GpuSolverTypes.hpp"
#include "SphereGraphCommon.hpp"
#include "LoomKeys.hpp"
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace loom
{
    class GraphBuilder;
    class SequenceBuilder;
    class DispatchBuilder;
}

namespace continuum::sphere
{
    struct GraphConfig;
    struct MgLevelKeys;
    struct DumpBuffer;
}

namespace continuum::sphere::detail
{
    struct MgBuildContext
    {
        loom::GraphBuilder& Graph;
        const GraphConfig& Cfg;
        loom::SequenceBuilder& Seq;
        std::span<const MgLevelKeys> LevelKeys;
        std::span<const loom::ResourceKey<loom::Buffer>> DebugKeys;

        [[nodiscard]] int32_t CellsOf(int32_t level) const
        {
            return Cfg.LevelCells[static_cast<size_t>(level)];
        }

        [[nodiscard]] int32_t EdgesOf(int32_t level) const
        {
            return Cfg.LevelEdges[static_cast<size_t>(level)];
        }

        [[nodiscard]] const MgLevelKeys& Level(int32_t level) const
        {
            return LevelKeys[static_cast<size_t>(level)];
        }

        void SetLevel(int32_t level) const
        {
            Seq.SetBindPrefix(Level(level).Prefix);
        }

        [[nodiscard]] loom::ResourceKey<loom::Buffer> RuntimeBufferKey(const std::string& name) const
        {
            return loom::ResourceKey<loom::Buffer>::FromName(Graph, name);
        }

        [[nodiscard]] loom::PassKey RuntimePassKey(const std::string& name) const
        {
            return loom::PassKey::FromName(Graph, name);
        }
    };

    // Resource setup (SphereMgSetup.cpp)
    void ImportAndDeclareMgBicgBuffers(loom::GraphBuilder& graph,
                                       const GraphConfig& cfg,
                                       const GraphBufferSizes& sizes,
                                       std::vector<MgLevelKeys>& out_level_keys,
                                       std::vector<DumpBuffer>& out_debug_dumps,
                                       std::vector<loom::ResourceKey<loom::Buffer>>& out_debug_keys);

    // MgSetupGroup (SphereMgSetup.cpp)
    void BuildMgSetupGroup(const MgBuildContext& ctx);

    // Shared MG/vector primitives & V-cycle (SphereMgCycle.cpp)
    void BindOtherLevel(const MgBuildContext& ctx,
                        loom::DispatchBuilder& pass,
                        std::span<const std::string_view> names,
                        std::string_view side,
                        const MgLevelKeys& level);
    void AddTractionsOf(const MgBuildContext& ctx,
                        loom::PassKey grad_key,
                        loom::PassKey traction_key,
                        loom::ResourceKey<loom::Buffer> vec);
    void AddVecCopy(const MgBuildContext& ctx,
                    loom::PassKey pass_key,
                    loom::ResourceKey<loom::Buffer> src,
                    loom::ResourceKey<loom::Buffer> dst,
                    int32_t cells);
    void AddMgZero(const MgBuildContext& ctx,
                   loom::PassKey pass_key,
                   loom::ResourceKey<loom::Buffer> vec);
    void AddApplyOp(const MgBuildContext& ctx,
                    loom::PassKey grad_key,
                    loom::PassKey traction_key,
                    loom::PassKey apply_key,
                    loom::ResourceKey<loom::Buffer> x,
                    loom::ResourceKey<loom::Buffer> y);
    void AddDotProduct(const MgBuildContext& ctx,
                       loom::PassKey partial_key,
                       loom::PassKey finish_key,
                       loom::ResourceKey<loom::Buffer> a,
                       loom::ResourceKey<loom::Buffer> b,
                       uint32_t slot);
    void AddBicgScalars(const MgBuildContext& ctx,
                        loom::PassKey pass_key,
                        uint32_t mode);
    [[nodiscard]] planet::solver::GpuSolverConfig MakeContinuumSolverConfig(const GraphConfig& cfg);
    [[nodiscard]] planet::solver::GpuSolverHooks MakeContinuumSolverHooks(const MgBuildContext& ctx);
    void AddVCycle(const MgBuildContext& ctx, std::string_view tag);

    // BiCGStab orchestrator (SphereMgBicg.cpp)
    void BuildMultipassBiCGPassGroups(loom::GraphBuilder& graph,
                                      const GraphConfig& cfg,
                                      loom::SequenceBuilder& seq,
                                      std::span<const MgLevelKeys> level_keys,
                                      std::span<const loom::ResourceKey<loom::Buffer>> debug_keys);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_MG_BICG_HPP
