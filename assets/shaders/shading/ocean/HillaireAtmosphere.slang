module HillaireAtmosphere;

import LodestoneAttributes;
import LodestoneShims;
import ddColor;

// Physically based planetary atmosphere rendering following:
//   - Sebastien Hillaire (2020), "A Scalable and Production Ready Sky and Atmosphere Rendering Technique",
//     EGSR 2020 / Computer Graphics Forum 39(4).
//   - Eric Bruneton and Fabrice Neyret (2008), "Precomputed Atmospheric Scattering", EGSR 2008
//     (2D transmittance LUT parameterization).
//   - Sebastien Hillaire (2015), analytical homogeneous segment integration in Frostbite.
//
// Implemented directly from the radiative transfer equations in the papers. Ray marching runs in linear
// Rec.709 (matching the Table 1 spectral coefficients) and converts final sky luminance, aerial perspective
// in-scattering, sun radiance, and L2 sky SH coefficients to scene-linear AP1 via ddColor::Rec709ToAp1.

internal static const float k_AtmoPi = 3.14159265358979323846f;
internal static const float k_AtmoInvPi = 0.31830988618379067154f;
internal static const float k_AtmoIsotropicPhase = 0.07957747154594766788f; // 1 / (4 * pi)

public static const uint k_TransmittanceWidth = 256u;
public static const uint k_TransmittanceHeight = 64u;
public static const uint k_MultiScatterSize = 32u;
public static const uint k_SkyViewWidth = 200u;
public static const uint k_SkyViewHeight = 100u;
public static const uint k_AerialPerspectiveSize = 32u;

public struct HillaireAtmosphereParameters
{
    // Rayleigh scattering at sea level (km^-1, linear Rec.709) and scale height (km)
    public float4 RayleighScatteringScaleHeight;
    // Mie scattering (km^-1), Mie absorption (km^-1), Mie scale height (km), Cornette-Shanks asymmetry g
    public float4 MieParameters;
    // Ozone absorption (km^-1, linear Rec.709) and tent center altitude (km)
    public float4 OzoneAbsorptionCenter;
    // Ground albedo (linear Rec.709) and ozone tent half-width (km)
    public float4 GroundAlbedoOzoneHalfWidth;
    // Ground radius (km), atmosphere top radius (km), aerial perspective max distance (km), sun angular radius (rad)
    public float4 PlanetAndRange;
    // Solar illuminance at top of atmosphere (linear Rec.709) and sun disk intensity multiplier
    public float4 SolarIlluminanceAndDisk;
};

public struct HillaireFramePushConstants
{
    public float4 InvViewProjection[4];
    public float4 CameraPositionMeters;
    public float4 SunDirection;
};

public struct HillaireLightingData
{
    public float4 SkyShCoeffs[9];
    public float4 SunRadianceAp1;
};

internal struct MediumSample
{
    float3 RayleighScattering;
    float3 MieScattering;
    float3 Scattering;
    float3 Extinction;
};

// -------------------------------------------------------------------------------------------------
// Bindings
// -------------------------------------------------------------------------------------------------

public ConstantBuffer<HillaireAtmosphereParameters> HillaireParams;

[format("rgba16f")]
[ls_extent_2d("256", "64")]
public WTexture2D<float4> TransmittanceLutOut;

[ls_extent_2d("256", "64")]
public Texture2D<float4> HillaireTransmittanceLut;

[format("rgba16f")]
[ls_extent_2d("32", "32")]
public WTexture2D<float4> MultiScatterLutOut;

[ls_extent_2d("32", "32")]
public Texture2D<float4> HillaireMultiScatterLut;

[format("rgba16f")]
[ls_extent_2d("200", "100")]
public WTexture2D<float4> SkyViewLutOut;

[ls_extent_2d("200", "100")]
public Texture2D<float4> HillaireSkyViewLut;

[format("rgba16f")]
[ls_extent_3d("32", "32", "32")]
public WTexture3D<float4> AerialPerspectiveLutOut;

[ls_element_count("1")]
public RWStructuredBuffer<HillaireLightingData> AtmosphereLightingOut;

public SamplerState HillaireLinearClampSampler;

// -------------------------------------------------------------------------------------------------
// Shared Geometry, Phase, Medium, and LUT Helpers
// -------------------------------------------------------------------------------------------------

internal float FromUnitToSubUv(float u, float resolution)
{
    return (u + 0.5f / resolution) * (resolution / (resolution + 1.0f));
}

internal float FromSubUvToUnit(float u, float resolution)
{
    return (u - 0.5f / resolution) * (resolution / (resolution - 1.0f));
}

// Distance to the nearest positive intersection with a sphere centered at the origin, or -1 if none.
internal float RaySphereIntersectNearest(float3 origin, float3 dir, float radius)
{
    const float b = dot(origin, dir);
    const float c = dot(origin, origin) - radius * radius;
    const float disc = b * b - c;

    if (disc < 0.0f)
    {
        return -1.0f;
    }

    const float sqrtDisc = sqrt(disc);
    const float t0 = -b - sqrtDisc;
    const float t1 = -b + sqrtDisc;

    if (t0 >= 0.0f)
    {
        return t0;
    }

    return t1 >= 0.0f ? t1 : -1.0f;
}

internal float RayleighPhase(float cosTheta)
{
    return (3.0f / (16.0f * k_AtmoPi)) * (1.0f + cosTheta * cosTheta);
}

internal float CornetteShanksMiePhase(float cosTheta, float g)
{
    const float g2 = g * g;
    const float num = 3.0f * (1.0f - g2) * (1.0f + cosTheta * cosTheta);
    const float denom = 8.0f * k_AtmoPi * (2.0f + g2) * pow(max(1.0e-4f, 1.0f + g2 - 2.0f * g * cosTheta), 1.5f);
    return num / denom;
}

internal MediumSample SampleMedium(float altitudeKm, HillaireAtmosphereParameters params)
{
    const float h = max(0.0f, altitudeKm);
    const float rayleighDensity = exp(-h / max(1.0e-3f, params.RayleighScatteringScaleHeight.w));
    const float mieDensity = exp(-h / max(1.0e-3f, params.MieParameters.z));
    const float ozoneDensity = max(0.0f, 1.0f - abs(h - params.OzoneAbsorptionCenter.w) / max(1.0e-3f, params.GroundAlbedoOzoneHalfWidth.w));

    MediumSample result;
    result.RayleighScattering = params.RayleighScatteringScaleHeight.xyz * rayleighDensity;
    result.MieScattering = float3(params.MieParameters.x * mieDensity);
    const float3 mieAbsorption = float3(params.MieParameters.y * mieDensity);
    const float3 ozoneAbsorption = params.OzoneAbsorptionCenter.xyz * ozoneDensity;

    result.Scattering = result.RayleighScattering + result.MieScattering;
    result.Extinction = result.Scattering + mieAbsorption + ozoneAbsorption;
    return result;
}

internal float2 TransmittanceUvFromRMu(float r, float mu, float groundRadius, float topRadius)
{
    const float hMax = sqrt(max(0.0f, topRadius * topRadius - groundRadius * groundRadius));
    const float rho = sqrt(max(0.0f, r * r - groundRadius * groundRadius));
    const float disc = r * r * (mu * mu - 1.0f) + topRadius * topRadius;
    const float d = max(0.0f, -r * mu + sqrt(max(0.0f, disc)));
    const float dMin = topRadius - r;
    const float dMax = rho + hMax;
    const float xMu = (dMax > dMin) ? saturate((d - dMin) / (dMax - dMin)) : 0.0f;
    const float xR = (hMax > 0.0f) ? saturate(rho / hMax) : 0.0f;
    return float2(FromUnitToSubUv(xMu, float(k_TransmittanceWidth)),
                  FromUnitToSubUv(xR, float(k_TransmittanceHeight)));
}

internal void TransmittanceRMuFromUv(float2 uv, float groundRadius, float topRadius, out float r, out float mu)
{
    const float xMu = saturate(FromSubUvToUnit(uv.x, float(k_TransmittanceWidth)));
    const float xR = saturate(FromSubUvToUnit(uv.y, float(k_TransmittanceHeight)));
    const float hMax = sqrt(max(0.0f, topRadius * topRadius - groundRadius * groundRadius));
    const float rho = hMax * xR;
    r = sqrt(rho * rho + groundRadius * groundRadius);
    const float dMin = topRadius - r;
    const float dMax = rho + hMax;
    const float d = dMin + xMu * (dMax - dMin);
    mu = (d <= 0.0f) ? 1.0f : clamp((hMax * hMax - rho * rho - d * d) / (2.0f * r * d), -1.0f, 1.0f);
}

[ForceInline]
public float3 SampleHillaireTransmittance(
    Texture2D<float4> transmittanceLut,
    SamplerState linearClampSampler,
    HillaireAtmosphereParameters params,
    float r,
    float mu)
{
    const float groundRadius = params.PlanetAndRange.x;
    const float topRadius = params.PlanetAndRange.y;
    const float2 uv = TransmittanceUvFromRMu(clamp(r, groundRadius, topRadius), clamp(mu, -1.0f, 1.0f), groundRadius, topRadius);
    return transmittanceLut.SampleLevel(linearClampSampler, uv, 0.0f).rgb;
}

[ForceInline]
internal float3 SampleHillaireMultiScatter(
    Texture2D<float4> multiScatterLut,
    SamplerState linearClampSampler,
    HillaireAtmosphereParameters params,
    float r,
    float sunCosTheta)
{
    const float groundRadius = params.PlanetAndRange.x;
    const float topRadius = params.PlanetAndRange.y;
    const float u = FromUnitToSubUv(saturate(0.5f + 0.5f * sunCosTheta), float(k_MultiScatterSize));
    const float v = FromUnitToSubUv(saturate((r - groundRadius) / max(1.0e-3f, topRadius - groundRadius)), float(k_MultiScatterSize));
    return multiScatterLut.SampleLevel(linearClampSampler, float2(u, v), 0.0f).rgb;
}

// Non-linear quadratic latitude mapping (Hillaire 2020, Section 5.3) concentrating texels near the horizon.
public float2 DirectionToSkyViewUv(float3 dir)
{
    const float3 d = normalize(dir);
    const float phi = atan2(d.z, d.x);
    const float u = phi * (0.5f * k_AtmoInvPi) + 0.5f;
    const float latitude = asin(clamp(d.y, -1.0f, 1.0f));
    const float sgn = latitude >= 0.0f ? 1.0f : -1.0f;
    const float vRaw = 0.5f + 0.5f * sgn * sqrt(abs(latitude) / (0.5f * k_AtmoPi));
    const float v = clamp(vRaw, 0.5f / float(k_SkyViewHeight), 1.0f - 0.5f / float(k_SkyViewHeight));
    return float2(u, v);
}

internal float3 SkyViewUvToDirection(float2 uv)
{
    const float phi = (uv.x - 0.5f) * 2.0f * k_AtmoPi;
    const float centered = 2.0f * uv.y - 1.0f;
    const float sgn = centered >= 0.0f ? 1.0f : -1.0f;
    const float latitude = sgn * centered * centered * (0.5f * k_AtmoPi);
    const float cosLat = cos(latitude);
    return float3(cosLat * cos(phi), sin(latitude), cosLat * sin(phi));
}

[ForceInline]
public float3 SampleHillaireSkyView(
    Texture2D<float4> skyViewLut,
    SamplerState linearClampSampler,
    float3 viewDir)
{
    const float2 uv = DirectionToSkyViewUv(viewDir);
    return skyViewLut.SampleLevel(linearClampSampler, uv, 0.0f).rgb;
}

[ForceInline]
public float3 EvaluateHillaireSunDisk(
    Texture2D<float4> transmittanceLut,
    SamplerState linearClampSampler,
    HillaireAtmosphereParameters params,
    float3 cameraPosMeters,
    float3 viewDir,
    float3 sunDir)
{
    const float groundRadius = params.PlanetAndRange.x;
    const float camR = groundRadius + max(cameraPosMeters.y * 0.001f, 0.001f);
    const float3 camPosKm = float3(0.0f, camR, 0.0f);

    if (RaySphereIntersectNearest(camPosKm, viewDir, groundRadius) >= 0.0f)
    {
        return float3(0.0f);
    }

    const float sunAngularRadius = max(1.0e-4f, params.PlanetAndRange.w);
    const float cosAngle = dot(viewDir, sunDir);
    const float cosThreshold = cos(sunAngularRadius);
    const float diskEdge = smoothstep(cosThreshold - 0.0002f, cosThreshold + 0.0001f, cosAngle);

    if (diskEdge <= 0.0f)
    {
        return float3(0.0f);
    }

    const float3 transmittance = SampleHillaireTransmittance(transmittanceLut, linearClampSampler, params, camR, viewDir.y);
    const float3 diskRec709 = transmittance * params.SolarIlluminanceAndDisk.xyz * params.SolarIlluminanceAndDisk.w * diskEdge;
    return Rec709ToAp1(diskRec709);
}

[ForceInline]
public float4 SampleHillaireAerialPerspective(
    Texture3D<float4> aerialPerspectiveLut,
    SamplerState linearClampSampler,
    HillaireAtmosphereParameters params,
    float2 screenUv,
    float distanceMeters)
{
    const float maxDistanceKm = max(1.0f, params.PlanetAndRange.z);
    // Non-linear t^2 slice distribution: fine resolution near the camera, smooth reach to maxDistanceKm
    const float sliceCoord = sqrt(saturate((distanceMeters * 0.001f) / maxDistanceKm));
    const float w = clamp(sliceCoord, 0.5f / float(k_AerialPerspectiveSize), 1.0f - 0.5f / float(k_AerialPerspectiveSize));
    float4 ap = aerialPerspectiveLut.SampleLevel(linearClampSampler, float3(screenUv, w), 0.0f);

    // Fade in smoothly from zero at distance 0 to the first slice boundary
    const float firstSliceMeters = (maxDistanceKm * 1000.0f) / float(k_AerialPerspectiveSize * k_AerialPerspectiveSize);
    const float nearFade = saturate(distanceMeters / max(1.0f, firstSliceMeters));
    ap.rgb *= nearFade;
    ap.a = lerp(1.0f, ap.a, nearFade);
    return ap;
}

internal float3 ClipToWorldHillaire(float4 clip, float4 invViewProj[4])
{
    const float4 world = float4(
        dot(invViewProj[0], clip),
        dot(invViewProj[1], clip),
        dot(invViewProj[2], clip),
        dot(invViewProj[3], clip));
    return world.xyz / max(1.0e-6f, abs(world.w)) * (world.w >= 0.0f ? 1.0f : -1.0f);
}

// -------------------------------------------------------------------------------------------------
// 1. HillaireTransmittanceCS (256 x 64, 40 steps)
// -------------------------------------------------------------------------------------------------

[shader("compute")]
[numthreads(8, 8, 1)]
void HillaireTransmittanceCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= k_TransmittanceWidth || id.y >= k_TransmittanceHeight)
    {
        return;
    }

    const HillaireAtmosphereParameters params = HillaireParams;
    const float groundRadius = params.PlanetAndRange.x;
    const float topRadius = params.PlanetAndRange.y;

    const float2 uv = (float2(id.xy) + 0.5f) / float2(float(k_TransmittanceWidth), float(k_TransmittanceHeight));
    float r;
    float mu;
    TransmittanceRMuFromUv(uv, groundRadius, topRadius, r, mu);

    const float sinTheta = sqrt(max(0.0f, 1.0f - mu * mu));
    const float3 origin = float3(0.0f, r, 0.0f);
    const float3 dir = float3(0.0f, mu, sinTheta);
    const float tMax = RaySphereIntersectNearest(origin, dir, topRadius);

    if (tMax <= 0.0f)
    {
        TransmittanceLutOut.Store(id.xy, float4(1.0f, 1.0f, 1.0f, 1.0f));
        return;
    }

    const uint k_Steps = 40u;
    const float dt = tMax / float(k_Steps);
    float3 opticalDepth = float3(0.0f);

    for (uint i = 0u; i < k_Steps; ++i)
    {
        const float t = (float(i) + 0.5f) * dt;
        const float3 p = origin + dir * t;
        const float altitudeKm = length(p) - groundRadius;
        const MediumSample medium = SampleMedium(altitudeKm, params);
        opticalDepth += medium.Extinction * dt;
    }

    const float3 transmittance = exp(-opticalDepth);
    TransmittanceLutOut.Store(id.xy, float4(transmittance, 1.0f));
}

// -------------------------------------------------------------------------------------------------
// 2. HillaireMultiScatterCS (32 x 32, 64 uniform sphere directions x 20 steps)
// -------------------------------------------------------------------------------------------------

groupshared float3 s_MultiScatterL2[64];
groupshared float3 s_MultiScatterFms[64];

[shader("compute")]
[numthreads(1, 1, 64)]
void HillaireMultiScatterCS(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    if (groupId.x >= k_MultiScatterSize || groupId.y >= k_MultiScatterSize)
    {
        return;
    }

    const HillaireAtmosphereParameters params = HillaireParams;
    const float groundRadius = params.PlanetAndRange.x;
    const float topRadius = params.PlanetAndRange.y;

    const float2 uv = (float2(groupId.xy) + 0.5f) / float(k_MultiScatterSize);
    const float xSun = saturate(FromSubUvToUnit(uv.x, float(k_MultiScatterSize)));
    const float xAlt = saturate(FromSubUvToUnit(uv.y, float(k_MultiScatterSize)));

    const float sunCosTheta = clamp(2.0f * xSun - 1.0f, -1.0f, 1.0f);
    const float sunSinTheta = sqrt(max(0.0f, 1.0f - sunCosTheta * sunCosTheta));
    const float3 sunDir = float3(0.0f, sunCosTheta, sunSinTheta);

    const float altitudeKm = clamp(xAlt * (topRadius - groundRadius), 0.01f, topRadius - groundRadius - 0.01f);
    const float3 origin = float3(0.0f, groundRadius + altitudeKm, 0.0f);

    // Fibonacci sphere: 64 uniform directions over Omega_4pi
    const uint dirIdx = groupThreadId.z;
    const float goldenAngle = 2.39996322972865332f;
    const float y = 1.0f - (2.0f * (float(dirIdx) + 0.5f)) / 64.0f;
    const float rad = sqrt(max(0.0f, 1.0f - y * y));
    const float phi = goldenAngle * float(dirIdx);
    const float3 rayDir = float3(rad * cos(phi), y, rad * sin(phi));

    const float tAtmo = RaySphereIntersectNearest(origin, rayDir, topRadius);
    const float tGround = RaySphereIntersectNearest(origin, rayDir, groundRadius);
    const bool hitGround = (tGround >= 0.0f);
    const float tMax = hitGround ? tGround : tAtmo;

    float3 throughput = float3(1.0f);
    float3 lum2nd = float3(0.0f);
    float3 fms = float3(0.0f);

    if (tMax > 0.0f)
    {
        const uint k_Steps = 20u;
        const float dt = tMax / float(k_Steps);

        for (uint i = 0u; i < k_Steps; ++i)
        {
            const float t = (float(i) + 0.3f) * dt;
            const float3 p = origin + rayDir * t;
            const float pR = length(p);
            const float3 up = p / max(1.0e-5f, pR);
            const MediumSample medium = SampleMedium(pR - groundRadius, params);

            const float3 sampleTransmittance = exp(-medium.Extinction * dt);
            const float3 sInt = (medium.Scattering - medium.Scattering * sampleTransmittance)
                / max(medium.Extinction, float3(1.0e-7f));

            fms += throughput * sInt;

            const float sunShadow = (RaySphereIntersectNearest(p, sunDir, groundRadius) >= 0.0f) ? 0.0f : 1.0f;
            const float muSun = dot(up, sunDir);
            const float3 sunTransmittance = SampleHillaireTransmittance(
                HillaireTransmittanceLut,
                HillaireLinearClampSampler,
                params,
                pR,
                muSun);

            lum2nd += throughput * sInt * (sunShadow * sunTransmittance * k_AtmoIsotropicPhase);
            throughput *= sampleTransmittance;
        }

        if (hitGround)
        {
            const float3 hitPos = origin + rayDir * tGround;
            const float3 groundNormal = normalize(hitPos);
            const float nDotL = saturate(dot(groundNormal, sunDir));
            const float3 groundSunTrans = SampleHillaireTransmittance(
                HillaireTransmittanceLut,
                HillaireLinearClampSampler,
                params,
                groundRadius,
                dot(groundNormal, sunDir));
            lum2nd += throughput * (params.GroundAlbedoOzoneHalfWidth.xyz * k_AtmoInvPi) * nDotL * groundSunTrans;
        }
    }

    // Integral over Omega_4pi with isotropic phase p_u = 1/(4*pi) and dOmega = 4*pi/64 -> weight 1/64
    s_MultiScatterL2[dirIdx] = lum2nd * (1.0f / 64.0f);
    s_MultiScatterFms[dirIdx] = fms * (1.0f / 64.0f);
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 32u; stride > 0u; stride >>= 1u)
    {
        if (dirIdx < stride)
        {
            s_MultiScatterL2[dirIdx] += s_MultiScatterL2[dirIdx + stride];
            s_MultiScatterFms[dirIdx] += s_MultiScatterFms[dirIdx + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (dirIdx == 0u)
    {
        const float3 l2Total = s_MultiScatterL2[0];
        const float3 fmsTotal = min(s_MultiScatterFms[0], float3(0.99f));
        const float3 psiMs = l2Total / max(float3(1.0f) - fmsTotal, float3(1.0e-4f));
        MultiScatterLutOut.Store(groupId.xy, float4(max(float3(0.0f), psiMs), 1.0f));
    }
}

// -------------------------------------------------------------------------------------------------
// 3. HillaireSkyViewCS (200 x 100, 30 non-linear steps)
// -------------------------------------------------------------------------------------------------

[shader("compute")]
[numthreads(8, 8, 1)]
void HillaireSkyViewCS(uint3 id : SV_DispatchThreadID, uniform HillaireFramePushConstants Push)
{
    if (id.x >= k_SkyViewWidth || id.y >= k_SkyViewHeight)
    {
        return;
    }

    const HillaireAtmosphereParameters params = HillaireParams;
    const float groundRadius = params.PlanetAndRange.x;
    const float topRadius = params.PlanetAndRange.y;

    const float2 uv = (float2(id.xy) + 0.5f) / float2(float(k_SkyViewWidth), float(k_SkyViewHeight));
    const float3 viewDir = SkyViewUvToDirection(uv);
    const float3 sunDir = normalize(Push.SunDirection.xyz);

    const float camAltitudeKm = max(Push.CameraPositionMeters.y * 0.001f, 0.001f);
    const float3 origin = float3(0.0f, groundRadius + camAltitudeKm, 0.0f);

    const float tAtmo = RaySphereIntersectNearest(origin, viewDir, topRadius);
    const float tGround = RaySphereIntersectNearest(origin, viewDir, groundRadius);
    const float tMax = (tGround >= 0.0f) ? tGround : tAtmo;

    if (tMax <= 0.0f)
    {
        SkyViewLutOut.Store(id.xy, float4(0.0f, 0.0f, 0.0f, 1.0f));
        return;
    }

    const float cosTheta = dot(viewDir, sunDir);
    const float phaseR = RayleighPhase(cosTheta);
    const float phaseM = CornetteShanksMiePhase(cosTheta, params.MieParameters.w);

    const uint k_Steps = 30u;
    float3 throughput = float3(1.0f);
    float3 inscatter = float3(0.0f);
    float tPrev = 0.0f;

    for (uint i = 0u; i < k_Steps; ++i)
    {
        // Quadratic step spacing concentrates samples near the camera and horizon
        const float u1 = float(i + 1u) / float(k_Steps);
        const float tNext = tMax * (u1 * u1);
        const float dt = tNext - tPrev;
        const float tMid = tPrev + 0.5f * dt;
        tPrev = tNext;

        const float3 p = origin + viewDir * tMid;
        const float pR = length(p);
        const float3 up = p / max(1.0e-5f, pR);
        const MediumSample medium = SampleMedium(pR - groundRadius, params);

        const float muSun = dot(up, sunDir);
        const float sunShadow = (RaySphereIntersectNearest(p, sunDir, groundRadius) >= 0.0f) ? 0.0f : 1.0f;
        const float3 sunTrans = SampleHillaireTransmittance(
            HillaireTransmittanceLut,
            HillaireLinearClampSampler,
            params,
            pR,
            muSun);
        const float3 psiMs = SampleHillaireMultiScatter(
            HillaireMultiScatterLut,
            HillaireLinearClampSampler,
            params,
            pR,
            muSun);

        const float3 singleScatter = (medium.RayleighScattering * phaseR + medium.MieScattering * phaseM) * (sunShadow * sunTrans);
        const float3 multiScatter = medium.Scattering * psiMs;
        const float3 totalScatter = singleScatter + multiScatter;

        const float3 sampleTrans = exp(-medium.Extinction * dt);
        const float3 sInt = (totalScatter - totalScatter * sampleTrans) / max(medium.Extinction, float3(1.0e-7f));
        inscatter += throughput * sInt;
        throughput *= sampleTrans;
    }

    const float3 luminanceAp1 = Rec709ToAp1(max(float3(0.0f), inscatter * params.SolarIlluminanceAndDisk.xyz));
    SkyViewLutOut.Store(id.xy, float4(luminanceAp1, 1.0f));
}

// -------------------------------------------------------------------------------------------------
// 4. HillaireAerialPerspectiveCS (32 x 32 x 32 camera frustum volume)
// -------------------------------------------------------------------------------------------------

[shader("compute")]
[numthreads(8, 8, 1)]
void HillaireAerialPerspectiveCS(uint3 id : SV_DispatchThreadID, uniform HillaireFramePushConstants Push)
{
    if (id.x >= k_AerialPerspectiveSize || id.y >= k_AerialPerspectiveSize)
    {
        return;
    }

    const HillaireAtmosphereParameters params = HillaireParams;
    const float groundRadius = params.PlanetAndRange.x;
    const float topRadius = params.PlanetAndRange.y;
    const float maxDistanceKm = max(1.0f, params.PlanetAndRange.z);

    const float2 uv = (float2(id.xy) + 0.5f) / float(k_AerialPerspectiveSize);
    // Y-up NDC matching Loom's negative-height Vulkan viewport
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    const float3 worldFar = ClipToWorldHillaire(float4(ndc.x, ndc.y, 0.0f, 1.0f), Push.InvViewProjection);
    const float3 viewDir = normalize(worldFar - Push.CameraPositionMeters.xyz);
    const float3 sunDir = normalize(Push.SunDirection.xyz);

    const float camAltitudeKm = max(Push.CameraPositionMeters.y * 0.001f, 0.001f);
    const float3 origin = float3(0.0f, groundRadius + camAltitudeKm, 0.0f);

    const float cosTheta = dot(viewDir, sunDir);
    const float phaseR = RayleighPhase(cosTheta);
    const float phaseM = CornetteShanksMiePhase(cosTheta, params.MieParameters.w);

    const uint k_SubSteps = 2u;

    float3 throughput = float3(1.0f);
    float3 inscatter = float3(0.0f);
    float t = 0.0f;

    for (uint slice = 0u; slice < k_AerialPerspectiveSize; ++slice)
    {
        // Non-linear t^2 slice boundaries match SampleHillaireAerialPerspective's sqrt(d / maxDist) lookup
        const float uEnd = float(slice + 1u) / float(k_AerialPerspectiveSize);
        const float tEnd = maxDistanceKm * uEnd * uEnd;
        const float dt = (tEnd - t) / float(k_SubSteps);

        for (uint sub = 0u; sub < k_SubSteps; ++sub)
        {
            const float tMid = t + 0.5f * dt;
            t += dt;

            const float3 p = origin + viewDir * tMid;
            const float pR = length(p);

            if (pR > topRadius)
            {
                continue;
            }

            const float3 up = p / max(1.0e-5f, pR);
            const MediumSample medium = SampleMedium(max(0.0f, pR - groundRadius), params);

            const float muSun = dot(up, sunDir);
            const float sunShadow = (RaySphereIntersectNearest(p, sunDir, groundRadius) >= 0.0f) ? 0.0f : 1.0f;
            const float3 sunTrans = SampleHillaireTransmittance(
                HillaireTransmittanceLut,
                HillaireLinearClampSampler,
                params,
                pR,
                muSun);
            const float3 psiMs = SampleHillaireMultiScatter(
                HillaireMultiScatterLut,
                HillaireLinearClampSampler,
                params,
                pR,
                muSun);

            const float3 singleScatter = (medium.RayleighScattering * phaseR + medium.MieScattering * phaseM) * (sunShadow * sunTrans);
            const float3 multiScatter = medium.Scattering * psiMs;
            const float3 totalScatter = singleScatter + multiScatter;

            const float3 sampleTrans = exp(-medium.Extinction * dt);
            const float3 sInt = (totalScatter - totalScatter * sampleTrans) / max(medium.Extinction, float3(1.0e-7f));
            inscatter += throughput * sInt;
            throughput *= sampleTrans;
        }

        const float3 inscatterAp1 = Rec709ToAp1(max(float3(0.0f), inscatter * params.SolarIlluminanceAndDisk.xyz));
        const float meanTrans = dot(throughput, float3(1.0f / 3.0f));
        AerialPerspectiveLutOut.Store(uint3(id.xy, slice), float4(inscatterAp1, saturate(meanTrans)));
    }
}

// -------------------------------------------------------------------------------------------------
// 5. HillaireSkyIrradianceCS (1 workgroup: 64 upper-hemisphere samples -> L2 SH + SunRadianceAp1)
// -------------------------------------------------------------------------------------------------

groupshared float3 s_ShAccum[64][9];

[shader("compute")]
[numthreads(8, 8, 1)]
void HillaireSkyIrradianceCS(uint3 groupThreadId : SV_GroupThreadID, uniform HillaireFramePushConstants Push)
{
    const uint idx = groupThreadId.y * 8u + groupThreadId.x;

    // 64 uniform upper-hemisphere directions (solid angle dOmega = 2 * pi / 64)
    const float goldenAngle = 2.39996322972865332f;
    const float y = (float(idx) + 0.5f) / 64.0f;
    const float rad = sqrt(max(0.0f, 1.0f - y * y));
    const float phi = goldenAngle * float(idx);
    const float3 dir = float3(rad * cos(phi), y, rad * sin(phi));

    const float3 radianceAp1 = SampleHillaireSkyView(HillaireSkyViewLut, HillaireLinearClampSampler, dir);
    const float dOmega = (2.0f * k_AtmoPi) / 64.0f;
    const float3 weighted = radianceAp1 * dOmega;

    // Real L2 SH basis matching ddEon::EvaluateShIrradiance (1, y, z, x, xy, yz, 3z^2-1, xz, x^2-y^2)
    s_ShAccum[idx][0] = weighted * 0.28209479f;
    s_ShAccum[idx][1] = weighted * (0.48860251f * dir.y);
    s_ShAccum[idx][2] = weighted * (0.48860251f * dir.z);
    s_ShAccum[idx][3] = weighted * (0.48860251f * dir.x);
    s_ShAccum[idx][4] = weighted * (1.09254843f * dir.x * dir.y);
    s_ShAccum[idx][5] = weighted * (1.09254843f * dir.y * dir.z);
    s_ShAccum[idx][6] = weighted * (0.31539157f * (3.0f * dir.z * dir.z - 1.0f));
    s_ShAccum[idx][7] = weighted * (1.09254843f * dir.x * dir.z);
    s_ShAccum[idx][8] = weighted * (0.54627422f * (dir.x * dir.x - dir.y * dir.y));
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 32u; stride > 0u; stride >>= 1u)
    {
        if (idx < stride)
        {
            [unroll]
            for (uint c = 0u; c < 9u; ++c)
            {
                s_ShAccum[idx][c] += s_ShAccum[idx + stride][c];
            }
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (idx == 0u)
    {
        const HillaireAtmosphereParameters params = HillaireParams;
        const float groundRadius = params.PlanetAndRange.x;
        const float camR = groundRadius + max(Push.CameraPositionMeters.y * 0.001f, 0.001f);
        const float3 sunDir = normalize(Push.SunDirection.xyz);
        const float sunVisible = smoothstep(-0.02f, 0.01f, sunDir.y);
        const float3 sunTrans = SampleHillaireTransmittance(
            HillaireTransmittanceLut,
            HillaireLinearClampSampler,
            params,
            camR,
            sunDir.y);
        const float3 sunRadianceAp1 = Rec709ToAp1(max(float3(0.0f), sunTrans * params.SolarIlluminanceAndDisk.xyz * sunVisible));

        HillaireLightingData lighting;

        [unroll]
        for (uint c = 0u; c < 9u; ++c)
        {
            lighting.SkyShCoeffs[c] = float4(s_ShAccum[0][c], 0.0f);
        }

        lighting.SunRadianceAp1 = float4(sunRadianceAp1, 0.0f);
        AtmosphereLightingOut[0] = lighting;
    }
}
