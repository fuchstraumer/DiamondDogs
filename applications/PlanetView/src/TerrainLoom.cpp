#include "TerrainLoom.hpp"
#include "CaptureImport.hpp"
#include "geo/Drainage.hpp"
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
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <span>

namespace planet_view
{
    namespace
    {
        namespace host = planet_view_shaders;
        using HostTerrainFrame = host::PlanetTerrainFrame<host::CookProfile::Spirv, lodestone::LayoutRule::Std140>;
        using HostTerrainPatch = host::PlanetTerrainPatch<host::CookProfile::Spirv, lodestone::LayoutRule::Std430>;

        // PlanetTerrain.slang: one task thread per patch
        constexpr uint32_t k_TaskPatches = 32u;
        constexpr uint32_t k_TaskGroups = k_TerrainMaxPatches / k_TaskPatches;
        static_assert(k_TerrainMaxPatches % k_TaskPatches == 0u);
        constexpr int64_t k_ResourceTimeoutNs = 5'000'000'000;
        // the mesh stage displaces with the heights; the fragment stage shades with them
        constexpr ImageUsageBits k_HeightsReaders = ImageUsageBits::MeshShaderSRV | ImageUsageBits::FragmentShaderSRV;

        constexpr loom::ResourceKey<loom::Buffer> k_TerrainFrame{ "Planet.Terrain.Frame" };
        constexpr loom::ResourceKey<loom::Buffer> k_TerrainPatches{ "Planet.Terrain.Patches" };
        constexpr loom::ResourceKey<loom::Image> k_Heights{ "Planet.Terrain.Heights" };
        constexpr loom::ResourceKey<loom::Image> k_Drainage{ "Planet.Terrain.Drainage" };
        constexpr loom::ResourceKey<loom::Image> k_Basalt{ "Planet.Terrain.Basalt" };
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

        // The frustum planes of a reverse-Z, infinite-far projection, in the view frame: left, right, bottom, top, near.
        // Inside when dot(normal, p) + offset >= 0. Each plane is normalized.
        [[nodiscard]] std::array<std::array<double, 4>, 5> FrustumPlanes(const Double4x4& view_projection) noexcept
        {
            const std::array<double, 4>& r0 = view_projection[0];
            const std::array<double, 4>& r1 = view_projection[1];
            const std::array<double, 4>& r2 = view_projection[2];
            const std::array<double, 4>& r3 = view_projection[3];
            std::array<std::array<double, 4>, 5> planes{};

            for (size_t column = 0u; column < 4u; ++column)
            {
                planes[0][column] = r3[column] + r0[column];
                planes[1][column] = r3[column] - r0[column];
                planes[2][column] = r3[column] + r1[column];
                planes[3][column] = r3[column] - r1[column];
                // reverse-Z: the near plane maps to z = w
                planes[4][column] = r3[column] - r2[column];
            }

            for (std::array<double, 4>& plane : planes)
            {
                const double length = std::sqrt(plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2]);

                for (double& value : plane)
                {
                    value /= length;
                }
            }

            return planes;
        }

        // A view-frame plane in the planet frame: p_view = R (p - O), so n . p_view = (R^T n) . p - (R^T n) . O
        [[nodiscard]] LodPlane ToPlanetPlane(const std::array<double, 4>& plane, const ViewFrame& view) noexcept
        {
            const math::Double3 normal = view.Rotation[0] * plane[0] + view.Rotation[1] * plane[1] + view.Rotation[2] * plane[2];
            return LodPlane{ .Normal = normal, .Offset = plane[3] - normal.Dot(view.Origin) };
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

        // A 12-layer face texture with the apron (one or four floats per texel). The future carries the upload's transfer
        // ticket: hand it to the graph, so the first submit that reads the image waits for the upload.
        [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateFaceImage(ResourceContext& resource_context,
                                                                            uint32_t order,
                                                                            std::span<const float> layers,
                                                                            ImageFormat format,
                                                                            const char* name)
        {
            const int32_t side = (1 << order) + 2;
            const RhiImageResourceData imageData
            {
                .Data = std::as_bytes(layers),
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
                .Format = format,
                .Usage = ImageUsageBits::SampledImage | ImageUsageBits::MeshShaderSRV | ImageUsageBits::FragmentShaderSRV,
                .Width = static_cast<uint32_t>(side),
                .Height = static_cast<uint32_t>(side),
                .Depth = 1u,
                .MipLevels = 1u,
                .ArrayLayers = geo::k_HealpixFaceCount,
                .SampleCount = 1u,
                .ViewInfo = view,
                .SamplerInfo = std::nullopt,
                .Name = name,
            };

            return resource_context.CreateImage(imageInfo, std::span{ &imageData, 1 }, k_HeightsReaders);
        }

        // The drainage texels: x = log10 of the drainage area (km^2), y = a basin hue in [0, 1) from the outlet cell,
        // z = the pond depth (m, above 0 inside a closed depression), w = log10 of the whole basin's area (km^2), the
        // area at its outlet. Ocean: 0 everywhere.
        [[nodiscard]] std::vector<float> DrainageLayers(const geo::DrainageField& drainage)
        {
            const size_t cellCount = drainage.Area_km2.size();
            std::array<std::vector<float>, 4> channels{};

            for (std::vector<float>& channel : channels)
            {
                channel.resize(cellCount);
            }

            for (size_t cell = 0u; cell < cellCount; ++cell)
            {
                const float area = drainage.Area_km2[cell];
                const int64_t outlet = drainage.Outlet[cell];
                // a Knuth multiplicative hash of the outlet index, to a fraction
                const uint32_t hash = static_cast<uint32_t>(outlet) * 2654435761u;
                channels[0][cell] = (area > 0.0f) ? std::log10(area) : 0.0f;
                channels[1][cell] = (outlet >= 0) ? static_cast<float>(hash >> 8u) / 16777216.0f : 0.0f;
                channels[2][cell] = drainage.PondDepth_m[cell];
                const float basinArea = (outlet >= 0) ? drainage.Area_km2[static_cast<size_t>(outlet)] : 0.0f;
                channels[3][cell] = (basinArea > 0.0f) ? std::log10(basinArea) : 0.0f;
            }

            std::array<std::vector<float>, 4> layers{};

            for (size_t channel = 0u; channel < 4u; ++channel)
            {
                layers[channel] = FaceLayersWithApron(drainage.Order, channels[channel]);
            }

            std::vector<float> texels(layers[0].size() * 4u);

            for (size_t texel = 0u; texel < layers[0].size(); ++texel)
            {
                for (size_t channel = 0u; channel < 4u; ++channel)
                {
                    texels[texel * 4u + channel] = layers[channel][texel];
                }
            }

            return texels;
        }
    }

    TerrainResources::TerrainResources(ResourceContext& resource_context,
                                       const HeightField& field,
                                       const geo::DrainageField& drainage,
                                       double planet_radius) :
        resources{ &resource_context },
        radius{ planet_radius },
        dataOrder{ field.Order },
        lod{ field, planet_radius },
        patchScratch(sizeof(HostTerrainPatch) * k_TerrainMaxPatches)
    {
        const std::vector<float> heightLayers = FaceLayersWithApron(field.Order, field.Elevation_m);
        heightsCreation = CreateFaceImage(resource_context, field.Order, heightLayers, CommonFormats::R32_Float,
                                          "Planet.Terrain.Heights");
        heights = WaitFor(resource_context, heightsCreation);

        const std::vector<float> drainageLayers = DrainageLayers(drainage);
        drainageCreation = CreateFaceImage(resource_context, drainage.Order, drainageLayers, CommonFormats::RGBA32_Float,
                                           "Planet.Terrain.Drainage");
        drainageImage = WaitFor(resource_context, drainageCreation);

        // flood-basalt cover (km); a capture with none gets zeros
        const std::vector<float> basaltCells = field.FloodBasalt_km.empty() ? std::vector<float>(field.Elevation_m.size(), 0.0f)
                                                                            : field.FloodBasalt_km;
        const std::vector<float> basaltLayers = FaceLayersWithApron(field.Order, basaltCells);
        basaltCreation = CreateFaceImage(resource_context, field.Order, basaltLayers, CommonFormats::R32_Float,
                                         "Planet.Terrain.Basalt");
        basaltImage = WaitFor(resource_context, basaltCreation);

        for (int32_t slot = 0; slot < k_TerrainUploadSlots; ++slot)
        {
            frameRing[slot] = WaitFor(resource_context,
                                      CreateHostBuffer(resource_context,
                                                       sizeof(HostTerrainFrame),
                                                       BufferUsageBits::TaskShaderUBO | BufferUsageBits::MeshShaderUBO |
                                                           BufferUsageBits::FragmentShaderUBO,
                                                       "Planet.Terrain.Frame"));
            patchRing[slot] = WaitFor(resource_context,
                                      CreateHostBuffer(resource_context,
                                                       sizeof(HostTerrainPatch) * k_TerrainMaxPatches,
                                                       BufferUsageBits::TaskShaderSRV | BufferUsageBits::MeshShaderSRV,
                                                       "Planet.Terrain.Patches"));
        }
    }

    TerrainResources::~TerrainResources()
    {
        Destroy();
    }

    void TerrainResources::Supply(loom::Graph& graph)
    {
        // the first supply hands over the creation futures, so the graph waits for the uploads; later ones name the
        // images only
        const bool first = heightsCreation.State() != rhi::FutureState::Invalid;
        if (first)
        {
            graph.Supply(k_Heights, std::move(heightsCreation), k_HeightsReaders);
            graph.Supply(k_Drainage, std::move(drainageCreation), k_HeightsReaders);
            graph.Supply(k_Basalt, std::move(basaltCreation), k_HeightsReaders);
        }
        else
        {
            graph.Supply(k_Heights, resources->ReferenceResource(heights), k_HeightsReaders);
            graph.Supply(k_Drainage, resources->ReferenceResource(drainageImage), k_HeightsReaders);
            graph.Supply(k_Basalt, resources->ReferenceResource(basaltImage), k_HeightsReaders);
        }

        graph.Supply(k_TerrainFrame, resources->ReferenceResource(frameRing[0]));
        graph.Supply(k_TerrainPatches, resources->ReferenceResource(patchRing[0]));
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
                                     inputs.RiverThresholdLog10 };

        // the selection, culled on the CPU by the horizon; the task stage culls by the frustum
        const std::array<std::array<double, 4>, 5> planes = FrustumPlanes(inputs.Camera.ViewProjection);
        LodView lodView{};
        lodView.EyePlanet = view.Origin + view.Rotation[0] * inputs.Camera.EyeView.x +
                            view.Rotation[1] * inputs.Camera.EyeView.y + view.Rotation[2] * inputs.Camera.EyeView.z;
        lodView.ProjectionScale = static_cast<double>(inputs.ViewportHeight) / (2.0 * std::tan(0.5 * inputs.FieldOfViewY));
        lodView.PixelThreshold = static_cast<double>(inputs.PixelThreshold);
        lodView.HeightScale = static_cast<double>(inputs.HeightScale);

        for (size_t plane = 0u; plane < planes.size(); ++plane)
        {
            lodView.Frustum[plane] = ToPlanetPlane(planes[plane], view);
            frame.FrustumPlanes[plane] = math::Float4{ static_cast<float>(planes[plane][0]),
                                                       static_cast<float>(planes[plane][1]),
                                                       static_cast<float>(planes[plane][2]),
                                                       static_cast<float>(planes[plane][3]) };
        }

        report.Stats = lod.Select(lodView, leaves);
        report.Truncated = false;

        // the records relative to the view frame origin, in double, then rounded once (terrain plan S1), 4 at a time
        drawn.clear();

        for (const LodPatch& leaf : leaves)
        {
            if (!leaf.Hidden)
            {
                drawn.push_back(&leaf);
            }
        }

        if (drawn.size() > k_TerrainMaxPatches)
        {
            report.Truncated = true;
            drawn.resize(k_TerrainMaxPatches);
        }

        const uint32_t count = static_cast<uint32_t>(drawn.size());

        for (uint32_t first = 0u; first < count; first += 4u)
        {
            const uint32_t lanes = std::min(4u, count - first);
            std::array<const LodPatch*, 4> batch{};
            std::array<HostTerrainPatch, 4> records{};

            // a short last batch repeats its last patch; only the real lanes are copied out
            for (uint32_t lane = 0u; lane < 4u; ++lane)
            {
                batch[lane] = drawn[first + std::min(lane, lanes - 1u)];
            }

            const math::DoubleVector3x4 centres = math::DoubleVector3x4::Load4(batch[0]->CentrePlanet, batch[1]->CentrePlanet,
                                                                               batch[2]->CentrePlanet, batch[3]->CentrePlanet);
            const math::DoubleVector3x4 bounds = math::DoubleVector3x4::Load4(batch[0]->BoundCentrePlanet, batch[1]->BoundCentrePlanet,
                                                                              batch[2]->BoundCentrePlanet, batch[3]->BoundCentrePlanet);
            const math::DoubleVector boundRadii{ batch[0]->BoundRadius, batch[1]->BoundRadius, batch[2]->BoundRadius,
                                                 batch[3]->BoundRadius };
            centres.StoreRelativeFloat4(view.Origin, records[0].Centre, records[1].Centre, records[2].Centre, records[3].Centre,
                                        math::DoubleVector::Zero());
            bounds.StoreRelativeFloat4(view.Origin, records[0].Bound, records[1].Bound, records[2].Bound, records[3].Bound, boundRadii);

            for (uint32_t lane = 0u; lane < 4u; ++lane)
            {
                const LodPatch& leaf = *batch[lane];
                records[lane].Node = math::shader_host::UInt4{ leaf.Face, leaf.Level | (leaf.CoarserEdges << 8u), leaf.X, leaf.Y };
            }

            std::memcpy(patchScratch.data() + sizeof(HostTerrainPatch) * first, records.data(), sizeof(HostTerrainPatch) * lanes);
        }

        report.Uploaded = count;
        frame.Counts = math::shader_host::UInt4{ count, inputs.ShowLevels ? 1u : 0u, static_cast<uint32_t>(inputs.Overlay), 0u };

        const std::span<const std::byte> patchBytes{ patchScratch.data(), sizeof(HostTerrainPatch) * count };
        const RhiBufferResourceData frameData{ .Data = std::as_bytes(std::span{ &frame, 1 }), .DestinationOffset = 0u };
        const RhiBufferResourceData patchData{ .Data = patchBytes, .DestinationOffset = 0u };
        const rhi::OperationFuture frameWrite = resources->SetBufferData(frameRing[ring], std::span{ &frameData, 1 }, {});
        (void)resources->Wait(frameWrite, k_ResourceTimeoutNs);

        if (count > 0u)
        {
            const rhi::OperationFuture patchWrite = resources->SetBufferData(patchRing[ring], std::span{ &patchData, 1 }, {});
            (void)resources->Wait(patchWrite, k_ResourceTimeoutNs);
        }

        graph.Supply(k_TerrainFrame, resources->ReferenceResource(frameRing[ring]));
        graph.Supply(k_TerrainPatches, resources->ReferenceResource(patchRing[ring]));
    }

    const TerrainLodReport& TerrainResources::Report() const noexcept
    {
        return report;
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

        heightsCreation = rhi::ResourceFuture<GraphicsResource>{};
        drainageCreation = rhi::ResourceFuture<GraphicsResource>{};
        basaltCreation = rhi::ResourceFuture<GraphicsResource>{};
        destroy(heights);
        destroy(drainageImage);
        destroy(basaltImage);

        for (int32_t slot = 0; slot < k_TerrainUploadSlots; ++slot)
        {
            destroy(frameRing[slot]);
            destroy(patchRing[slot]);
        }
    }

    void DeclareTerrain(loom::GraphBuilder& graph)
    {
        graph.Import(loom::BufferImportDeclaration{ .Key = k_TerrainFrame, .ByteSize = sizeof(HostTerrainFrame) });
        graph.Import(loom::BufferImportDeclaration
        {
            .Key = k_TerrainPatches,
            .ByteSize = static_cast<int64_t>(sizeof(HostTerrainPatch) * k_TerrainMaxPatches),
        });

        const loom::ImageExpectation heightsExpectation =
            loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::R32Float, static_cast<int32_t>(geo::k_HealpixFaceCount));
        graph.Import(loom::ImportDeclaration{ .Key = k_Heights, .Expectation = heightsExpectation });
        const loom::ImageExpectation drainageExpectation =
            loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA32Float, static_cast<int32_t>(geo::k_HealpixFaceCount));
        graph.Import(loom::ImportDeclaration{ .Key = k_Drainage, .Expectation = drainageExpectation });
        graph.Import(loom::ImportDeclaration{ .Key = k_Basalt, .Expectation = heightsExpectation });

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

            pass.MeshShaders("PlanetTerrain", "PlanetTerrainTS", "PlanetTerrainMS", "PlanetTerrainGBufferFS");
            pass.Bind("TerrainFrame", k_TerrainFrame);
            pass.Bind("TerrainPatches", k_TerrainPatches);
            pass.Bind("Heights", k_Heights);
            pass.Bind("Drainage", k_Drainage);
            pass.Bind("Basalt", k_Basalt);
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
            // a fixed launch: groups past the patch count find no patch and launch no meshlets
            pass.DrawMeshTasks(static_cast<int32_t>(k_TaskGroups), 1, 1);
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
