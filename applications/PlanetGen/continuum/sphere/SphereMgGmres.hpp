#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_MG_GMRES_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_MG_GMRES_HPP

#include "GpuSolverTypes.hpp"
#include "SphereGraphCommon.hpp"
#include "LoomKeys.hpp"
#include <array>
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

namespace continuum::sphere
{
    struct GmresCalls
    {
        void* UserData;

        // Fires `group` and waits until it is submitted. Returns false on failure.
        bool (*TickGroup)(void* user_data, loom::PassGroupKey group);

        // Reads the first dst.size() numbers of the GmresScalars buffer. Returns false on failure.
        bool (*ReadScalars)(void* user_data, std::span<float> dst);

        // May be nullptr. Called after the start (step 0) and after each step, which then runs alone.
        bool (*OnStep)(void* user_data, int32_t step);
    };

    struct GmresStats
    {
        int32_t Steps;
        double InitRelResidual;
        double TrueRelResidual;
        // the largest true residual that counts as solved: the tolerance and what rounding alone makes
        double AllowedRelResidual;
        // Powers over all cells: of all pushes (mantle, weight, slabs), of the drag, what the forces in the sheet take, what
        // its strain turns into heat, and of the mantle's push alone. The third and the fourth must be equal, or the matrix
        // makes or loses energy.
        std::array<double, 5> Powers;
    };

    /** Solves for the velocity of this step. `expected_steps` is a guess that changes the time and never the result.
     * Returns false only when the GPU work fails: the caller checks the residual. */
    [[nodiscard]] bool SolveVelocity(const GmresCalls& calls, int32_t expected_steps, GmresStats& out_stats);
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
    void ImportAndDeclareSolverBuffers(loom::GraphBuilder& graph,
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
    // The passes that OperatorAt needs before it reads `vec`
    void AddForcesOf(const MgBuildContext& ctx,
                        loom::PassKey grad_key,
                        loom::PassKey traction_key,
                        loom::ResourceKey<loom::Buffer> vec);
    void AddVecCopy(const MgBuildContext& ctx,
                    loom::PassKey pass_key,
                    loom::ResourceKey<loom::Buffer> src,
                    loom::ResourceKey<loom::Buffer> dst,
                    int32_t cells);
    [[nodiscard]] planet::solver::GpuSolverConfig MakeContinuumSolverConfig(const GraphConfig& cfg);
    [[nodiscard]] planet::solver::GpuSolverHooks MakeContinuumSolverHooks(const MgBuildContext& ctx);

    // The start, one step and the end of GMRES (SphereMgGmres.cpp)
    void BuildSolverPassGroups(loom::GraphBuilder& graph,
                               const GraphConfig& cfg,
                               loom::SequenceBuilder& seq,
                               std::span<const MgLevelKeys> level_keys,
                               std::span<const loom::ResourceKey<loom::Buffer>> debug_keys);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_MG_GMRES_HPP
