#include "OceanFrameData.hpp"

#include "math/Math.hpp"
#include <algorithm>
#include <cmath>

namespace ocean
{

    namespace
    {
        constexpr std::array<math::Float2, 8> k_Halton8
        {
            math::Float2{ 0.0f, -0.33333334f },
            math::Float2{ -0.5f, 0.33333334f },
            math::Float2{ 0.5f, -0.7777778f },
            math::Float2{ -0.75f, -0.11111111f },
            math::Float2{ 0.25f, 0.5555556f },
            math::Float2{ -0.25f, -0.5555556f },
            math::Float2{ 0.75f, 0.11111111f },
            math::Float2{ -0.875f, 0.7777778f },
        };

        constexpr float k_EarthRadiusMeters{ 6371000.0f };
        constexpr math::Float3 k_WaterScatterColorAp1{ 0.02f, 0.15f, 0.2f };
        constexpr math::Float3 k_SeabedTintAp1{ 0.6f, 0.5f, 0.4f };
        // open-ocean remote-sensing reflectance, in sr^-1
        constexpr math::Float3 k_OpenOceanReflectanceAp1{ 0.0003f, 0.0018f, 0.0060f };

        bool JitterEnabled(const TemporalSettings& temporal) noexcept
        {
            return temporal.UseTaa && !temporal.RepeatableFrames;
        }

        float ComputeCascade0WarpAngle(const SeaState& state) noexcept
        {
            constexpr float k_DegToRad = 3.14159265358979323846f / 180.0f;
            const float windRad = state.WindDirection * k_DegToRad;
            const float swellRad = state.SwellDirection * k_DegToRad;
            const float swellEnergy = std::max(0.0f, state.SwellHeight) * std::max(0.0f, state.SwellHeight);

            if (swellEnergy <= 1.0e-6f)
            {
                return windRad;
            }

            const WindSeaPhysics wind = ResolveWind(state);
            const float u10 = std::max(0.0f, wind.WindSpeed);
            // Deep-water Pierson-Moskowitz height and peak wavelength estimate, damped by fetch openness
            const float opennessScale = 0.45f + 0.55f * std::clamp(state.Openness, 0.0f, 1.0f);
            const float windHeight = 0.0246f * u10 * u10 * opennessScale;
            const float windPeakWavelength = 0.85f * u10 * u10 * opennessScale;
            // Cascade 0 covers 105-600 m; weight wind energy by how much of its peak reaches this band
            const float bandWeight = std::clamp((windPeakWavelength - 55.0f) / (140.0f - 55.0f), 0.0f, 1.0f);
            const float windEnergy0 = windHeight * windHeight * bandWeight;

            // Double-angle orientation average: invariant to 180-degree flips (wind vs opposing swell share an axis)
            const float c2 = windEnergy0 * std::cos(2.0f * windRad) + swellEnergy * std::cos(2.0f * swellRad);
            const float s2 = windEnergy0 * std::sin(2.0f * windRad) + swellEnergy * std::sin(2.0f * swellRad);

            float axis = (swellEnergy > windEnergy0) ? swellRad : windRad;

            if ((c2 * c2 + s2 * s2) > 1.0e-8f)
            {
                axis = 0.5f * std::atan2(s2, c2);
            }

            // the average gives an axis, wrapped to (-90, 90] degrees. The warp is not symmetric under a half turn, so
            // take the direction on that axis nearest the wind: the angle then moves smoothly with the sliders and
            // matches the no-swell result
            constexpr float k_Pi = 3.14159265358979323846f;
            const float offWind = std::remainder(axis - windRad, 2.0f * k_Pi);

            if (std::abs(offWind) > 0.5f * k_Pi)
            {
                axis += k_Pi;
            }

            return windRad + std::remainder(axis - windRad, 2.0f * k_Pi);
        }

        // packs up to eight per-cascade values into the shader's float4[2]
        void PackCascadeValues(const std::array<float, k_SurfaceCascadeCount>& values, math::Float4 (&packed)[2]) noexcept
        {
            std::array<float, 8> padded{};
            std::copy(values.begin(), values.end(), padded.begin());
            packed[0] = math::Float4{ padded[0], padded[1], padded[2], padded[3] };
            packed[1] = math::Float4{ padded[4], padded[5], padded[6], padded[7] };
        }

        uint32_t AsUint(bool value) noexcept
        {
            return value ? 1u : 0u;
        }
    }

    ViewFrame BuildViewFrame(const CameraFrame& camera,
                             const TemporalSettings& temporal,
                             uint64_t frame_number,
                             const ViewHistory& previous) noexcept
    {
        ViewFrame result{};
        result.JitteredViewProjection = camera.ViewProjection;

        if (JitterEnabled(temporal))
        {
            const math::Float2 sample = k_Halton8[frame_number % k_Halton8.size()];
            result.JitterNdc = math::Float2{ (sample.x / camera.Extent.x) * 2.0f, (sample.y / camera.Extent.y) * 2.0f };

            // clip.xy += clip.w * jitter, so the jitter is a constant offset in NDC
            math::Matrix jittered = math::ToMatrix(camera.ViewProjection);
            const math::Vector row3 = jittered.GetRow(3);
            jittered.SetRow(0, jittered.GetRow(0) + row3 * result.JitterNdc.x);
            jittered.SetRow(1, jittered.GetRow(1) + row3 * result.JitterNdc.y);
            result.JitteredViewProjection = math::FromMatrix<math::Float4x4>(jittered);
        }

        result.Next = ViewHistory{ .ViewProjection = result.JitteredViewProjection, .JitterNdc = result.JitterNdc, .Valid = true };
        result.Previous = previous.Valid ? previous : result.Next;
        return result;
    }

    math::Float3 SunDirectionFromAngles(float elevation, float azimuth) noexcept
    {
        const float cosElevation = std::cos(elevation);
        return math::Float3{ std::sin(azimuth) * cosElevation, std::sin(elevation), std::cos(azimuth) * cosElevation };
    }

    HostViewParameters BuildViewParameters(const ViewFrame& view,
                                           const CameraFrame& camera,
                                           double simulation_time,
                                           const OceanSettings& settings,
                                           const CascadeTerms& cascades,
                                           const FoamViewTerms& foam,
                                           const LightingTerms& lighting) noexcept
    {
        HostViewParameters result{};
        result.ViewProjection = view.JitteredViewProjection;
        result.InvViewProjection = math::FromMatrix<math::Float4x4>(math::ToMatrix(view.JitteredViewProjection).Inverse());
        result.PrevViewProjection = view.Previous.ViewProjection;
        result.CameraPositionTime = math::Float4{ camera.Position.x, camera.Position.y, camera.Position.z,
            static_cast<float>(simulation_time) };
        result.ViewportDims = camera.Extent;
        result.InvViewportDims = math::Float2{ 1.0f / std::max(camera.Extent.x, 1.0f), 1.0f / std::max(camera.Extent.y, 1.0f) };

        std::array<float, k_SurfaceCascadeCount> cascadeWeights{};

        for (int32_t cascade = 0; cascade < k_SurfaceCascadeCount; ++cascade)
        {
            cascadeWeights[cascade] = settings.Sea.CascadeEnabled[cascade] ? 1.0f : 0.0f;
        }

        PackCascadeValues(cascades.LengthScales, result.LengthScales);
        PackCascadeValues(cascadeWeights, result.CascadeWeights);
        PackCascadeValues(settings.Sea.FoamWeights, result.FoamWeights);

        const SurfaceSettings& surface = settings.Surface;
        const DebugSettings& debug = settings.Debug;
        result.SunDirectionSeabedDepth = math::Float4{ lighting.SunDirection.x, lighting.SunDirection.y,
            lighting.SunDirection.z, settings.Sea.SeabedDepth };
        result.LodParameters = math::Float4{ surface.LodScale, static_cast<float>(cascades.Size),
            settings.Sea.RotateCascades ? 1.0f : 0.0f, static_cast<float>(debug.SurfaceDebugMode) };
        result.WhitecapParameters = math::Float4{ settings.Sea.State.WhitecapThreshold, settings.Sea.State.FoamAmount,
            settings.Sea.State.CrestSharpness, 0.0f };
        result.PersistentFoamParameters = foam.PersistentFoamParameters;
        result.FoamDrift = foam.FoamDrift;
        result.FoamResidualParameters = foam.FoamResidualParameters;
        result.ShadingParameters = math::Float4{ surface.UnderwaterFoam, surface.SunSpecular,
            static_cast<float>(debug.AtmosphereDebugMode), static_cast<float>(debug.SsrDebugMode) };
        constexpr float k_DegToRad = 3.14159265358979323846f / 180.0f;
        const float cascade0WarpAngle = ComputeCascade0WarpAngle(settings.Sea.State);
        const float cascade1WarpAngle = settings.Sea.State.WindDirection * k_DegToRad;
        result.FoamTextureParameters = math::Float4{ surface.FoamAlbedoGain, surface.FoamNormalStrength,
            cascade0WarpAngle, cascade1WarpAngle };
        result.FoamTextureTint = math::Float4{ foam.MaterialTint.x, foam.MaterialTint.y, foam.MaterialTint.z, 0.0f };

        // culling uses the camera's own frustum, not the jittered one
        const std::array<math::Float4, 6> planes = math::ExtractFrustumPlanes(camera.ViewProjection, true);
        std::copy(planes.begin(), planes.end(), std::begin(result.FrustumPlanes));
        return result;
    }

    HostFrameConstants BuildFrameConstants(const ViewFrame& view,
                                           const OceanSettings& settings,
                                           const LightingTerms& lighting) noexcept
    {
        const SurfaceSettings& surface = settings.Surface;
        const LightingSettings& light = settings.Lighting;
        const TemporalSettings& temporal = settings.Temporal;
        const MorphConstants morph = ComputeMorphConstants(surface.Cdlod);

        HostFrameConstants result{};
        std::copy(lighting.SkyShCoeffs.begin(), lighting.SkyShCoeffs.end(), std::begin(result.SkyShCoeffs));
        result.SunRadianceAp1 = lighting.SunRadianceAp1;
        result.FoamRoughnessScale = surface.FoamRoughnessScale;
        result.WaterScatterColorAp1 = k_WaterScatterColorAp1;
        result.SssStrength = light.SssStrength;
        result.SeabedTintAp1 = k_SeabedTintAp1;
        result.SeabedRoughnessScale = surface.SeabedRoughnessScale;
        result.UseCdlod = AsUint(surface.UseCdlod);
        result.UseSkyTexture = 1u;
        result.SkyIntensityScale = light.SkyIntensityScale;
        result.LeadrSlopeVarianceScale = surface.LeadrSlopeVarianceScale;
        result.JitterOffsetNdc = view.JitterNdc;
        result.PrevJitterOffsetNdc = view.Previous.JitterNdc;
        result.UseBrunetonAtmosphere = AsUint(light.UseBrunetonAtmosphere);
        result.UseDeferredPath = 1u;
        result.UseSpecularAa = AsUint(surface.UseSpecularAa);

        // without jitter TAA only blends a frame with older copies of itself, so the resolve writes this frame alone
        result.UseTaa = AsUint(JitterEnabled(temporal));
        result.SpecularAaStrength = surface.SpecularAaStrength;
        result.SsrIntensity = light.SsrIntensity;
        result.SunGlintStrength = light.SunGlintStrength;
        result.TaaBlendAlpha = temporal.TaaBlendAlpha;
        result.AutoExposureSpeed = temporal.AutoExposureSpeed;
        result.WaterLeavingReflectanceAp1 = k_OpenOceanReflectanceAp1;
        result.BodyReflectanceScale = light.BodyReflectanceScale;
        result.UseCrestModulation = AsUint(surface.UseCrestModulation);
        result.CrestModulationStrength = surface.CrestModulationStrength;
        const float finestPatchSize =
            surface.Cdlod.WorldExtent / static_cast<float>(1u << surface.Cdlod.MaxLevel);
        const float baseGridCount = static_cast<float>(std::max(surface.Cdlod.BaseGridCount, 1u));
        const float defaultMinQuadSize = finestPatchSize / baseGridCount;
        const float defaultQuadSizePerMeter =
            1.0f / (2.0f * std::max(surface.Cdlod.LodDistanceScale, 0.01f) * baseGridCount);
        const float defaultMaxHorizDisplacement = std::max(surface.Cdlod.MaxWaveHeight, 1.0f);

        result.CdlodMinQuadSize =
            (surface.CdlodMinQuadSize > 0.0f) ? surface.CdlodMinQuadSize : defaultMinQuadSize;
        result.CdlodQuadSizePerMeter =
            (surface.CdlodQuadSizePerMeter > 0.0f) ? surface.CdlodQuadSizePerMeter : defaultQuadSizePerMeter;
        result.CdLodMaxHorizDisplacement =
            (surface.CdlodMaxHorizDisplacement > 0.0f) ? surface.CdlodMaxHorizDisplacement : defaultMaxHorizDisplacement;
        result.PlanetRadius = k_EarthRadiusMeters;
        result.MorphStartPerScale = morph.StartPerScale;
        result.InvMorphRangePerScale = morph.InvRangePerScale;
        return result;
    }

}
