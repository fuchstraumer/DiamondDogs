#include "TerrainLoom.hpp"
#include "CaptureImport.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "LoomGraph.hpp"
#include "PassBuilders.hpp"
#include "PlanetView.host.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "SceneDeferredLoom.hpp"
#include "SequenceBuilder.hpp"
#include "geo/Healpix.hpp"
#include <cstddef>
#include <span>

namespace planet_view
{
    namespace
    {
        namespace host = planet_view_shaders;
        using HostTerrainFrame = host::PlanetTerrainFrame<host::CookProfile::Spirv, lodestone::LayoutRule::Std140>;

        // the shader's patch grid (PlanetTerrain.slang): every HEALPix pixel of order 4, 4 meshlets each
        constexpr uint32_t k_PatchOrder = 4u;
        constexpr uint32_t k_PatchesPerFaceSide = 1u << k_PatchOrder;
        constexpr uint32_t k_PatchCount = geo::k_HealpixFaceCount * k_PatchesPerFaceSide * k_PatchesPerFaceSide;
        constexpr uint32_t k_MeshletsPerPatch = 4u;
        constexpr int64_t k_ResourceTimeoutNs = 5'000'000'000;

        constexpr loom::ResourceKey<loom::Buffer> k_TerrainFrame{ "Planet.Terrain.Frame" };
        constexpr loom::ResourceKey<loom::Buffer> k_PatchCentres{ "Planet.Terrain.PatchCentres" };
        constexpr loom::ResourceKey<loom::Image> k_Heights{ "Planet.Terrain.Heights" };
        constexpr loom::ResourceKey<loom::Sampler> k_HeightSampler{ "Planet.Terrain.HeightSampler" };
        constexpr loom::SequenceKey k_TerrainSequence{ "Planet.Terrain.Sequence" };
        constexpr loom::PassKey k_TerrainPass{ "Planet.Terrain.GBuffer" };
        constexpr loom::AnchorKey k_TerrainDone{ "Planet.Terrain.Done" };

        [[nodiscard]] GraphicsResource WaitFor(ResourceContext& resource_context,
                                               const rhi::ResourceFuture<GraphicsResource>& future)
        {
            if (resource_context.Wait(future, k_ResourceTimeoutNs) != rhi::FutureState::Complete)
            {
                return GraphicsResource::Null();
            }

            return future.Get();
        }

        [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateHostBuffer(ResourceContext& resource_context,
                                                                             size_t byte_size,
                                                                             BufferUsageBits usage,
                                                                             const char* name)
        {
            const BufferCreateInfo info
            {
                .Domain = ResourceDomain::CPUToGPU,
                .Flags = {},
                .ViewFormat = std::nullopt,
                .Usage = usage,
                .Size = byte_size,
                .Name = name,
            };

            return resource_context.CreateBuffer(info, std::span<const RhiBufferResourceData>{});
        }

        // The nested field re-laid as 12 layers of N x N, texel (x, y) of layer f = face pixel (f, x, y)
        [[nodiscard]] std::vector<float> FaceLayers(const HeightField& field)
        {
            const uint32_t side = 1u << field.Order;
            std::vector<float> layers(field.Elevation_m.size());

            for (uint64_t index = 0u; index < field.Elevation_m.size(); ++index)
            {
                const geo::HealpixFacePixel pixel = geo::HealpixToFacePixel(index, field.Order);
                const uint64_t texel = (uint64_t{ pixel.Face } * side + pixel.Y) * side + pixel.X;
                layers[texel] = field.Elevation_m[index];
            }

            return layers;
        }

        void WriteRows(math::Float4* rows, const Double4x4& matrix) noexcept
        {
            for (size_t row = 0u; row < 4u; ++row)
            {
                rows[row] = math::Float4{ static_cast<float>(matrix[row][0]),
                                          static_cast<float>(matrix[row][1]),
                                          static_cast<float>(matrix[row][2]),
                                          static_cast<float>(matrix[row][3]) };
            }
        }

        // this frame's view frame -> the previous frame's jittered clip space, through the planet frame, in double
        [[nodiscard]] Double4x4 CurrentToPreviousClip(const ViewFrame& current,
                                                      const ViewFrame& previous,
                                                      const Double4x4& previous_view_projection) noexcept
        {
            // p_planet = Rc^T p + Oc;  p_prev = Rp (p_planet - Op) = (Rp Rc^T) p + Rp (Oc - Op)
            Double4x4 toPrevious{};
            const math::Double3 shift = current.Origin - previous.Origin;

            for (size_t row = 0u; row < 3u; ++row)
            {
                for (size_t column = 0u; column < 3u; ++column)
                {
                    toPrevious[row][column] = previous.Rotation[row].Dot(current.Rotation[column]);
                }

                toPrevious[row][3] = previous.Rotation[row].Dot(shift);
            }

            toPrevious[3] = { 0.0, 0.0, 0.0, 1.0 };
            return Multiply(previous_view_projection, toPrevious);
        }
    }

    TerrainResources::TerrainResources(ResourceContext& resource_context, const HeightField& field, double planet_radius) :
        resources{ &resource_context },
        radius{ planet_radius },
        dataOrder{ field.Order },
        centreScratch(k_PatchCount)
    {
        patchCentres.reserve(k_PatchCount);

        for (uint32_t face = 0u; face < geo::k_HealpixFaceCount; ++face)
        {
            for (uint32_t y = 0u; y < k_PatchesPerFaceSide; ++y)
            {
                for (uint32_t x = 0u; x < k_PatchesPerFaceSide; ++x)
                {
                    const geo::HealpixFacePoint centre
                    {
                        .Face = face,
                        .X = (static_cast<double>(x) + 0.5) / static_cast<double>(k_PatchesPerFaceSide),
                        .Y = (static_cast<double>(y) + 0.5) / static_cast<double>(k_PatchesPerFaceSide),
                    };
                    patchCentres.push_back(geo::HealpixFaceToDirection(centre) * radius);
                }
            }
        }

        const int32_t side = 1 << field.Order;
        const std::vector<float> layers = FaceLayers(field);
        const RhiImageResourceData imageData
        {
            .Data = std::as_bytes(std::span{ layers }),
            .Width = side,
            .Height = side,
            .ArrayLayer = 0,
            .NumLayers = static_cast<int32_t>(geo::k_HealpixFaceCount),
            .MipLevel = 0,
            .NumMips = 1,
            .X = 0,
            .Y = 0,
            .Z = 0,
            .Depth = 1,
        };

        ImageViewCreateInfo view{};
        view.ViewType = ImageViewType::Type2DArray;
        view.Range = ImageRange{ .AspectMask = ImageAspectFlags::Color,
                                 .BaseMipLevel = 0u,
                                 .LevelCount = 1u,
                                 .BaseArrayLayer = 0u,
                                 .LayerCount = geo::k_HealpixFaceCount };

        const ImageCreateInfo imageInfo
        {
            .Domain = ResourceDomain::GPUOnly,
            .Flags = {},
            .Type = ImageType::Type2D,
            .Format = CommonFormats::R32_Float,
            .Usage = ImageUsageBits::SampledImage | ImageUsageBits::MeshShaderSRV,
            .Width = static_cast<uint32_t>(side),
            .Height = static_cast<uint32_t>(side),
            .Depth = 1u,
            .MipLevels = 1u,
            .ArrayLayers = geo::k_HealpixFaceCount,
            .SampleCount = 1u,
            .ViewInfo = view,
            .SamplerInfo = std::nullopt,
            .Name = "Planet.Terrain.Heights",
        };

        rhi::ResourceFuture<GraphicsResource> heightsFuture =
            resource_context.CreateImage(imageInfo, std::span{ &imageData, 1 }, ImageUsageBits::MeshShaderSRV);
        heights = WaitFor(resource_context, heightsFuture);

        for (int32_t slot = 0; slot < k_TerrainUploadSlots; ++slot)
        {
            frameRing[slot] = WaitFor(resource_context,
                                      CreateHostBuffer(resource_context,
                                                       sizeof(HostTerrainFrame),
                                                       BufferUsageBits::MeshShaderUBO | BufferUsageBits::FragmentShaderUBO,
                                                       "Planet.Terrain.Frame"));
            centreRing[slot] = WaitFor(resource_context,
                                       CreateHostBuffer(resource_context,
                                                        sizeof(math::Float4) * k_PatchCount,
                                                        BufferUsageBits::MeshShaderSRV,
                                                        "Planet.Terrain.PatchCentres"));
        }
    }

    TerrainResources::~TerrainResources()
    {
        Destroy();
    }

    void TerrainResources::Supply(loom::Graph& graph)
    {
        graph.Supply(k_Heights, resources->ReferenceResource(heights), ImageUsageBits::MeshShaderSRV);
        graph.Supply(k_TerrainFrame, resources->ReferenceResource(frameRing[0]));
        graph.Supply(k_PatchCentres, resources->ReferenceResource(centreRing[0]));
    }

    void TerrainResources::Update(loom::Graph& graph, int32_t slot, const TerrainFrameInputs& inputs)
    {
        const int32_t ring = slot % k_TerrainUploadSlots;
        const ViewFrame& view = inputs.Camera.Frame;

        HostTerrainFrame frame{};

        for (size_t row = 0u; row < 3u; ++row)
        {
            const math::Float3 axis = view.Rotation[row].ToFloat3();
            frame.ViewRotation[row] = math::Float4{ axis.x, axis.y, axis.z, 0.0f };
        }

        WriteRows(frame.ViewProjection, inputs.JitteredViewProjection);
        WriteRows(frame.CurrentToPreviousClip,
                  CurrentToPreviousClip(view, inputs.PreviousFrame, inputs.PreviousJitteredViewProjection));
        frame.JitterNdc = math::Float4{ static_cast<float>(inputs.JitterX),
                                        static_cast<float>(inputs.JitterY),
                                        static_cast<float>(inputs.PreviousJitterX),
                                        static_cast<float>(inputs.PreviousJitterY) };
        frame.Planet = math::Float4{ static_cast<float>(radius),
                                     inputs.HeightScale,
                                     1.0f / static_cast<float>(1u << dataOrder),
                                     0.0f };

        // the patch centres relative to the view frame origin, in double, then rounded (terrain plan S1)
        for (size_t patch = 0u; patch < patchCentres.size(); ++patch)
        {
            const math::Float3 relative = (patchCentres[patch] - view.Origin).ToFloat3();
            centreScratch[patch] = math::Float4{ relative.x, relative.y, relative.z, 0.0f };
        }

        const RhiBufferResourceData frameData{ .Data = std::as_bytes(std::span{ &frame, 1 }), .DestinationOffset = 0u };
        const RhiBufferResourceData centreData{ .Data = std::as_bytes(std::span{ centreScratch }), .DestinationOffset = 0u };
        const rhi::OperationFuture frameWrite = resources->SetBufferData(frameRing[ring], std::span{ &frameData, 1 }, {});
        const rhi::OperationFuture centreWrite = resources->SetBufferData(centreRing[ring], std::span{ &centreData, 1 }, {});
        (void)resources->Wait(frameWrite, k_ResourceTimeoutNs);
        (void)resources->Wait(centreWrite, k_ResourceTimeoutNs);

        graph.Supply(k_TerrainFrame, resources->ReferenceResource(frameRing[ring]));
        graph.Supply(k_PatchCentres, resources->ReferenceResource(centreRing[ring]));
    }

    void TerrainResources::Destroy()
    {
        const auto destroy = [this](GraphicsResource& resource)
        {
            if (static_cast<bool>(resource))
            {
                (void)resources->DestroyResource(resource);
                resource = GraphicsResource::Null();
            }
        };

        destroy(heights);

        for (int32_t slot = 0; slot < k_TerrainUploadSlots; ++slot)
        {
            destroy(frameRing[slot]);
            destroy(centreRing[slot]);
        }
    }

    void DeclareTerrain(loom::GraphBuilder& graph)
    {
        graph.Import(loom::BufferImportDeclaration{ .Key = k_TerrainFrame, .ByteSize = sizeof(HostTerrainFrame) });
        graph.Import(loom::BufferImportDeclaration
        {
            .Key = k_PatchCentres,
            .ByteSize = static_cast<int64_t>(sizeof(math::Float4) * k_PatchCount),
        });

        const loom::ImageExpectation heightsExpectation =
            loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::R32Float, static_cast<int32_t>(geo::k_HealpixFaceCount));
        graph.Import(loom::ImportDeclaration{ .Key = k_Heights, .Expectation = heightsExpectation });

        SamplerCreateInfo sampler{};
        sampler.MagFilter = ImageFilteringMode::Linear;
        sampler.MinFilter = ImageFilteringMode::Linear;
        sampler.MipFilter = ImageFilteringMode::Nearest;
        sampler.AddressU = SamplerCreateInfo::AddressMode::ClampToEdge;
        sampler.AddressV = SamplerCreateInfo::AddressMode::ClampToEdge;
        sampler.AddressW = SamplerCreateInfo::AddressMode::ClampToEdge;
        sampler.Name = "Planet.Terrain.HeightSampler";
        graph.Declare(loom::SamplerDeclaration{ .Key = k_HeightSampler, .CreateInfo = sampler });

        const auto terrainDraw = [](loom::DrawBuilder& pass)
        {
            using Scene = scene::SceneDeferredGraph;

            pass.MeshShaders("PlanetTerrain", "", "PlanetTerrainMS", "PlanetTerrainGBufferFS");
            pass.Bind("TerrainFrame", k_TerrainFrame);
            pass.Bind("PatchCentres", k_PatchCentres);
            pass.Bind("Heights", k_Heights);
            pass.Bind("HeightSampler", k_HeightSampler);
            pass.Color(0, Scene::BaseColorKey(), loom::ColorLoad::Keep(), loom::AttachmentStore::Store, loom::BlendMode::Opaque);
            pass.Color(1, Scene::NormalKey(), loom::ColorLoad::Keep(), loom::AttachmentStore::Store, loom::BlendMode::Opaque);
            pass.Color(2, Scene::MaterialKey(), loom::ColorLoad::Keep(), loom::AttachmentStore::Store, loom::BlendMode::Opaque);
            pass.Color(3, Scene::MotionKey(), loom::ColorLoad::Keep(), loom::AttachmentStore::Store, loom::BlendMode::Opaque);
            pass.Color(4, Scene::ClassKey(), loom::ColorLoad::Keep(), loom::AttachmentStore::Store, loom::BlendMode::Opaque);
            pass.Color(5, Scene::EmissiveKey(), loom::ColorLoad::Keep(), loom::AttachmentStore::Store, loom::BlendMode::Opaque);
            pass.Depth(Scene::DepthKey(),
                       loom::DepthLoad::Keep(),
                       loom::AttachmentStore::Store,
                       loom::CompareOp::GreaterOrEqual,
                       loom::DepthWrite::Enabled);
            // no culling in T0: the winding is not checked yet, and depth hides the far side
            pass.Raster(loom::RasterState
            {
                .Topology = loom::PrimitiveTopology::TriangleList,
                .Polygon = loom::PolygonMode::Fill,
                .Cull = loom::CullMode::None,
                .Front = loom::FrontFace::CounterClockwise,
            });
            pass.DrawMeshTasks(static_cast<int32_t>(k_PatchCount * k_MeshletsPerPatch), 1, 1);
        };

        const auto terrainSequence = [&terrainDraw](loom::SequenceBuilder& sequence)
        {
            sequence.After(scene::SceneDeferredGraph::GBufferOpenAnchor());
            sequence.AddDraw(k_TerrainPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, terrainDraw);
            sequence.ExposeAnchor(k_TerrainDone);
        };

        graph.AddSequence(k_TerrainSequence, terrainSequence);
    }

    loom::AnchorKey TerrainDoneAnchor() noexcept
    {
        return k_TerrainDone;
    }

    loom::PassKey TerrainPassKey() noexcept
    {
        return k_TerrainPass;
    }
}
