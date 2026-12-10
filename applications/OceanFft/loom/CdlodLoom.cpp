#include "CdlodLoom.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "OceanFft.host.hpp"
#include "PassBuilders.hpp"
#include "PathListBuilder.hpp"
#include "SequenceBuilder.hpp"
#include <cstdint>

namespace ocean
{
    namespace
    {
        namespace host = ocean_fft_shaders::Quadtree;

        constexpr loom::AnchorKey CdlodAnchor{ "Cdlod.Done" };
        constexpr loom::SequenceKey CdlodSequence{ "Cdlod.Sequence" };
        constexpr loom::PassKey CdlodTopLevels{ "Cdlod.TopLevels" };
        constexpr loom::PassKey CdlodSubtrees{ "Cdlod.Subtrees" };
        constexpr loom::PassKey CdlodWriteArgs{ "Cdlod.BuildArgs" };
        constexpr loom::ResourceKey<loom::Buffer> CdlodSubtreeRoots{ "Cdlod.SubtreeRoots" };
        constexpr loom::ResourceKey<loom::Buffer> CdlodSubtreeArgs{ "Cdlod.SubtreeDispatchArgs" };
        constexpr loom::ResourceKey<loom::Buffer> CdlodNodeCounts{ "Cdlod.NodeCounts" };

        [[nodiscard]] constexpr loom::BufferDeclaration FrameBuffer(loom::ResourceKey<loom::Buffer> key) noexcept;
    }

    void QuadtreeCDLOD::DeclareSelection(loom::GraphBuilder& graph, const CdlodDeclaration& declaration)
    {
        if (declaration.WaveOps != CdlodWaveOps::Auto)
        {
            graph.Pin("QUADTREE_USE_WAVE_OPS", loom::AxisValue::Boolean(declaration.WaveOps == CdlodWaveOps::Enabled));
        }

        graph.Declare(FrameBuffer(CdlodSubtreeRoots));
        graph.Declare(FrameBuffer(CdlodSubtreeArgs));
        graph.Declare(FrameBuffer(CdlodNodeCounts));

        const auto quadtreeSequence = [&declaration](loom::SequenceBuilder& seq)
        {
            const auto topLevelsBuilder = [&declaration](loom::DispatchBuilder& pass)
            {
                namespace ep = host::QuadtreeTopLevelCS;
                pass.Shader("Quadtree", "QuadtreeTopLevelCS");
                pass.Pin("QUADTREE_USE_MESH_SHADERS", loom::AxisValue::Boolean(false));
                pass.Bind(ep::QuadtreeParams, declaration.QuadtreeParams);
                pass.Bind(ep::SubtreeRoots, CdlodSubtreeRoots, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::IndirectDispatchArgs, CdlodSubtreeArgs, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::NodeCounts, CdlodNodeCounts, loom::AccessModifier::WriteOnly);
                pass.Bind(ep::SelectedPatches, declaration.SelectedPatches, loom::AccessModifier::WriteOnly);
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
                pass.Pin("QUADTREE_USE_MESH_SHADERS", loom::AxisValue::Boolean(false));
                pass.Bind(ep::QuadtreeParams, declaration.QuadtreeParams);
                pass.Bind(ep::SubtreeRoots, CdlodSubtreeRoots, loom::AccessModifier::ReadOnly);
                pass.Bind(ep::NodeCounts, CdlodNodeCounts);
                pass.Bind(ep::SelectedPatches, declaration.SelectedPatches, loom::AccessModifier::WriteOnly);
                pass.DispatchIndirect(CdlodSubtreeArgs);
            };

            seq.AddDispatch(CdlodSubtrees,
                            loom::RunPolicy::EveryFrame,
                            loom::QueueAffinity::Graphics,
                            subtreeBuilder);

            seq.ExposeAnchor(CdlodAnchor);
        };

        graph.AddSequence(CdlodSequence, quadtreeSequence);
    }

    void QuadtreeCDLOD::AddBuildArgs(loom::PathBuilder& path,
                                     loom::ResourceKey<loom::Buffer> quadtree_params,
                                     loom::ResourceKey<loom::Buffer> indirect_args,
                                     CdlodIndirectMode mode)
    {
        const bool useMeshShaders = (mode == CdlodIndirectMode::MeshTask);

        const auto indirectArgsBuilder = [quadtree_params, indirect_args, useMeshShaders](loom::DispatchBuilder& pass)
        {
            namespace ep = host::QuadtreeBuildArgsCS;
            pass.Shader("Quadtree", "QuadtreeBuildArgsCS");
            pass.Pin("QUADTREE_USE_MESH_SHADERS", loom::AxisValue::Boolean(useMeshShaders));
            pass.Bind(ep::QuadtreeParams, quadtree_params);
            pass.Bind(ep::NodeCounts, CdlodNodeCounts, loom::AccessModifier::ReadOnly);

            if (useMeshShaders)
            {
                pass.Bind(ep::SomeVariants::IndirectTaskArgs, indirect_args, loom::AccessModifier::WriteOnly);
            }
            else
            {
                pass.Bind(ep::SomeVariants::IndirectDrawIndexedArgs, indirect_args, loom::AccessModifier::WriteOnly);
            }

            pass.DispatchThreads(1, 1, 1);
        };

        path.AddDispatch(CdlodWriteArgs,
                         loom::RunPolicy::EveryFrame,
                         loom::QueueAffinity::Graphics,
                         indirectArgsBuilder);
    }

    loom::ResourceKey<loom::Buffer> QuadtreeCDLOD::NodeCountsKey() noexcept
    {
        return CdlodNodeCounts;
    }

    loom::AnchorKey QuadtreeCDLOD::GetAnchor() noexcept
    {
        return CdlodAnchor;
    }

    namespace
    {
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
}
