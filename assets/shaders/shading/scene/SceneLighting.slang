implementing SceneDeferred;
__include SceneDeferredBindings;

import HillaireAtmosphere;
import SceneGBuffer;
import ddEon;

internal static const float k_SceneInvPi = 0.31830988618379067154f;

// -------------------------------------------------------------------------------------------------
// 3. SceneSkyCS: the sky tiles (list 0). Only class 0 pixels are written.
// -------------------------------------------------------------------------------------------------

// dispatch indirect, list 0
[shader("compute")]
[numthreads(8, 8, 1)]
void SceneSkyCS(
    uint3 groupId : SV_GroupID,
    uint3 threadId : SV_GroupThreadID,
    uniform SceneLightingPushConstants Push)
{
    int2 coord;

    if (!TilePixel(0u, groupId, threadId, Push.Dimensions, coord))
    {
        return;
    }

    if (DecodeClass(GBufferClass.Load(int3(coord, 0))) != k_SceneClassSky)
    {
        return;
    }

    if (Push.SunDirectionUseAtmosphere.w == 0.0f)
    {
        SceneColorOutput.Store(coord, float4(0.0f, 0.0f, 0.0f, 0.0f));
        return;
    }

    const float2 uv = (float2(coord) + 0.5f) * Push.InvDimensions;
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    const float4 clipFar = float4(ndc.x, ndc.y, 0.0f, 1.0f);
    const float3 worldFar = SceneClipToWorld(clipFar, Push.InvViewProjection);
    const float3 cameraPosition = Push.CameraPositionSkyScale.xyz;
    const float3 viewDir = normalize(worldFar - cameraPosition);
    const float3 toSun = Push.SunDirectionUseAtmosphere.xyz;
    const float3 skyRadiance = SampleHillaireSkyView(SceneSkyViewLut, SceneSkyViewSampler, viewDir);
    const float3 sunDisk = EvaluateHillaireSunDisk(
        SceneTransmittanceLut,
        SceneLinearSampler,
        SceneAtmosphereParams,
        cameraPosition,
        viewDir,
        toSun);

    SceneColorOutput.Store(coord, float4((skyRadiance + sunDisk) * Push.CameraPositionSkyScale.w, 1.0f));
}

// -------------------------------------------------------------------------------------------------
// 4. SceneStandardLightingCS: the standard class (list 1). GGX specular with height-correlated Smith visibility,
// Lambert diffuse, the sun and the sky SH, then the emissive and the aerial perspective.
// RT2: perceptual roughness, metalness, custom 0 = ambient occlusion, custom 1 unused.
// -------------------------------------------------------------------------------------------------

internal float GgxDistribution(float nDotH, float alpha)
{
    const float alpha2 = alpha * alpha;
    const float denominator = nDotH * nDotH * (alpha2 - 1.0f) + 1.0f;
    return alpha2 * k_SceneInvPi / max(1e-7f, denominator * denominator);
}

internal float SmithVisibility(float nDotV, float nDotL, float alpha)
{
    const float alpha2 = alpha * alpha;
    const float lambdaV = nDotL * sqrt(nDotV * nDotV * (1.0f - alpha2) + alpha2);
    const float lambdaL = nDotV * sqrt(nDotL * nDotL * (1.0f - alpha2) + alpha2);
    return 0.5f / max(1e-7f, lambdaV + lambdaL);
}

internal float3 SchlickFresnel(float3 f0, float vDotH)
{
    const float weight = pow(1.0f - saturate(vDotH), 5.0f);
    return f0 + (1.0f - f0) * weight;
}

// dispatch indirect, list 1
[shader("compute")]
[numthreads(8, 8, 1)]
void SceneStandardLightingCS(
    uint3 groupId : SV_GroupID,
    uint3 threadId : SV_GroupThreadID,
    uniform SceneLightingPushConstants Push)
{
    int2 coord;

    if (!TilePixel(1u, groupId, threadId, Push.Dimensions, coord))
    {
        return;
    }

    if (DecodeClass(GBufferClass.Load(int3(coord, 0))) == k_SceneClassSky)
    {
        return;
    }

    const float depth = SceneDepthTexture.Load(int3(coord, 0));
    const float2 uv = (float2(coord) + 0.5f) * Push.InvDimensions;
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    const float3 worldPosition = SceneClipToWorld(float4(ndc, depth, 1.0f), Push.InvViewProjection);
    const float3 toCamera = Push.CameraPositionSkyScale.xyz - worldPosition;
    const float viewDistance = length(toCamera);
    const float skyScale = Push.CameraPositionSkyScale.w;

    const float3 baseColor = DecodeBaseColor(GBufferBaseColor.Load(int3(coord, 0)));
    const float3 normal = DecodeNormal(GBufferNormal.Load(int3(coord, 0)));
    const float4 material = GBufferMaterial.Load(int3(coord, 0));
    const float alpha = max(material.r * material.r, 0.002f);
    const float metalness = material.g;
    const float occlusion = material.b;

    const float3 view = toCamera / max(1e-5f, viewDistance);
    const float3 light = Push.SunDirectionUseAtmosphere.xyz;
    const float3 halfVector = normalize(view + light);
    const float nDotL = saturate(dot(normal, light));
    const float nDotV = max(1e-4f, dot(normal, view));
    const float nDotH = saturate(dot(normal, halfVector));
    const float vDotH = saturate(dot(view, halfVector));

    const float3 diffuseColor = baseColor * (1.0f - metalness);
    const float3 f0 = lerp(float3(0.04f), baseColor, metalness);
    const float3 fresnel = SchlickFresnel(f0, vDotH);
    const float3 specular = fresnel * (GgxDistribution(nDotH, alpha) * SmithVisibility(nDotV, nDotL, alpha));
    const float3 diffuse = (1.0f - fresnel) * diffuseColor * k_SceneInvPi;

    const HillaireLightingData lighting = SceneAtmosphereLighting[0];
    const float3 sunIrradiance = lighting.SunRadianceAp1.rgb;
    float3 color = (diffuse + specular) * sunIrradiance * nDotL;

    const float3 reflected = reflect(-view, normal);
    const float3 skyDiffuse = EvaluateShIrradiance(normal, lighting.SkyShCoeffs) * (k_SceneInvPi * skyScale);
    const float3 skySpecular = EvaluateShIrradiance(reflected, lighting.SkyShCoeffs) * (k_SceneInvPi * skyScale);
    color += (diffuseColor * skyDiffuse + SchlickFresnel(f0, nDotV) * skySpecular) * occlusion;

    color += SceneEmissiveTexture.Load(int3(coord, 0)).rgb;

    if (Push.SunDirectionUseAtmosphere.w != 0.0f)
    {
        const float4 aerial = SampleHillaireAerialPerspective(
            SceneAerialPerspectiveLut,
            SceneLinearSampler,
            SceneAtmosphereParams,
            uv,
            viewDistance);
        color = color * aerial.a + aerial.rgb * skyScale;
    }

    SceneColorOutput.Store(coord, float4(color, 1.0f));
}

// -------------------------------------------------------------------------------------------------
// 5. SceneOpaqueDepthCopyCS: full resolution. The refraction source of a water layer, and the start of a Hi-Z chain.
// -------------------------------------------------------------------------------------------------

// dispatch ((Push.Dimensions.x + 7) / 8, (Push.Dimensions.y + 7) / 8, 1)
[shader("compute")]
[numthreads(8, 8, 1)]
void SceneOpaqueDepthCopyCS(uint3 id : SV_DispatchThreadID, uniform SceneTilePushConstants Push)
{
    if (any(id.xy >= Push.Dimensions))
    {
        return;
    }

    OpaqueDepthOutput.Store(int2(id.xy), SceneDepthTexture.Load(int3(int2(id.xy), 0)));
}
