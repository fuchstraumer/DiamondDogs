#include "CdlodLoom.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "OceanFft.host.hpp"
#include "PassBuilders.hpp"
#include "SequenceBuilder.hpp"
#include <cstdint>

namespace ocean
{
    namespace
    {
        namespace host = ocean_fft_shaders::Quadtree;
        inline constexpr loom::AnchorKey CdlodAnchor{ "Cdlod.Done" };
        inline constexpr loom::SequenceKey CdlodSequence{ "Cdlod.Sequence" };
        inline constexpr loom::PassKey CdlodTopLevels{ "Cdlod.TopLevels" };
        inline constexpr loom::PassKey CdlodSubtrees{ "Cdlod.Subtrees" };
        inline constexpr loom::PassKey CdlodWriteArgs{ "Cdlod.BuildArgs" };
        inline constexpr loom::ResourceKey<loom::Buffer> CdlodSubtreeRoots{ "Cdlod.SubtreeRoots" };
        inline constexpr loom::ResourceKey<loom::Buffer> CdlodSubtreeArgs{ "Cdlod.SubtreeDispatchArgs" };
        inline constexpr loom::ResourceKey<loom::Buffer> CdlodNodeCounts{ "Cdlod.NodeCounts" };

        // toggles to select what variants to pin.
        inline CdlodWaveOps WaveOps{ CdlodWaveOps::Invalid };
        inline CdlodMeshShaders MeshShaders{ CdlodMeshShaders::Invalid };

        constexpr loom::BufferDeclaration FrameBuffer(loom::ResourceKey<loom::Buffer> key) noexcept
        {
            return loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Frame,
                .Size = loom::SizeSource::Derived(),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            };
        }
    }

    void QuadtreeCDLOD::Configure(CdlodWaveOps wave_ops, CdlodMeshShaders mesh_shaders)
    {
        WaveOps = wave_ops;
        MeshShaders = mesh_shaders;
    }

    void QuadtreeCDLOD::Declare(loom::GraphBuilder& graph, const CdlodDeclaration& declaration)
    {
        graph.Pin("QUADTREE_USE_WAVE_OPS", loom::AxisValue::Boolean(WaveOps == CdlodWaveOps::True));
        graph.Pin("QUADTREE_USE_MESH_SHADERS", loom::AxisValue::Boolean(MeshShaders == CdlodMeshShaders::True));

        graph.Declare(FrameBuffer(CdlodSubtreeRoots));
        graph.Declare(FrameBuffer(CdlodSubtreeArgs));
        graph.Declare(FrameBuffer(CdlodNodeCounts));

        const auto quadtreeSequence = [&declaration](loom::SequenceBuilder& seq)
        {
            seq.SetBindPrefix("Cdlod.");

            const auto topLevelsBuilder = [&declaration](loom::DispatchBuilder& pass)
            {
                namespace ep = host::QuadtreeTopLevelCS;
                pass.Shader("Quadtree", "QuadtreeTopLevelCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(host::QuadtreeParams, declaration.QuadtreeParams);
                pass.Bind(host::SelectedPatches, declaration.SelectedPatches, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(256, 1, 1);
            };

            seq.AddDispatch(CdlodTopLevels,
                            loom::RunPolicy::EveryFrame,
                            loom::QueueAffinity::Graphics,
                            topLevelsBuilder);

            const auto subtreeBuilder = [&declaration](loom::DispatchBuilder& pass)
            {
                namespace ep = host::QuadtreeSubtreesCS;
                pass.Shader("Quadtree", "QuadtreeSubtreesCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(host::QuadtreeParams, declaration.QuadtreeParams);
                pass.Bind(host::SelectedPatches, declaration.SelectedPatches, loom::AccessModifier::WriteOnly);
                pass.DispatchIndirect(CdlodSubtreeArgs);
            };

            seq.AddDispatch(CdlodSubtrees,
                            loom::RunPolicy::EveryFrame,
                            loom::QueueAffinity::Graphics,
                            subtreeBuilder);

            const auto indirectArgsBuilder = [&declaration](loom::DispatchBuilder& pass)
            {
                namespace ep = host::QuadtreeBuildArgsCS;
                pass.Shader("Quadtree", "QuadtreeBuildArgsCS");
                pass.BindByName(ep::Bindings);
                pass.Bind(host::QuadtreeParams, declaration.QuadtreeParams);

                if (MeshShaders == CdlodMeshShaders::True)
                {
                    pass.Bind(host::IndirectTaskArgs,
                              declaration.IndirectDrawArgs,
                              loom::AccessModifier::WriteOnly);
                }
                else
                {
                    pass.Bind(host::IndirectDrawIndexedArgs,
                              declaration.IndirectDrawArgs,
                              loom::AccessModifier::WriteOnly);
                }

                pass.DispatchThreads(1, 1, 1);
            };

            seq.AddDispatch(CdlodWriteArgs,
                            loom::RunPolicy::EveryFrame,
                            loom::QueueAffinity::Graphics,
                            indirectArgsBuilder);

            seq.ExposeAnchor(CdlodAnchor);
        };

        graph.AddSequence(CdlodSequence, quadtreeSequence);
    }

    loom::AnchorKey QuadtreeCDLOD::GetAnchor() noexcept
    {
        return CdlodAnchor;
    }
}
