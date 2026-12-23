#include "PlanetSky.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "ImageDataFormats.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "PlanetCamera.hpp"
#include "PlanetView.host.hpp"
#include "ResourceContext.hpp"
#include "ResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "SceneDeferredLoom.hpp"
#include "SequenceBuilder.hpp"
#include "gli/format.hpp"
#include "gli/load.hpp"
#include "gli/texture_cube.hpp"
#include "gli/type.hpp"
#include "math/MathStorage.hpp"
#include <algorithm>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <gli/gli.hpp>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <format>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace planet_view
{
    namespace
    {
        namespace host = planet_view_shaders;
        using HostStarsParams = host::PlanetStars::PlanetStarsCS::Params<host::CookProfile::Spirv>;

        constexpr loom::ResourceKey<loom::Image> k_StarCube{ "Planet.Stars.Cube" };
        constexpr loom::ResourceKey<loom::Sampler> k_StarCubeSampler{ "Planet.Stars.CubeSampler" };
        constexpr loom::SequenceKey k_StarsSequence{ "Planet.Stars.Sequence" };
        constexpr loom::PassKey k_StarsPass{ "Planet.Stars" };
        constexpr loom::AnchorKey k_StarsDone{ "Planet.Stars.Done" };
        constexpr loom::ParamsKey<HostStarsParams> k_StarsParams{ "Planet.Stars.Params" };

        constexpr ImageFormat k_Bc6hUfloat{ ImageComponentFormats::BC6H, ImageDataType::UFloat };
        constexpr uint32_t k_CubeFaces = 6u;
        // the black stand-in: one BC6H block per face; an all-zero block decodes to black
        constexpr int32_t k_BlackFaceSize = 4;
        constexpr size_t k_Bc6hBlockBytes = 16u;

        // One mip level of one face, as the upload reads it
        struct FaceLevelData
        {
            std::span<const std::byte> Bytes;
            int32_t Face;
            int32_t Level;
            int32_t Size;
        };

        [[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateCube(ResourceContext& resource_context,
                                                                       int32_t face_size,
                                                                       int32_t levels,
                                                                       std::span<const FaceLevelData> data)
        {
            std::vector<RhiImageResourceData> uploads;
            uploads.reserve(data.size());

            for (const FaceLevelData& faceLevel : data)
            {
                uploads.push_back(RhiImageResourceData
                {
                    .Data = faceLevel.Bytes,
                    .Width = faceLevel.Size,
                    .Height = faceLevel.Size,
                    .ArrayLayer = faceLevel.Face,
                    .NumLayers = 1,
                    .MipLevel = faceLevel.Level,
                    .NumMips = 1,
                    .X = 0,
                    .Y = 0,
                    .Z = 0,
                    .Depth = 1,
                });
            }

            ImageViewCreateInfo view{};
            view.ViewType = ImageViewType::Cube;
            view.Range = ImageRange{ .AspectMask = ImageAspectFlags::Color,
                                     .BaseMipLevel = 0u,
                                     .LevelCount = static_cast<uint32_t>(levels),
                                     .BaseArrayLayer = 0u,
                                     .LayerCount = k_CubeFaces };

            const ImageCreateInfo info
            {
                .Domain = ResourceDomain::GPUOnly,
                .Flags = {},
                .Type = ImageType::Type2D,
                .Format = k_Bc6hUfloat,
                .Usage = ImageUsageBits::SampledImage | ImageUsageBits::ComputeShaderSRV,
                .Width = static_cast<uint32_t>(face_size),
                .Height = static_cast<uint32_t>(face_size),
                .Depth = 1u,
                .MipLevels = static_cast<uint32_t>(levels),
                .ArrayLayers = k_CubeFaces,
                .SampleCount = 1u,
                .ViewInfo = view,
                .SamplerInfo = std::nullopt,
                .Name = "Planet.Stars.Cube",
            };

            return resource_context.CreateImage(info, std::span{ uploads }, ImageUsageBits::ComputeShaderSRV);
        }

        [[nodiscard]] std::expected<gli::texture_cube, std::string> ReadKtx(const std::filesystem::path& path)
        {
            std::error_code error;

            if (!std::filesystem::exists(path, error))
            {
                return std::unexpected(std::format("--sky: {} is missing", path.string()));
            }

            // gli returns an empty texture on any failure
            gli::texture_cube cube{ gli::load(path.string()) };

            if (cube.empty())
            {
                return std::unexpected(std::format("--sky: {} is not a KTX cube map that gli can read", path.string()));
            }

            if (cube.format() != gli::FORMAT_RGB_BP_UFLOAT_BLOCK16)
            {
                return std::unexpected(std::format("--sky: {} has gli format {}; megapack cube writes BC6H unsigned ({})",
                                                   path.string(),
                                                   static_cast<int32_t>(cube.format()),
                                                   static_cast<int32_t>(gli::FORMAT_RGB_BP_UFLOAT_BLOCK16)));
            }

            const gli::extent2d extent = cube.extent(0u);
            const int32_t fullChain = static_cast<int32_t>(std::bit_width(static_cast<uint32_t>(extent.x)));

            if (extent.x != extent.y || static_cast<int32_t>(cube.levels()) != fullChain)
            {
                return std::unexpected(std::format("--sky: {} is {}x{} with {} levels; a square face with a full mip chain is needed",
                                                   path.string(), extent.x, extent.y, cube.levels()));
            }

            return cube;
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
    }

    std::expected<StarCube, std::string> StarCube::Load(ResourceContext& resource_context,
                                                        const std::optional<std::filesystem::path>& path)
    {
        if (!path.has_value())
        {
            const std::array<std::byte, k_Bc6hBlockBytes> blackBlock{};
            std::array<FaceLevelData, k_CubeFaces> faces{};

            for (uint32_t face = 0u; face < k_CubeFaces; ++face)
            {
                faces[face] = FaceLevelData{ .Bytes = blackBlock, .Face = static_cast<int32_t>(face), .Level = 0, .Size = k_BlackFaceSize };
            }

            return StarCube{ resource_context, CreateCube(resource_context, k_BlackFaceSize, 1, faces), k_BlackFaceSize };
        }

        std::expected<gli::texture_cube, std::string> ktx = ReadKtx(*path);

        if (!ktx.has_value())
        {
            return std::unexpected(ktx.error());
        }

        const int32_t faceSize = ktx->extent(0u).x;
        const int32_t levels = static_cast<int32_t>(ktx->levels());
        std::vector<FaceLevelData> data;
        data.reserve(static_cast<size_t>(levels) * k_CubeFaces);

        for (uint32_t face = 0u; face < k_CubeFaces; ++face)
        {
            for (int32_t level = 0; level < levels; ++level)
            {
                const std::byte* bytes = static_cast<const std::byte*>(ktx->data(0u, face, static_cast<size_t>(level)));
                data.push_back(FaceLevelData
                {
                    .Bytes = std::span{ bytes, ktx->size(static_cast<size_t>(level)) },
                    .Face = static_cast<int32_t>(face),
                    .Level = level,
                    .Size = std::max(1, faceSize >> level),
                });
            }
        }

        return StarCube{ resource_context, CreateCube(resource_context, faceSize, levels, data), faceSize };
    }

    StarCube::StarCube(ResourceContext& resource_context,
                       rhi::ResourceFuture<GraphicsResource>&& cube,
                       int32_t face_size) noexcept :
        resources{ &resource_context },
        creation{ std::move(cube) },
        faceSize{ face_size }
    {}

    StarCube::StarCube(StarCube&& other) noexcept :
        resources{ other.resources },
        creation{ std::move(other.creation) },
        image{ std::exchange(other.image, GraphicsResource::Null()) },
        faceSize{ other.faceSize }
    {}

    StarCube& StarCube::operator=(StarCube&& other) noexcept
    {
        if (this != &other)
        {
            Destroy();
            resources = other.resources;
            creation = std::move(other.creation);
            image = std::exchange(other.image, GraphicsResource::Null());
            faceSize = other.faceSize;
        }

        return *this;
    }

    StarCube::~StarCube()
    {
        Destroy();
    }

    void StarCube::Supply(loom::Graph& graph)
    {
        graph.Supply(k_StarCube, std::move(creation), ImageUsageBits::ComputeShaderSRV);
    }

    void StarCube::ReclaimFrom(const loom::Graph& graph) noexcept
    {
        image = graph.ImageOf(k_StarCube);
    }

    void StarCube::Destroy()
    {
        creation = rhi::ResourceFuture<GraphicsResource>{};

        if (static_cast<bool>(image))
        {
            (void)resources->DestroyResource(image);
            image = GraphicsResource::Null();
        }
    }

    int32_t StarCube::FaceSize() const noexcept
    {
        return faceSize;
    }

    void DeclareStars(loom::GraphBuilder& graph,
                      loom::AnchorKey after_lighting,
                      loom::ResourceKey<loom::Buffer> atmosphere_params,
                      loom::ResourceKey<loom::Image> transmittance_lut,
                      loom::ResourceKey<loom::Sampler> linear_sampler)
    {
        const loom::ImageExpectation cubeExpectation =
            loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::BC6HRgbUfloat, static_cast<int32_t>(k_CubeFaces));
        graph.Import(loom::ImportDeclaration{ .Key = k_StarCube, .Expectation = cubeExpectation });

        SamplerCreateInfo sampler{};
        sampler.MagFilter = ImageFilteringMode::Linear;
        sampler.MinFilter = ImageFilteringMode::Linear;
        sampler.MipFilter = ImageFilteringMode::Linear;
        sampler.AddressU = SamplerCreateInfo::AddressMode::ClampToEdge;
        sampler.AddressV = SamplerCreateInfo::AddressMode::ClampToEdge;
        sampler.AddressW = SamplerCreateInfo::AddressMode::ClampToEdge;
        sampler.Name = "Planet.Stars.CubeSampler";
        graph.Declare(loom::SamplerDeclaration{ .Key = k_StarCubeSampler, .CreateInfo = sampler });

        const auto starsDispatch = [=](loom::DispatchBuilder& pass)
        {
            using Scene = scene::SceneDeferredGraph;

            pass.Shader("PlanetStars", "PlanetStarsCS");
            pass.Bind("StarsAtmosphereParams", atmosphere_params);
            pass.Bind("StarsClass", Scene::ClassKey());
            pass.Bind("StarsTransmittanceLut", transmittance_lut);
            pass.Bind("StarsLinearSampler", linear_sampler);
            pass.Bind("StarCube", k_StarCube);
            pass.Bind("StarCubeSampler", k_StarCubeSampler);
            pass.Bind("StarsSceneColor", Scene::SceneColorKey());
            pass.Params(k_StarsParams);
            pass.DispatchThreadsOver(Scene::SceneColorKey());
        };

        const auto starsSequence = [&starsDispatch, after_lighting](loom::SequenceBuilder& sequence)
        {
            sequence.After(after_lighting);
            sequence.AddDispatch(k_StarsPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, starsDispatch);
            sequence.ExposeAnchor(k_StarsDone);
        };

        graph.AddSequence(k_StarsSequence, starsSequence);
    }

    void SetStarsParams(loom::Graph& graph, const StarsFrameInputs& inputs)
    {
        // the view rotation's rows are the view axes in planet coordinates, so its transpose turns view vectors into
        // planet axes. A rotation leaves w alone, so it goes after the inverse projection.
        Double4x4 planetAxesFromView{};

        for (size_t row = 0u; row < 3u; ++row)
        {
            for (size_t column = 0u; column < 3u; ++column)
            {
                planetAxesFromView[row][column] = inputs.View.Rotation[column][row];
            }
        }

        planetAxesFromView[3][3] = 1.0;

        HostStarsParams params{};
        WriteRows(params.Push.ClipToPlanetAxes, Multiply(planetAxesFromView, Inverse(inputs.JitteredViewProjection)));

        const math::Float3 up = inputs.View.Rotation[1].ToFloat3();
        params.Push.UpPlanet = math::Float4{ up.x, up.y, up.z, 0.0f };

        // one pixel's angle against one cube texel's angle (a face spans pi / 2), at the screen centre
        const double pixelAngle = 2.0 * std::tan(0.5 * inputs.FieldOfView) / static_cast<double>(inputs.Height);
        const double texelAngle = 0.5 * std::numbers::pi / static_cast<double>(inputs.FaceSize);
        const double level = std::max(0.0, std::log2(pixelAngle / texelAngle));

        params.Push.Settings = math::Float4{ inputs.RadianceScale,
                                             static_cast<float>(inputs.Altitude),
                                             inputs.InsideAtmosphere ? 1.0f : 0.0f,
                                             static_cast<float>(level) };
        params.Push.Dimensions = { inputs.Width, inputs.Height };
        params.Push.InvDimensions = math::Float2{ 1.0f / static_cast<float>(inputs.Width), 1.0f / static_cast<float>(inputs.Height) };
        graph.Set(k_StarsParams, params);
    }

    loom::AnchorKey StarsDoneAnchor() noexcept
    {
        return k_StarsDone;
    }
}
