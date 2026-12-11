#pragma once
#ifndef DIAMOND_DOGS_ATMOSPHERE_LOOM_HPP
#define DIAMOND_DOGS_ATMOSPHERE_LOOM_HPP
#include "Atmosphere.host.hpp"
#include "LoomKeys.hpp"
#include "math/Math.hpp"
#include <cstdint>

namespace loom
{
    class Graph;
    class GraphBuilder;
}

namespace ocean
{
    struct AtmosphereSettings
    {
        float RayleighScale{ 1.0f };
        float MieScale{ 1.0f };
        float OzoneScale{ 1.0f };
        float MieAnisotropy{ 0.8f };
        float GroundAlbedo{ 0.3f };
        float AerialPerspectiveMaxDistanceKm{ 32.0f };
        float SolarIlluminance{ 12.0f };
        float SunDiskMultiplier{ 20.0f };
    };

    using HostHillaireAtmosphereParams =
        atmosphere_shaders::HillaireAtmosphereParameters<atmosphere_shaders::CookProfile::Spirv,
                                                         lodestone::LayoutRule::Std140>;
    using HostHillaireLightingData =
        atmosphere_shaders::HillaireLightingData<atmosphere_shaders::CookProfile::Spirv,
                                                 lodestone::LayoutRule::Std430>;
    using HostSkyViewParams =
        atmosphere_shaders::HillaireAtmosphere::HillaireSkyViewCS::Params<atmosphere_shaders::CookProfile::Spirv>;
    using HostAerialPerspectiveParams =
        atmosphere_shaders::HillaireAtmosphere::HillaireAerialPerspectiveCS::Params<atmosphere_shaders::CookProfile::Spirv>;
    using HostSkyIrradianceParams =
        atmosphere_shaders::HillaireAtmosphere::HillaireSkyIrradianceCS::Params<atmosphere_shaders::CookProfile::Spirv>;

    enum class AtmosphereMode : uint8_t
    {
        Invalid = 0,
        Disabled = 1,
        Hillaire = 2,
    };

    struct OceanAtmosphereDeclaration
    {
        loom::ResourceKey<loom::Buffer> AtmosphereParams;
        loom::ResourceKey<loom::Sampler> LinearClampSampler;
        loom::ResourceKey<loom::Sampler> SkyViewSampler;
        AtmosphereMode Mode{ AtmosphereMode::Hillaire };
    };

    [[nodiscard]] HostHillaireAtmosphereParams BuildHillaireAtmosphereParams(const AtmosphereSettings& settings) noexcept;

    // Declares the Hillaire (2020) planetary atmosphere sequence: Transmittance (256x64) and MultiScatter (32x32)
    // run WhenInputsChange; SkyView (200x100), AerialPerspective (32^3 frustum), and SkyIrradiance (L2 SH + sun
    // radiance in AP1) run EveryFrame.
    class OceanAtmosphereGraph
    {
    public:
        static void Declare(loom::GraphBuilder& graph, const OceanAtmosphereDeclaration& declaration);

        static void SetFrameParams(loom::Graph& graph,
                                   const math::Float4x4& inv_view_projection,
                                   const math::Float3& camera_position_meters,
                                   const math::Float3& sun_direction);

        [[nodiscard]] static loom::ResourceKey<loom::Image> TransmittanceLutKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> MultiScatterLutKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> SkyViewLutKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Image> AerialPerspectiveLutKey() noexcept;
        [[nodiscard]] static loom::ResourceKey<loom::Buffer> AtmosphereLightingKey() noexcept;

        [[nodiscard]] static loom::PassKey TransmittancePassKey() noexcept;
        [[nodiscard]] static loom::PassKey MultiScatterPassKey() noexcept;
        [[nodiscard]] static loom::PassKey SkyViewPassKey() noexcept;
        [[nodiscard]] static loom::PassKey AerialPerspectivePassKey() noexcept;
        [[nodiscard]] static loom::PassKey SkyIrradiancePassKey() noexcept;
        [[nodiscard]] static loom::AnchorKey GetAnchor() noexcept;
    };
}

#endif // !DIAMOND_DOGS_ATMOSPHERE_LOOM_HPP
