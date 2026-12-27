#include "TerrainLoom.hpp"
#include "CaptureImport.hpp"
#include "ImageDataFormats.hpp"
#include "LoomKeys.hpp"
#include "PassStatements.hpp"
#include "PlanetCamera.hpp"
#include "ResourceFlags.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "ShaderLibraryTypes.hpp"
#include "TerrainLod.hpp"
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
#include "math/Batch.hpp"
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "math/ShaderHostTypes.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <utility>
#include <vector>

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

        [[nodiscard]] math::DoubleViewFrame ToDoubleViewFrame(const ViewFrame& view) noexcept
        {
            return math::DoubleViewFrame
            {
                .Rotation = math::Double3x3{ view.Rotation[0], view.Rotation[1], view.Rotation[2] },
                .Origin = view.Origin,
            };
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
            constexpr size_t k_Lanes = math::k_FloatLanes;
            using FloatBatch = math::Batch<float, math::k_FloatLanes>;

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

            const size_t texelCount = layers[0].size();
            std::vector<float> texels(texelCount * 4u);
            size_t texel = 0u;

            for (; texel + k_Lanes <= texelCount; texel += k_Lanes)
            {
                math::StoreInterleaved4(texels.data() + texel * 4u,
                                        FloatBatch::Load(layers[0].data() + texel),
                                        FloatBatch::Load(layers[1].data() + texel),
                                        FloatBatch::Load(layers[2].data() + texel),
                                        FloatBatch::Load(layers[3].data() + texel));
            }

            // 12 faces of (n + 2)^2 texels are not a multiple of the lanes for every n
            for (; texel < texelCount; ++texel)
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

        const std::vector<float> drainageLayers = DrainageLayers(drainage);
        drainageCreation = CreateFaceImage(resource_context, drainage.Order, drainageLayers, CommonFormats::RGBA32_Float,
                                           "Planet.Terrain.Drainage");

        // flood-basalt cover (km); a capture with none gets zeros
        const std::vector<float> basaltCells = field.FloodBasalt_km.empty() ? std::vector<float>(field.Elevation_m.size(), 0.0f)
                                                                            : field.FloodBasalt_km;
        const std::vector<float> basaltLayers = FaceLayersWithApron(field.Order, basaltCells);
        basaltCreation = CreateFaceImage(resource_context, field.Order, basaltLayers, CommonFormats::R32_Float,
                                         "Planet.Terrain.Basalt");
    }

    TerrainResources::~TerrainResources()
    {
        Destroy();
    }

    void TerrainResources::Supply(loom::Graph& graph)
    {
        graph.Supply(k_Heights, std::move(heightsCreation), k_HeightsReaders);
        graph.Supply(k_Drainage, std::move(drainageCreation), k_HeightsReaders);
        graph.Supply(k_Basalt, std::move(basaltCreation), k_HeightsReaders);
    }

    void TerrainResources::ReclaimFrom(const loom::Graph& graph) noexcept
    {
        heights = graph.ImageOf(k_Heights);
        drainageImage = graph.ImageOf(k_Drainage);
        basaltImage = graph.ImageOf(k_Basalt);
    }

    void TerrainResources::Update(loom::Graph& graph, const TerrainFrameInputs& inputs)
    {
        const ViewFrame& view = inputs.Camera.Frame;

        HostTerrainFrame frame{};

        for (size_t row = 0u; row < 3u; ++row)
        {
            const math::Float3 axis = view.Rotation[row].ToFloat3();
            frame.ViewRotation[row] = math::Float4{ axis.x, axis.y, axis.z, 0.0f };
        }

        WriteRows(frame.ViewProjection, inputs.JitteredViewProjection);
        math::WriteRows(frame.CurrentToPreviousClip,
                        math::CurrentToPreviousClipSIMD(ToDoubleViewFrame(view),
                                                        ToDoubleViewFrame(inputs.PreviousFrame),
                                                        LoadMatrix(inputs.PreviousJitteredViewProjection)));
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

        // with no patch, the empty write still tells the graph that the row has its contents
        graph.Write(k_TerrainFrame, std::as_bytes(std::span{ &frame, 1 }));
        graph.Write(k_TerrainPatches, std::span{ patchScratch }.first(sizeof(HostTerrainPatch) * count));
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
    }

    void DeclareTerrain(loom::GraphBuilder& graph)
    {
        // TerrainResources::Update writes both each frame
        loom::BufferDeclaration hostBuffer
        {
            .Key = k_TerrainFrame,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(static_cast<int64_t>(sizeof(HostTerrainFrame))),
            .Cpu = loom::CpuAccess::Upload,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        };
        graph.Declare(hostBuffer);

        hostBuffer.Key = k_TerrainPatches;
        hostBuffer.Size = loom::SizeSource::Bytes(static_cast<int64_t>(sizeof(HostTerrainPatch) * k_TerrainMaxPatches));
        graph.Declare(hostBuffer);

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
