module PlanetStars;
import HillaireAtmosphere;
import SceneGBuffer;

// The T0 star background (PlanetView README, "Sky"): a cube map made from an HDRI (megapack cube), added to the sky
// pixels of the scene color after the SceneDeferred lighting. A stand-in until the procedural space sky.
//
// The cube is fixed in the planet frame, so the stars turn with the view frame as the camera moves. Inside the
// atmosphere the stars get the transmittance from the camera to space; the scattered sky is already in the scene color.

public struct PlanetStarsPushConstants
{
    // the jittered clip space -> the view frame, then turned into planet-frame axes (the origin stays at the view
    // frame origin): the difference of two points is a planet-frame direction
    public float4 ClipToPlanetAxes[4];
    // xyz: the view frame's up (the zenith above the camera) in planet axes; w unused
    public float4 UpPlanet;
    // x: radiance scale, y: camera altitude (m), z: 1 inside the atmosphere, w: the cube mip level of one pixel
    public float4 Settings;
    public uint2 Dimensions;
    public float2 InvDimensions;
};

ConstantBuffer<HillaireAtmosphereParameters> StarsAtmosphereParams;
Texture2D<float> StarsClass;
Texture2D<float4> StarsTransmittanceLut;
SamplerState StarsLinearSampler;
TextureCube<float4> StarCube;
SamplerState StarCubeSampler;

[format("rgba16f")]
RWTexture2D<float4> StarsSceneColor;

internal float3 Unproject(float4 clip, float4 invVp[4])
{
    const float4 viewH = float4(dot(invVp[0], clip), dot(invVp[1], clip), dot(invVp[2], clip), dot(invVp[3], clip));
    return viewH.xyz / viewH.w;
}

// dispatch ((Push.Dimensions.x + 7) / 8, (Push.Dimensions.y + 7) / 8, 1)
[shader("compute")]
[numthreads(8, 8, 1)]
void PlanetStarsCS(uint3 id : SV_DispatchThreadID, uniform PlanetStarsPushConstants Push)
{
    if (any(id.xy >= Push.Dimensions))
    {
        return;
    }

    const int2 coord = int2(id.xy);

    if (DecodeClass(StarsClass.Load(int3(coord, 0))) != k_SceneClassSky)
    {
        return;
    }

    // reverse-Z with an infinite far plane: depth 1 is the near plane and 0.5 is twice as far, and both are finite
    const float2 uv = (float2(coord) + 0.5f) * Push.InvDimensions;
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    const float3 nearPoint = Unproject(float4(ndc, 1.0f, 1.0f), Push.ClipToPlanetAxes);
    const float3 farPoint = Unproject(float4(ndc, 0.5f, 1.0f), Push.ClipToPlanetAxes);
    const float3 planetDir = normalize(farPoint - nearPoint);

    float3 radiance = StarCube.SampleLevel(StarCubeSampler, planetDir, Push.Settings.w).rgb * Push.Settings.x;

    if (Push.Settings.z != 0.0f)
    {
        const float groundRadius = StarsAtmosphereParams.PlanetAndRange.x;
        const float r = groundRadius + max(Push.Settings.y * 0.001f, 0.001f);
        // mu: the cosine between the view direction and the zenith
        radiance *= SampleHillaireTransmittance(StarsTransmittanceLut, StarsLinearSampler, StarsAtmosphereParams, r, dot(planetDir, Push.UpPlanet.xyz));
    }

    StarsSceneColor[coord] = StarsSceneColor[coord] + float4(radiance, 0.0f);
}
