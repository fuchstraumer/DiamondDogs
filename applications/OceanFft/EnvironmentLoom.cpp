#include "EnvironmentLoom.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "OceanSettings.hpp"
#include "PassBuilders.hpp"
#include "SequenceBuilder.hpp"
#include <cstdint>
#include <cstring>

namespace ocean
{
    namespace
    {
        namespace host = ocean_fft_shaders::HillaireAtmosphere;

        constexpr int32_t k_TransmittanceWidth = 256;
        constexpr int32_t k_TransmittanceHeight = 64;
        constexpr int32_t k_MultiScatterSize = 32;
        constexpr int32_t k_SkyViewWidth = 200;
        constexpr int32_t k_SkyViewHeight = 100;
        constexpr int32_t k_AerialPerspectiveSize = 32;

        // Earth atmosphere constants (Hillaire 2020, Table 1; units in km and km^-1, linear Rec.709)
        constexpr float k_EarthGroundRadiusKm = 6360.0f;
        constexpr float k_EarthTopRadiusKm = 6460.0f;
        constexpr float k_RayleighScaleHeightKm = 8.0f;
        constexpr float k_MieScaleHeightKm = 1.2f;
        constexpr float k_OzoneCenterAltitudeKm = 25.0f;
        constexpr float k_OzoneHalfWidthKm = 15.0f;
        constexpr float k_SunAngularRadiusRad = 0.004675f; // ~0.535 deg full diameter

        constexpr loom::ResourceKey<loom::Image> TransmittanceLut{ "Ocean.Atmosphere.TransmittanceLut" };
        constexpr loom::ResourceKey<loom::Image> MultiScatterLut{ "Ocean.Atmosphere.MultiScatterLut" };
        constexpr loom::ResourceKey<loom::Image> SkyViewLut{ "Ocean.Atmosphere.SkyViewLut" };
        constexpr loom::ResourceKey<loom::Image> AerialPerspectiveLut{ "Ocean.Atmosphere.AerialPerspectiveLut" };
        constexpr loom::ResourceKey<loom::Buffer> AtmosphereLighting{ "Ocean.Atmosphere.Lighting" };

        constexpr loom::SequenceKey AtmosphereSequence{ "Ocean.Atmosphere.Sequence" };
        constexpr loom::AnchorKey AtmosphereDoneAnchor{ "Ocean.Atmosphere.Done" };

        constexpr loom::PassKey TransmittancePass{ "Ocean.Atmosphere.Transmittance" };
        constexpr loom::PassKey MultiScatterPass{ "Ocean.Atmosphere.MultiScatter" };
        constexpr loom::PassKey SkyViewPass{ "Ocean.Atmosphere.SkyView" };
        constexpr loom::PassKey AerialPerspectivePass{ "Ocean.Atmosphere.AerialPerspective" };
        constexpr loom::PassKey SkyIrradiancePass{ "Ocean.Atmosphere.SkyIrradiance" };

        constexpr loom::ParamsKey<HostSkyViewParams> SkyViewParams{ "Ocean.Atmosphere.SkyViewParams" };
        constexpr loom::ParamsKey<HostAerialPerspectiveParams> AerialPerspectiveParams{ "Ocean.Atmosphere.AerialPerspectiveParams" };
        constexpr loom::ParamsKey<HostSkyIrradianceParams> SkyIrradianceParams{ "Ocean.Atmosphere.SkyIrradianceParams" };

        [[nodiscard]] loom::ImageDeclaration FixedLut2D(loom::ResourceKey<loom::Image> key,
                                                        int32_t width,
                                                        int32_t height,
                                                        loom::ResourceLifetime lifetime) noexcept;
        [[nodiscard]] loom::ImageDeclaration FixedLut3D(loom::ResourceKey<loom::Image> key,
                                                        int32_t width,
                                                        int32_t height,
                                                        int32_t depth,
                                                        loom::ResourceLifetime lifetime) noexcept;
    }

    HostHillaireAtmosphereParams BuildHillaireAtmosphereParams(const AtmosphereSettings& settings) noexcept
    {
        HostHillaireAtmosphereParams params{};
        params.RayleighScatteringScaleHeight = math::Float4
        {
            5.802e-3f * settings.RayleighScale,
            13.558e-3f * settings.RayleighScale,
            33.1e-3f * settings.RayleighScale,
            k_RayleighScaleHeightKm,
        };
        params.MieParameters = math::Float4
        {
            3.996e-3f * settings.MieScale,
            4.40e-3f * settings.MieScale,
            k_MieScaleHeightKm,
            settings.MieAnisotropy,
        };
        params.OzoneAbsorptionCenter = math::Float4
        {
            0.650e-3f * settings.OzoneScale,
            1.881e-3f * settings.OzoneScale,
            0.085e-3f * settings.OzoneScale,
            k_OzoneCenterAltitudeKm,
        };
        params.GroundAlbedoOzoneHalfWidth = math::Float4
        {
            settings.GroundAlbedo,
            settings.GroundAlbedo,
            settings.GroundAlbedo,
            k_OzoneHalfWidthKm,
        };
        params.PlanetAndRange = math::Float4
        {
            k_EarthGroundRadiusKm,
            k_EarthTopRadiusKm,
            settings.AerialPerspectiveMaxDistanceKm,
            k_SunAngularRadiusRad,
        };
        params.SolarIlluminanceAndDisk = math::Float4
        {
            settings.SolarIlluminance,
            settings.SolarIlluminance,
            settings.SolarIlluminance,
            settings.SunDiskMultiplier,
        };
        return params;
    }

    void OceanAtmosphereGraph::Declare(loom::GraphBuilder& graph, const OceanAtmosphereDeclaration& declaration)
    {
        if (declaration.Mode != AtmosphereMode::Hillaire)
        {
            return;
        }

        graph.Declare(FixedLut2D(TransmittanceLut,
                                 k_TransmittanceWidth,
                                 k_TransmittanceHeight,
                                 loom::ResourceLifetime::Persistent));
        graph.Declare(FixedLut2D(MultiScatterLut,
                                 k_MultiScatterSize,
                                 k_MultiScatterSize,
                                 loom::ResourceLifetime::Persistent));
        graph.Declare(FixedLut2D(SkyViewLut,
                                 k_SkyViewWidth,
                                 k_SkyViewHeight,
                                 loom::ResourceLifetime::Frame));
        graph.Declare(FixedLut3D(AerialPerspectiveLut,
                                 k_AerialPerspectiveSize,
                                 k_AerialPerspectiveSize,
                                 k_AerialPerspectiveSize,
                                 loom::ResourceLifetime::Frame));
        graph.Declare(loom::BufferDeclaration
        {
            .Key = AtmosphereLighting,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(static_cast<int64_t>(sizeof(HostHillaireLightingData))),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        const auto atmosphereSequence = [&declaration](loom::SequenceBuilder& sequence)
        {
            const auto transmittance = [&declaration](loom::DispatchBuilder& pass)
            {
                namespace ep = host::HillaireTransmittanceCS;
                pass.Shader("HillaireAtmosphere", "HillaireTransmittanceCS");
                pass.Bind(ep::HillaireParams, declaration.AtmosphereParams);
                pass.Bind(ep::TransmittanceLutOut, TransmittanceLut, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(k_TransmittanceWidth, k_TransmittanceHeight, 1);
            };

            sequence.AddDispatch(TransmittancePass,
                                 loom::RunPolicy::WhenInputsChange,
                                 loom::QueueAffinity::Graphics,
                                 transmittance);

            const auto multiScatter = [&declaration](loom::DispatchBuilder& pass)
            {
                namespace ep = host::HillaireMultiScatterCS;
                pass.Shader("HillaireAtmosphere", "HillaireMultiScatterCS");
                pass.Bind(ep::HillaireParams, declaration.AtmosphereParams);
                pass.Bind(ep::HillaireTransmittanceLut, TransmittanceLut);
                pass.Bind(ep::HillaireLinearClampSampler, declaration.LinearClampSampler);
                pass.Bind(ep::MultiScatterLutOut, MultiScatterLut, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(k_MultiScatterSize, k_MultiScatterSize, 64);
            };

            sequence.AddDispatch(MultiScatterPass,
                                 loom::RunPolicy::WhenInputsChange,
                                 loom::QueueAffinity::Graphics,
                                 multiScatter);

            const auto skyView = [&declaration](loom::DispatchBuilder& pass)
            {
                namespace ep = host::HillaireSkyViewCS;
                pass.Shader("HillaireAtmosphere", "HillaireSkyViewCS");
                pass.Bind(ep::HillaireParams, declaration.AtmosphereParams);
                pass.Bind(ep::HillaireTransmittanceLut, TransmittanceLut);
                pass.Bind(ep::HillaireMultiScatterLut, MultiScatterLut);
                pass.Bind(ep::HillaireLinearClampSampler, declaration.LinearClampSampler);
                pass.Bind(ep::SkyViewLutOut, SkyViewLut, loom::AccessModifier::WriteOnly);
                pass.Params(SkyViewParams);
                pass.DispatchThreads(k_SkyViewWidth, k_SkyViewHeight, 1);
            };

            sequence.AddDispatch(SkyViewPass,
                                 loom::RunPolicy::EveryFrame,
                                 loom::QueueAffinity::Graphics,
                                 skyView);

            const auto aerialPerspective = [&declaration](loom::DispatchBuilder& pass)
            {
                namespace ep = host::HillaireAerialPerspectiveCS;
                pass.Shader("HillaireAtmosphere", "HillaireAerialPerspectiveCS");
                pass.Bind(ep::HillaireParams, declaration.AtmosphereParams);
                pass.Bind(ep::HillaireTransmittanceLut, TransmittanceLut);
                pass.Bind(ep::HillaireMultiScatterLut, MultiScatterLut);
                pass.Bind(ep::HillaireLinearClampSampler, declaration.LinearClampSampler);
                pass.Bind(ep::AerialPerspectiveLutOut, AerialPerspectiveLut, loom::AccessModifier::WriteOnly);
                pass.Params(AerialPerspectiveParams);
                pass.DispatchThreads(k_AerialPerspectiveSize, k_AerialPerspectiveSize, 1);
            };

            sequence.AddDispatch(AerialPerspectivePass,
                                 loom::RunPolicy::EveryFrame,
                                 loom::QueueAffinity::Graphics,
                                 aerialPerspective);

            const auto skyIrradiance = [&declaration](loom::DispatchBuilder& pass)
            {
                namespace ep = host::HillaireSkyIrradianceCS;
                pass.Shader("HillaireAtmosphere", "HillaireSkyIrradianceCS");
                pass.Bind(ep::HillaireParams, declaration.AtmosphereParams);
                pass.Bind(ep::HillaireTransmittanceLut, TransmittanceLut);
                pass.Bind(ep::HillaireSkyViewLut, SkyViewLut);
                pass.Bind(ep::HillaireLinearClampSampler, declaration.SkyViewSampler);
                pass.Bind(ep::AtmosphereLightingOut, AtmosphereLighting, loom::AccessModifier::WriteOnly);
                pass.Params(SkyIrradianceParams);
                pass.DispatchThreads(8, 8, 1);
            };

            sequence.AddDispatch(SkyIrradiancePass,
                                 loom::RunPolicy::EveryFrame,
                                 loom::QueueAffinity::Graphics,
                                 skyIrradiance);

            sequence.ExposeAnchor(AtmosphereDoneAnchor);
        };

        graph.AddSequence(AtmosphereSequence, atmosphereSequence);
    }

    void OceanAtmosphereGraph::SetFrameParams(loom::Graph& graph,
                                              const math::Float4x4& inv_view_projection,
                                              const math::Float3& camera_position_meters,
                                              const math::Float3& sun_direction)
    {
        HostSkyViewParams skyParams{};
        static_assert(sizeof(skyParams.Push.InvViewProjection) == sizeof(inv_view_projection));
        std::memcpy(skyParams.Push.InvViewProjection, &inv_view_projection, sizeof(skyParams.Push.InvViewProjection));
        skyParams.Push.CameraPositionMeters =
            math::Float4{ camera_position_meters.x, camera_position_meters.y, camera_position_meters.z, 0.0f };
        skyParams.Push.SunDirection = math::Float4{ sun_direction.x, sun_direction.y, sun_direction.z, 0.0f };
        graph.Set(SkyViewParams, skyParams);

        HostAerialPerspectiveParams apParams{};
        std::memcpy(apParams.Push.InvViewProjection, &inv_view_projection, sizeof(apParams.Push.InvViewProjection));
        apParams.Push.CameraPositionMeters = skyParams.Push.CameraPositionMeters;
        apParams.Push.SunDirection = skyParams.Push.SunDirection;
        graph.Set(AerialPerspectiveParams, apParams);

        HostSkyIrradianceParams irrParams{};
        std::memcpy(irrParams.Push.InvViewProjection, &inv_view_projection, sizeof(irrParams.Push.InvViewProjection));
        irrParams.Push.CameraPositionMeters = skyParams.Push.CameraPositionMeters;
        irrParams.Push.SunDirection = skyParams.Push.SunDirection;
        graph.Set(SkyIrradianceParams, irrParams);
    }

    loom::ResourceKey<loom::Image> OceanAtmosphereGraph::TransmittanceLutKey() noexcept
    {
        return TransmittanceLut;
    }

    loom::ResourceKey<loom::Image> OceanAtmosphereGraph::MultiScatterLutKey() noexcept
    {
        return MultiScatterLut;
    }

    loom::ResourceKey<loom::Image> OceanAtmosphereGraph::SkyViewLutKey() noexcept
    {
        return SkyViewLut;
    }

    loom::ResourceKey<loom::Image> OceanAtmosphereGraph::AerialPerspectiveLutKey() noexcept
    {
        return AerialPerspectiveLut;
    }

    loom::ResourceKey<loom::Buffer> OceanAtmosphereGraph::AtmosphereLightingKey() noexcept
    {
        return AtmosphereLighting;
    }

    loom::PassKey OceanAtmosphereGraph::TransmittancePassKey() noexcept
    {
        return TransmittancePass;
    }

    loom::PassKey OceanAtmosphereGraph::MultiScatterPassKey() noexcept
    {
        return MultiScatterPass;
    }

    loom::PassKey OceanAtmosphereGraph::SkyViewPassKey() noexcept
    {
        return SkyViewPass;
    }

    loom::PassKey OceanAtmosphereGraph::AerialPerspectivePassKey() noexcept
    {
        return AerialPerspectivePass;
    }

    loom::PassKey OceanAtmosphereGraph::SkyIrradiancePassKey() noexcept
    {
        return SkyIrradiancePass;
    }

    loom::AnchorKey OceanAtmosphereGraph::GetAnchor() noexcept
    {
        return AtmosphereDoneAnchor;
    }

    namespace
    {
        loom::ImageDeclaration FixedLut2D(loom::ResourceKey<loom::Image> key,
                                          int32_t width,
                                          int32_t height,
                                          loom::ResourceLifetime lifetime) noexcept
        {
            return loom::ImageDeclaration
            {
                .Key = key,
                .Lifetime = lifetime,
                .Format = lodestone::TextureFormat::RGBA16Float,
                .Extent = loom::ExtentSource::Fixed(width, height, 1),
                .Mips = loom::MipSource::One(),
                .Layers = loom::LayerSource::Fixed(1),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            };
        }

        loom::ImageDeclaration FixedLut3D(loom::ResourceKey<loom::Image> key,
                                          int32_t width,
                                          int32_t height,
                                          int32_t depth,
                                          loom::ResourceLifetime lifetime) noexcept
        {
            return loom::ImageDeclaration
            {
                .Key = key,
                .Lifetime = lifetime,
                .Format = lodestone::TextureFormat::RGBA16Float,
                .Extent = loom::ExtentSource::Fixed(width, height, depth),
                .Mips = loom::MipSource::One(),
                .Layers = loom::LayerSource::Fixed(1),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            };
        }
    }
}
