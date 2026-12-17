#include "SceneDeferredLoom.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "ResourceFlags.hpp"
#include "SceneGBufferLayout.hpp"
#include "SequenceBuilder.hpp"
#include <cstdint>

namespace scene
{
    namespace
    {
        namespace host = scene_deferred_shaders::SceneDeferred;

        constexpr loom::ResourceKey<loom::Image> BaseColor{ "Scene.GBuffer.BaseColor" };
        constexpr loom::ResourceKey<loom::Image> Normal{ "Scene.GBuffer.Normal" };
        constexpr loom::ResourceKey<loom::Image> Material{ "Scene.GBuffer.Material" };
        constexpr loom::ResourceKey<loom::Image> Motion{ "Scene.GBuffer.Motion" };
        constexpr loom::ResourceKey<loom::Image> Class{ "Scene.GBuffer.Class" };
        constexpr loom::ResourceKey<loom::Image> Emissive{ "Scene.GBuffer.Emissive" };
        constexpr loom::ResourceKey<loom::Image> Depth{ "Scene.Depth" };

        constexpr loom::ResourceKey<loom::Image> SceneColor{ "Scene.Color" };
        constexpr loom::ResourceKey<loom::Image> OpaqueDepth{ "Scene.OpaqueDepth" };

        constexpr loom::ResourceKey<loom::Buffer> TileArgs{ "Scene.Tiles.Args" };
        constexpr loom::ResourceKey<loom::Buffer> TileLists{ "Scene.Tiles.Lists" };

        constexpr loom::SequenceKey GBufferSequence{ "Scene.GBuffer.Sequence" };
        constexpr loom::SequenceKey LightingSequence{ "Scene.Lighting.Sequence" };
        constexpr loom::AnchorKey GBufferOpen{ "Scene.GBuffer.Open" };
        constexpr loom::AnchorKey OpaqueLit{ "Scene.Lighting.OpaqueLit" };

        constexpr loom::PassKey ClearPass{ "Scene.GBuffer.Clear" };
        constexpr loom::PassKey TileResetPass{ "Scene.Tiles.Reset" };
        constexpr loom::PassKey TileClassifyPass{ "Scene.Tiles.Classify" };
        constexpr loom::PassKey TileArgsPass{ "Scene.Tiles.BuildArgs" };
        constexpr loom::PassKey SkyPass{ "Scene.Lighting.Sky" };
        constexpr loom::PassKey StandardPass{ "Scene.Lighting.Standard" };
        constexpr loom::PassKey DepthCopyPass{ "Scene.Lighting.OpaqueDepthCopy" };

        constexpr loom::ParamsKey<HostSceneClassifyParams> ClassifyParams{ "Scene.Tiles.ClassifyParams" };
        constexpr loom::ParamsKey<HostSceneDepthCopyParams> DepthCopyParams{ "Scene.Lighting.DepthCopyParams" };
        constexpr loom::ParamsKey<HostSceneSkyParams> SkyParams{ "Scene.Lighting.SkyParams" };
        constexpr loom::ParamsKey<HostSceneStandardParams> StandardParams{ "Scene.Lighting.StandardParams" };

        // The byte offset of a list's indirect dispatch: after its count.
        constexpr int64_t TileDispatchOffset(uint32_t list) noexcept
        {
            return static_cast<int64_t>((list * k_TileArgsStride + 1u) * sizeof(uint32_t));
        }

        [[nodiscard]] constexpr loom::ImageDeclaration TargetImage(loom::ResourceKey<loom::Image> key,
                                                                   loom::FrameTargetKey extent_target,
                                                                   lodestone::TextureFormat format) noexcept;
        [[nodiscard]] constexpr loom::BufferDeclaration FrameBuffer(loom::ResourceKey<loom::Buffer> key,
                                                                    int64_t byte_count) noexcept;
        void BindLightingInputs(loom::DispatchBuilder& pass, const SceneLightingDeclaration& declaration);
    }

    void SceneDeferredGraph::DeclareGBuffer(loom::GraphBuilder& graph, const SceneGBufferDeclaration& declaration)
    {
        graph.Declare(TargetImage(BaseColor, declaration.ExtentTarget, lodestone::TextureFormat::R10G10B10A2Unorm));
        graph.Declare(TargetImage(Normal, declaration.ExtentTarget, lodestone::TextureFormat::R32Uint));
        graph.Declare(TargetImage(Material, declaration.ExtentTarget, lodestone::TextureFormat::RGBA8Unorm));
        graph.Declare(TargetImage(Motion, declaration.ExtentTarget, lodestone::TextureFormat::RG16Float));
        // R8Unorm until Lodestone has R8Uint: the shader stores code / 255
        graph.Declare(TargetImage(Class, declaration.ExtentTarget, lodestone::TextureFormat::R8Unorm));
        graph.Declare(TargetImage(Emissive, declaration.ExtentTarget, lodestone::TextureFormat::RGBA16Float));
        graph.Declare(TargetImage(Depth, declaration.ExtentTarget, lodestone::TextureFormat::Depth32Float));

        const auto clearDraw = [](loom::DrawBuilder& pass)
        {
            pass.Shaders("SceneDeferred", "SceneGBufferClearVS", "SceneGBufferClearFS");
            pass.Color(0, BaseColor, loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 0.0f), loom::AttachmentStore::Store,
                       loom::BlendMode::Opaque);
            pass.Color(1, Normal, loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 0.0f), loom::AttachmentStore::Store,
                       loom::BlendMode::Opaque);
            pass.Color(2, Material, loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 0.0f), loom::AttachmentStore::Store,
                       loom::BlendMode::Opaque);
            pass.Color(3, Motion, loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 0.0f), loom::AttachmentStore::Store,
                       loom::BlendMode::Opaque);
            pass.Color(4, Class, loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 0.0f), loom::AttachmentStore::Store,
                       loom::BlendMode::Opaque);
            pass.Color(5, Emissive, loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 0.0f), loom::AttachmentStore::Store,
                       loom::BlendMode::Opaque);
            // Reverse-Z: 0 is the far plane. The draw has no vertices, so Always only makes the pass a depth writer.
            pass.Depth(Depth, loom::DepthLoad::Clear(0.0f), loom::AttachmentStore::Store, loom::CompareOp::Always,
                       loom::DepthWrite::Enabled);
            pass.Draw(0, 1, 0, 0);
        };

        const auto gbufferSequence = [&clearDraw](loom::SequenceBuilder& sequence)
        {
            sequence.AddDraw(ClearPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, clearDraw);
            sequence.ExposeAnchor(GBufferOpen);
        };

        graph.AddSequence(GBufferSequence, gbufferSequence);
    }

    void SceneDeferredGraph::DeclareLighting(loom::GraphBuilder& graph, const SceneLightingDeclaration& declaration)
    {
        constexpr int64_t argsBytes = static_cast<int64_t>(k_TileListCount * k_TileArgsStride * sizeof(uint32_t));
        constexpr int64_t listBytes = static_cast<int64_t>(k_TileListCount * k_MaxTilesPerList * sizeof(uint32_t));

        graph.Declare(FrameBuffer(TileArgs, argsBytes));
        graph.Declare(FrameBuffer(TileLists, listBytes));
        graph.Declare(TargetImage(SceneColor, declaration.ExtentTarget, lodestone::TextureFormat::RGBA16Float));
        graph.Declare(TargetImage(OpaqueDepth, declaration.ExtentTarget, lodestone::TextureFormat::R32Float));

        const auto tileReset = [](loom::DispatchBuilder& pass)
        {
            namespace entryPoint = host::SceneTileResetCS;
            pass.Shader("SceneDeferred", "SceneTileResetCS");
            pass.Bind(entryPoint::TileArgs, TileArgs, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(static_cast<int32_t>(k_TileListCount), 1, 1);
        };

        const auto tileClassify = [](loom::DispatchBuilder& pass)
        {
            namespace entryPoint = host::SceneTileClassifyCS;
            pass.Shader("SceneDeferred", "SceneTileClassifyCS");
            pass.Bind(entryPoint::GBufferClass, Class);
            pass.Bind(entryPoint::TileArgs, TileArgs);
            pass.Bind(entryPoint::TileLists, TileLists, loom::AccessModifier::WriteOnly);
            pass.Params(ClassifyParams);
            pass.DispatchThreadsOver(Class);
        };

        const auto tileArgs = [](loom::DispatchBuilder& pass)
        {
            namespace entryPoint = host::SceneTileArgsCS;
            pass.Shader("SceneDeferred", "SceneTileArgsCS");
            pass.Bind(entryPoint::TileArgs, TileArgs);
            pass.DispatchThreads(static_cast<int32_t>(k_TileListCount), 1, 1);
        };

        const auto sky = [&declaration](loom::DispatchBuilder& pass)
        {
            namespace entryPoint = host::SceneSkyCS;
            pass.Shader("SceneDeferred", "SceneSkyCS");
            pass.Bind(entryPoint::GBufferClass, Class);
            pass.Bind(entryPoint::TileArgsIn, TileArgs);
            pass.Bind(entryPoint::TileListsIn, TileLists);
            pass.Bind(entryPoint::SceneAtmosphereParams, declaration.AtmosphereParams);
            pass.Bind(entryPoint::SceneTransmittanceLut, declaration.TransmittanceLut);
            pass.Bind(entryPoint::SceneSkyViewLut, declaration.SkyViewLut);
            pass.Bind(entryPoint::SceneSkyViewSampler, declaration.SkyViewSampler);
            pass.Bind(entryPoint::SceneLinearSampler, declaration.LinearSampler);
            pass.Bind(entryPoint::SceneColorOutput, SceneColor, loom::AccessModifier::WriteOnly);
            pass.Params(SkyParams);
            pass.DispatchIndirect(TileArgs, TileDispatchOffset(k_ClassSky));
        };

        const auto standard = [&declaration](loom::DispatchBuilder& pass)
        {
            namespace entryPoint = host::SceneStandardLightingCS;
            pass.Shader("SceneDeferred", "SceneStandardLightingCS");
            BindLightingInputs(pass, declaration);
            pass.Bind(entryPoint::TileArgsIn, TileArgs);
            pass.Bind(entryPoint::TileListsIn, TileLists);
            pass.Bind(entryPoint::SceneColorOutput, SceneColor, loom::AccessModifier::WriteOnly);
            pass.Params(StandardParams);
            pass.DispatchIndirect(TileArgs, TileDispatchOffset(k_ClassStandard));
        };

        const auto depthCopy = [](loom::DispatchBuilder& pass)
        {
            namespace entryPoint = host::SceneOpaqueDepthCopyCS;
            pass.Shader("SceneDeferred", "SceneOpaqueDepthCopyCS");
            pass.Bind(entryPoint::SceneDepthTexture, Depth);
            pass.Bind(entryPoint::OpaqueDepthOutput, OpaqueDepth, loom::AccessModifier::WriteOnly);
            pass.Params(DepthCopyParams);
            pass.DispatchThreadsOver(OpaqueDepth);
        };

        const auto lightingSequence = [&](loom::SequenceBuilder& sequence)
        {
            sequence.After(GBufferOpen);

            if (declaration.AfterEnvironment.has_value())
            {
                sequence.After(*declaration.AfterEnvironment);
            }

            for (const loom::AnchorKey producer : declaration.AfterProducers)
            {
                sequence.After(producer);
            }

            sequence.AddDispatch(TileResetPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, tileReset);
            sequence.AddDispatch(TileClassifyPass,
                                 loom::RunPolicy::EveryFrame,
                                 loom::QueueAffinity::Graphics,
                                 tileClassify);
            sequence.AddDispatch(TileArgsPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, tileArgs);
            sequence.AddDispatch(SkyPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, sky);
            sequence.AddDispatch(StandardPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, standard);
            sequence.AddDispatch(DepthCopyPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, depthCopy);
            sequence.ExposeAnchor(OpaqueLit);
        };

        graph.AddSequence(LightingSequence, lightingSequence);
    }

    loom::ResourceKey<loom::Image> SceneDeferredGraph::BaseColorKey() noexcept
    {
        return BaseColor;
    }

    loom::ResourceKey<loom::Image> SceneDeferredGraph::NormalKey() noexcept
    {
        return Normal;
    }

    loom::ResourceKey<loom::Image> SceneDeferredGraph::MaterialKey() noexcept
    {
        return Material;
    }

    loom::ResourceKey<loom::Image> SceneDeferredGraph::MotionKey() noexcept
    {
        return Motion;
    }

    loom::ResourceKey<loom::Image> SceneDeferredGraph::ClassKey() noexcept
    {
        return Class;
    }

    loom::ResourceKey<loom::Image> SceneDeferredGraph::EmissiveKey() noexcept
    {
        return Emissive;
    }

    loom::ResourceKey<loom::Image> SceneDeferredGraph::DepthKey() noexcept
    {
        return Depth;
    }

    loom::ResourceKey<loom::Image> SceneDeferredGraph::SceneColorKey() noexcept
    {
        return SceneColor;
    }

    loom::ResourceKey<loom::Image> SceneDeferredGraph::OpaqueDepthKey() noexcept
    {
        return OpaqueDepth;
    }

    loom::ParamsKey<HostSceneClassifyParams> SceneDeferredGraph::ClassifyParamsKey() noexcept
    {
        return ClassifyParams;
    }

    loom::ParamsKey<HostSceneDepthCopyParams> SceneDeferredGraph::DepthCopyParamsKey() noexcept
    {
        return DepthCopyParams;
    }

    loom::ParamsKey<HostSceneSkyParams> SceneDeferredGraph::SkyParamsKey() noexcept
    {
        return SkyParams;
    }

    loom::ParamsKey<HostSceneStandardParams> SceneDeferredGraph::StandardParamsKey() noexcept
    {
        return StandardParams;
    }

    loom::PassKey SceneDeferredGraph::ClearPassKey() noexcept
    {
        return ClearPass;
    }

    loom::PassKey SceneDeferredGraph::SkyPassKey() noexcept
    {
        return SkyPass;
    }

    loom::PassKey SceneDeferredGraph::StandardLightingPassKey() noexcept
    {
        return StandardPass;
    }

    loom::AnchorKey SceneDeferredGraph::GBufferOpenAnchor() noexcept
    {
        return GBufferOpen;
    }

    loom::AnchorKey SceneDeferredGraph::OpaqueLitAnchor() noexcept
    {
        return OpaqueLit;
    }

    namespace
    {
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

        constexpr loom::BufferDeclaration FrameBuffer(loom::ResourceKey<loom::Buffer> key, int64_t byte_count) noexcept
        {
            return loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Frame,
                .Size = loom::SizeSource::Bytes(byte_count),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            };
        }

        void BindLightingInputs(loom::DispatchBuilder& pass, const SceneLightingDeclaration& declaration)
        {
            namespace entryPoint = host::SceneStandardLightingCS;
            pass.Bind(entryPoint::GBufferBaseColor, BaseColor);
            pass.Bind(entryPoint::GBufferNormal, Normal);
            pass.Bind(entryPoint::GBufferMaterial, Material);
            pass.Bind(entryPoint::GBufferClass, Class);
            pass.Bind(entryPoint::SceneEmissiveTexture, Emissive);
            pass.Bind(entryPoint::SceneDepthTexture, Depth);
            pass.Bind(entryPoint::SceneAtmosphereParams, declaration.AtmosphereParams);
            pass.Bind(entryPoint::SceneAerialPerspectiveLut, declaration.AerialPerspectiveLut);
            pass.Bind(entryPoint::SceneAtmosphereLighting, declaration.AtmosphereLighting);
            pass.Bind(entryPoint::SceneLinearSampler, declaration.LinearSampler);
        }
    }
}
