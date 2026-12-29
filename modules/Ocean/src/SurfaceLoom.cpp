#include "SurfaceLoom.hpp"
#include "CdlodLoom.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "Ocean.host.hpp"
#include "OceanTypes.hpp"
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "PathListBuilder.hpp"
#include "ResourceFlags.hpp"
#include <cstdint>

namespace ocean
{
    namespace
    {
        namespace host = ocean_shaders::OceanRender;
        using HostSurfaceVsParams =
            host::OceanSurfaceVS::Params<ocean_shaders::CookProfile::Spirv>;

        constexpr int64_t k_PatchGridQuads = 64;
        constexpr int64_t k_PatchGridVertices = (k_PatchGridQuads + 1) * (k_PatchGridQuads + 1);
        constexpr int64_t k_PatchGridIndices = k_PatchGridQuads * k_PatchGridQuads * 6;
        constexpr int64_t k_PatchVerticesBytes = k_PatchGridVertices * static_cast<int64_t>(sizeof(OceanPatchVertex));
        constexpr int64_t k_PatchIndicesBytes = k_PatchGridIndices * static_cast<int64_t>(sizeof(uint32_t));

        constexpr loom::ResourceKey<loom::Image> GBufferNormalSigma{ "Ocean.Surface.GBufferNormalSigma" };
        constexpr loom::ResourceKey<loom::Image> GBufferFoamSss{ "Ocean.Surface.GBufferFoamSss" };
        constexpr loom::ResourceKey<loom::Image> GBufferMotionFoam{ "Ocean.Surface.GBufferMotionFoam" };

        constexpr loom::ResourceKey<loom::Buffer> IndirectTaskArgs{ "Ocean.Surface.IndirectTaskArgs" };
        constexpr loom::ResourceKey<loom::Buffer> IndirectDrawIndexedArgs{ "Ocean.Surface.IndirectDrawIndexedArgs" };
        constexpr loom::ResourceKey<loom::Buffer> PatchVertices{ "Ocean.Surface.PatchVertices" };
        constexpr loom::ResourceKey<loom::Buffer> PatchIndices{ "Ocean.Surface.PatchIndices" };

        constexpr loom::PathListKey SurfacePaths{ "Ocean.Surface.Paths" };
        constexpr loom::PathKey MeshPath{ "Ocean.Surface.MeshPath" };
        constexpr loom::PathKey VertexPath{ "Ocean.Surface.VertexPath" };
        constexpr loom::PassKey SurfaceGBufferPass{ "Ocean.Surface.GBuffer" };
        constexpr loom::AnchorKey SurfaceDoneAnchor{ "Ocean.Surface.Done" };

        [[nodiscard]] constexpr loom::BufferDeclaration FrameBuffer(loom::ResourceKey<loom::Buffer> key) noexcept;
        [[nodiscard]] constexpr loom::ImageDeclaration TargetImage(loom::ResourceKey<loom::Image> key,
                                                                   loom::FrameTargetKey extent_target,
                                                                   lodestone::TextureFormat format) noexcept;
        [[nodiscard]] constexpr loom::RasterState SurfaceRasterState(SurfaceWireframeMode wireframe) noexcept;
        void BindSharedSurfaceResources(loom::DrawBuilder& pass, const OceanSurfaceDeclaration& declaration);
        void BindSurfaceAttachments(loom::DrawBuilder& pass, const OceanSurfaceDeclaration& declaration);
    }

    void OceanSurfaceGraph::Declare(loom::GraphBuilder& graph, const OceanSurfaceDeclaration& declaration)
    {
        graph.Declare(TargetImage(GBufferNormalSigma, declaration.ExtentTarget, lodestone::TextureFormat::RGBA16Float));
        graph.Declare(TargetImage(GBufferFoamSss, declaration.ExtentTarget, lodestone::TextureFormat::RGBA16Float));
        graph.Declare(TargetImage(GBufferMotionFoam, declaration.ExtentTarget, lodestone::TextureFormat::RGBA16Float));

        const auto surfacePaths = [&declaration](loom::PathListBuilder& paths)
        {
            paths.Produces(GBufferNormalSigma);
            paths.Produces(GBufferFoamSss);
            paths.Produces(GBufferMotionFoam);
            paths.Produces(declaration.SceneDepth);
            paths.Produces(declaration.SceneMotion);

            if (!declaration.AfterOpaque.Name.empty())
            {
                paths.After(declaration.AfterOpaque);
            }

            if (!declaration.AfterSimulation.Name.empty())
            {
                paths.After(declaration.AfterSimulation);
            }

            if (!declaration.AfterCdlod.Name.empty())
            {
                paths.After(declaration.AfterCdlod);
            }

            if (!declaration.AfterSeaStateMask.Name.empty())
            {
                paths.After(declaration.AfterSeaStateMask);
            }

            if (declaration.MeshShaders == SurfaceMeshShaderMode::Enabled)
            {
                const auto meshPath = [&declaration](loom::PathBuilder& path)
                {
                    path.Declare(FrameBuffer(IndirectTaskArgs));

                    QuadtreeCDLOD::AddBuildArgs(path,
                                                declaration.QuadtreeParams,
                                                IndirectTaskArgs,
                                                CdlodIndirectMode::MeshTask);

                    const auto meshDraw = [&declaration](loom::DrawBuilder& pass)
                    {
                        pass.MeshShaders("OceanSurfaceMesh",
                                         "OceanSurfaceAmplification",
                                         "OceanSurfaceMS",
                                         "OceanSurfaceMeshGBufferFS");

                        if (declaration.WaveOps != SurfaceWaveOpsMode::Auto)
                        {
                            pass.Pin("OCEAN_USE_WAVE_OPS",
                                     loom::AxisValue::Boolean(declaration.WaveOps == SurfaceWaveOpsMode::Enabled));
                        }

                        BindSharedSurfaceResources(pass, declaration);
                        BindSurfaceAttachments(pass, declaration);
                        pass.DrawMeshTasksIndirect(IndirectTaskArgs, 0);
                    };

                    path.AddDraw(SurfaceGBufferPass,
                                 loom::RunPolicy::EveryFrame,
                                 loom::QueueAffinity::Graphics,
                                 meshDraw);

                    path.ExposeAnchor(SurfaceDoneAnchor);
                };

                paths.Path(MeshPath, meshPath);
            }

            const auto vertexPath = [&declaration](loom::PathBuilder& path)
            {
                path.Declare(FrameBuffer(IndirectDrawIndexedArgs));
                path.Import(loom::BufferImportDeclaration{ .Key = PatchVertices, .ByteSize = k_PatchVerticesBytes });
                path.Import(loom::BufferImportDeclaration{ .Key = PatchIndices, .ByteSize = k_PatchIndicesBytes });

                QuadtreeCDLOD::AddBuildArgs(path,
                                            declaration.QuadtreeParams,
                                            IndirectDrawIndexedArgs,
                                            CdlodIndirectMode::DrawIndexed);

                const auto vertexDraw = [&declaration](loom::DrawBuilder& pass)
                {
                    pass.Shaders("OceanRender", "OceanSurfaceVS", "OceanSurfaceGBufferFS");

                    if (declaration.WaveOps != SurfaceWaveOpsMode::Auto)
                    {
                        pass.Pin("OCEAN_USE_WAVE_OPS",
                                 loom::AxisValue::Boolean(declaration.WaveOps == SurfaceWaveOpsMode::Enabled));
                    }

                    BindSharedSurfaceResources(pass, declaration);
                    pass.Bind(host::PatchVertices, PatchVertices);
                    pass.StaticParams(HostSurfaceVsParams{});
                    pass.IndexBuffer(PatchIndices, loom::IndexType::UInt32);
                    BindSurfaceAttachments(pass, declaration);
                    pass.DrawIndirect(IndirectDrawIndexedArgs);
                };

                path.AddDraw(SurfaceGBufferPass,
                             loom::RunPolicy::EveryFrame,
                             loom::QueueAffinity::Graphics,
                             vertexDraw);

                path.ExposeAnchor(SurfaceDoneAnchor);
            };

            paths.Path(VertexPath, vertexPath);
        };

        graph.AddPaths(SurfacePaths, surfacePaths);
    }

    loom::ResourceKey<loom::Image> OceanSurfaceGraph::GBufferNormalSigmaKey() noexcept
    {
        return GBufferNormalSigma;
    }

    loom::ResourceKey<loom::Image> OceanSurfaceGraph::GBufferFoamSssKey() noexcept
    {
        return GBufferFoamSss;
    }

    loom::ResourceKey<loom::Image> OceanSurfaceGraph::GBufferMotionFoamKey() noexcept
    {
        return GBufferMotionFoam;
    }

    loom::ResourceKey<loom::Buffer> OceanSurfaceGraph::PatchVerticesKey() noexcept
    {
        return PatchVertices;
    }

    loom::ResourceKey<loom::Buffer> OceanSurfaceGraph::PatchIndicesKey() noexcept
    {
        return PatchIndices;
    }

    loom::PathListKey OceanSurfaceGraph::PathListKey() noexcept
    {
        return SurfacePaths;
    }

    loom::PathKey OceanSurfaceGraph::MeshPathKey() noexcept
    {
        return MeshPath;
    }

    loom::PathKey OceanSurfaceGraph::VertexPathKey() noexcept
    {
        return VertexPath;
    }

    loom::PassKey OceanSurfaceGraph::SurfaceGBufferPassKey() noexcept
    {
        return SurfaceGBufferPass;
    }

    loom::AnchorKey OceanSurfaceGraph::GetAnchor() noexcept
    {
        return SurfaceDoneAnchor;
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

        constexpr loom::ImageDeclaration TargetImage(loom::ResourceKey<loom::Image> key,
                                                     loom::FrameTargetKey extent_target,
                                                     lodestone::TextureFormat format) noexcept
        {
            return loom::ImageDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Frame,
                .Format = format,
                .Extent = loom::ExtentSource::OfTarget(extent_target, 1.0f),
                .Mips = loom::MipSource::One(),
                .Layers = loom::LayerSource::Fixed(1),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            };
        }

        constexpr loom::RasterState SurfaceRasterState(SurfaceWireframeMode wireframe) noexcept
        {
            return loom::RasterState
            {
                .Topology = loom::PrimitiveTopology::TriangleList,
                .Polygon = (wireframe == SurfaceWireframeMode::Wireframe) ? loom::PolygonMode::Line
                                                                          : loom::PolygonMode::Fill,
                .Cull = loom::CullMode::None,
                .Front = loom::FrontFace::CounterClockwise,
            };
        }

        void BindSharedSurfaceResources(loom::DrawBuilder& pass, const OceanSurfaceDeclaration& declaration)
        {
            pass.Bind(host::View, declaration.ViewParams);
            pass.Bind(host::Frame, declaration.FrameConstants);
            pass.Bind(host::SelectedPatches, declaration.SelectedPatches);
            pass.Bind(host::Displacement, declaration.Displacement);
            pass.Bind(host::Derivatives, declaration.Derivatives);
            pass.Bind(host::Whitecaps, declaration.Whitecaps);
            pass.Bind(host::FoamClipmap, declaration.FoamClipmap);
            pass.Bind(host::FoamSurface, declaration.FoamSurface);
            pass.Bind(host::FoamNormal, declaration.FoamNormal);
            pass.Bind(host::SeaStateMask, declaration.SeaStateMask);
            pass.Bind(host::OceanSampler, declaration.OceanSampler);
        }

        void BindSurfaceAttachments(loom::DrawBuilder& pass, const OceanSurfaceDeclaration& declaration)
        {
            pass.Color(0,
                       GBufferNormalSigma,
                       loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 0.0f),
                       loom::AttachmentStore::Store,
                       loom::BlendMode::Opaque);
            pass.Color(1,
                       GBufferFoamSss,
                       loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 0.0f),
                       loom::AttachmentStore::Store,
                       loom::BlendMode::Opaque);
            pass.Color(2,
                       GBufferMotionFoam,
                       loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 0.0f),
                       loom::AttachmentStore::Store,
                       loom::BlendMode::Opaque);
            pass.Color(3,
                       declaration.SceneMotion,
                       loom::ColorLoad::Keep(),
                       loom::AttachmentStore::Store,
                       loom::BlendMode::Opaque);
            pass.Depth(declaration.SceneDepth,
                       loom::DepthLoad::Keep(),
                       loom::AttachmentStore::Store,
                       loom::CompareOp::GreaterOrEqual,
                       loom::DepthWrite::Enabled);
            pass.Raster(SurfaceRasterState(declaration.Wireframe));
        }
    }
}
