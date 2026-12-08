#include "CdlodLoom.hpp"
#include "Declarations.hpp"
#include "Iteration.hpp"
#include "LoomKeys.hpp"
#include "GraphBuilder.hpp"
#include "OceanFft.host.hpp"
#include "PassBuilders.hpp"
#include "SequenceBuilder.hpp"
#include <algorithm>
#include <cstdint>

namespace ocean
{
    namespace
    {
        constexpr ocean_fft_shaders::CookProfile Profile = ocean_fft_shaders::CookProfile::Spirv;
        namespace host = ocean_fft_shaders::Quadtree;
        inline constexpr loom::AnchorKey CdlodAnchor{ "Cdlod.Done" };
        inline constexpr loom::SequenceKey CdlodSequence{ "Cdlod.Sequence" };
        inline constexpr loom::PassKey CdlodUpdate{ "Cdlod.Update" };
        inline constexpr loom::PassKey CdlodWriteArgs{ "Cdlod.WriteArgs" };
        inline constexpr loom::ResourceKey<loom::Buffer> CdlodNodes{"Cdlod.Nodes"};
        inline constexpr loom::ResourceKey<loom::Buffer> CdlodNodeCounts{"Cdlod.NodeCounts"};

        // toggles to select what variants to pin.
        inline CdlodWaveOps WaveOps{ CdlodWaveOps::Invalid };
        inline CdlodMeshShaders MeshShaders{ CdlodMeshShaders::Invalid };

        struct QuadtreeUpdateParams
        {
            uint32_t CurrentLevel;
        };
    }

    constexpr loom::BufferDeclaration NodesDeclaration(const CdlodSettings& settings) noexcept
    {
        return loom::BufferDeclaration
        {
            .Key = CdlodNodes,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(settings.MaxNodes * sizeof(uint32_t)),
        }
    }

    void QuadtreeCDLOD::Configure(CdlodWaveOps wave_ops, CdlodMeshShaders mesh_shaders)
    {
        WaveOps = wave_ops;
        MeshShaders = mesh_shaders;
    }

    void QuadtreeCDLOD::Declare(loom::GraphBuilder& graph, const CdlodDeclaration &declaration)
    {
        graph.Pin("QUADTREE_USE_WAVE_OPS", loom::AxisValue::Boolean(WaveOps == CdlodWaveOps::True));
        graph.Pin("QUADTREE_USE_MESH_SHADERS", loom::AxisValue::Boolean(MeshShaders == CdlodMeshShaders::True));


        const auto quadtreeSequence = [&](loom::SequenceBuilder& seq)
        {

            loom::PingPong<loom::Buffer> nodes = graph.DeclarePingPong(NodesDeclaration());
            const auto buildLevel = [&declaration, &nodes](loom::DispatchBuilder& pass, const loom::Iteration& iter)
            {
                namespace ep = host::QuadtreeUpdateCS;
                pass.Shader("Quadtree", "QuadtreeUpdateCS");
                pass.Bind(ep::QuadtreeParams, declaration.QuadtreeParams);
                pass.Bind(ep::PrevNodes, nodes.Read(iter), loom::AccessModifier::ReadOnly);
                pass.Bind(ep::CurrNodes, nodes.Write(iter), loom::AccessModifier::WriteOnly);
                pass.Bind(ep::NodeCounts, CdlodNodeCounts);
                pass.Bind(ep::SelectedPatches, declaration.SelectedPatches, loom::AccessModifier::WriteOnly);
                pass.StaticParams(QuadtreeUpdateParams{ .CurrentLevel = iter.Index });
                const int32_t maxNodesAtLevel = std::min(static_cast<int32_t>(1u << (2 * iter.Index)),
                                                         static_cast<int32_t>(declaration.Settings.MaxNodes));
                pass.DispatchThreads(maxNodesAtLevel, 1, 1);
            };

            seq.AddIterated(CdlodUpdate,
                            declaration.Settings.MaxLevel + 1u,
                            loom::RunPolicy::EveryFrame,
                            loom::QueueAffinity::Graphics,
                            buildLevel);
            
            const auto indirectArgs = [&declaration, &nodes](loom::DispatchBuilder& pass)
            {
                namespace ep = host::QuadtreeBuildIndirectArgsCS;
                pass.Shader("Quadtree", "QuadtreeBuildIndirectArgsCS");
                pass.Bind(ep::CurrNodes, nodes.Last());
                pass.Bind(ep::NodeCounts, CdlodNodeCounts);
                pass.Bind(ep::QuadtreeParams, declaration.QuadtreeParams);
                pass.DispatchThreads(1, 1, 1);
            };

            seq.AddDispatch(CdlodWriteArgs,
                            loom::RunPolicy::EveryFrame,
                            loom::QueueAffinity::Graphics,
                            indirectArgs);
                
            seq.ExposeAnchor(CdlodAnchor);
        };

        graph.AddSequence(CdlodSequence, quadtreeSequence);

    }

}
