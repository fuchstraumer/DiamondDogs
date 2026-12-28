// The sea-state mask: the slick field (R) and the cat's-paw gust probability (G) per texel of a world-space tile. The surface
// and the shading turn them into an energy scale for the wind-sea cascades. It breaks the repetition of the fine cascades with large calm and gusty patches.
// The ocean only reads the texture, so a weather or climate simulation can write it in place of this pass.
module SeaStateMask;
import LodestoneAttributes;
import NoiseBases;
import NoiseRules;
import NoiseFractal;
import NoiseFractal4;
import NoiseRules4;

// the texel count of one side of the mask. The host pins it (OceanSeaStateMaskGraph), and it must match the image's extent
[ls_axis_values("256, 512, 1024")][ls_axis_kind("tuning")]
extern static const uint SEA_STATE_MASK_SIZE = 256u;

internal static const float k_NoiseTwoPi = 6.283185307179586f;
internal static const float k_InvNoiseTwoPi = 1.0f / k_NoiseTwoPi;

public struct SeaStateMaskPushConstants
{
    // the tile's side in meters
    public float WorldSizeMeters;
    // the first octave's frequency in cycles per meter, and the octave ratios
    public float Frequency;
    public float Lacunarity;
    //
    public float Gain;
    public int OctaveCount;
    public uint Seed;
    // 1: billow (rounded calm cells between wind lanes), 0: fBm (softer, cloudier)
    public int UseBillow;
    //
    // wind direction in radians (x = cos, z = sin) and along-wind stretch factor (>= 1)
    public float WindDirectionRadians;
    public float Anisotropy;
    // scales how far the domain warp bends the slicks across the wind: more is shorter and more meandering windrows
    public float WarpScale;

    public float WindForce;
};

[format("rg16f")]
public WTexture2D<float2> SeaStateMaskOut;

float2 WindStretchedPosition(float2 position_meters, SeaStateMaskPushConstants push)
{
    float sine;
    float cosine;
    sincos(push.WindDirectionRadians, sine, cosine);
    const float along = position_meters.x * cosine + position_meters.y * sine;
    const float across = -position_meters.x * sine + position_meters.y * cosine;
    const float invAniso = 1.0f / max(push.Anisotropy, 1.0f);
    return float2(along * invAniso, across);
}


float4 TorusPoint4(float2 uv, float radiusU, float radiusV)
{
    float sinU, cosU;
    float sinV, cosV;
    sincos(k_NoiseTwoPi * uv.x, sinU, cosU);
    sincos(k_NoiseTwoPi * uv.y, sinV, cosV);
    return float4(radiusU * cosU, radiusU * sinU, radiusV * cosV, radiusV * sinV);
}

internal static const float4x4 k_OctaveRotation4 =
{
    float4(-0.44f, -0.72f, -0.48f, -0.24f),
    float4( 0.72f, -0.44f, -0.24f,  0.48f),
    float4( 0.48f,  0.24f, -0.44f, -0.72f),
    float4( 0.24f, -0.48f,  0.72f, -0.44f)
};

float2 EvaluateSeaStateCoverage(float2 uv, SeaStateMaskPushConstants push)
{
    const float worldSize = max(push.WorldSizeMeters, 1e-3f);
    const float invAniso = 1.0f / max(push.Anisotropy, 1.0f);
    const float radiusWorld = worldSize * k_InvNoiseTwoPi;
    
    // get isotropic world-space torus for domain warp, macro gusts, and slick patterns.
    // using this torus means fewer noise samples, but still seamless behavior!
    const float4 isoPos = TorusPoint4(uv, radiusWorld, radiusWorld);

    Fractal4<Simplex4, Fbm4> warpField;
    warpField.rule.gain = 0.5f;
    warpField.frequency = push.Frequency * 0.45f;
    warpField.lacunarity = 2.0f;
    warpField.octaveCount = 2;
    warpField.rotateOctaves = 1;

    warpField.seed = push.Seed ^ 0x9E3779B9u;
    const float warpX = warpField.eval(isoPos);
    warpField.seed = push.Seed ^ 0x85EBCA6Bu;
    const float warpY = warpField.eval(isoPos);

    // damp along-wind warp so windrows stay long and parallel-ish while still meandering cross-wind
    const float warpAmplitudeMeters = push.WarpScale * 0.55f / max(push.Frequency, 1e-6f);
    const float2 warpedUV = uv + (float2(warpX * 0.30f, warpY) * (warpAmplitudeMeters / worldSize));

    // local cat's-paws wind gusts: rounder patches of elevated short-wave energy that break up surfactant slicks
    Fractal4<Simplex4, Fbm4> macroField;
    macroField.rule.gain = 0.5f;
    macroField.frequency = push.Frequency * 0.40f;
    macroField.lacunarity = 2.0f;
    macroField.octaveCount = 3;
    macroField.seed = push.Seed ^ 0x27D4EB2Fu;
    macroField.rotateOctaves = 1;
    const float macro01 = saturate(0.5f * macroField.eval(isoPos) + 0.5f);
    const float catspawMask = smoothstep(0.50f, 0.68f, macro01);

    // low-frequency clustering mask: gently tapers slicks in and out instead of erasing most of the tile
    const float4 clusterPos = TorusPoint4(warpedUV, radiusWorld * sqrt(invAniso), radiusWorld);
    Fractal4<Simplex4, Fbm4> clusteringField;
    clusteringField.rule.gain = 0.5f;
    clusteringField.frequency = push.Frequency * 0.35f;
    clusteringField.lacunarity = 2.0f;
    clusteringField.octaveCount = 2;
    clusteringField.seed = push.Seed ^ 0xC2B2AE25u;
    clusteringField.rotateOctaves = 1;
    const float clusterSample = (clusteringField.eval(clusterPos) * 0.50f) + 0.50f;
    const float clusterMask = smoothstep(0.25f, 0.65f, clusterSample);

    // anisotropic torus position for the wind-aligned "langmuir slicks". 
    // idk why i quoted that langmuir is real but we're really taking some artistic liberties with the physics here
    const float4 anisoPos = TorusPoint4(warpedUV, radiusWorld * invAniso, radiusWorld);

    Fractal4<Simplex4, Swiss4> swiss;
    swiss.rule.gain = push.Gain;
    swiss.rule.warpStrength = 0.18f;
    swiss.rule.compoundingWarp = 0;
    swiss.rule.warpFalloff = 1;
    swiss.rule.smoothClamp = 1;
    swiss.frequency = push.Frequency * 1.15f;
    swiss.lacunarity = push.Lacunarity;
    swiss.octaveCount = push.OctaveCount;
    swiss.seed = push.Seed ^ 0xC2B2AE35u;
    swiss.rotateOctaves = 1;
    // normalize the swiss fractal output to [0, 1] range
    const float swiss01 = saturate((0.50f * swiss.eval(anisoPos)) + 0.50f);
    // the slick field, before any threshold: the pinched ridge crests of the swiss noise, lowered where the clustering
    // mask thins the slicks out. A field below 0.64 holds no slick. The render shader thresholds it per pixel
    // (SlickCoverageFromField in OceanRenderCommon.slang), so the edge stays crisp up close and filters well in mips
    const float slickField = saturate(swiss01 - 0.40f * (1.0f - clusterMask));

    // R: slick field, G: cat's-paw gust probability, both in 0..1. The render shader turns them into coverage, and
    // then into energy (SeaStateEvaluate in OceanRenderCommon.slang). It also removes slicks under cat's-paws
    return float2(slickField, catspawMask);
}

// dispatch (Resolution, Resolution, 1) threads
[shader("compute")]
[numthreads(8, 8, 1)]
void SeaStateMaskCS(uint3 id : SV_DispatchThreadID, uniform SeaStateMaskPushConstants Push)
{
    if (any(id.xy >= SEA_STATE_MASK_SIZE.xx))
    {
        return;
    }

    const float2 uv = (float2(id.xy) + 0.5f) / float(SEA_STATE_MASK_SIZE);
    SeaStateMaskOut.Store(id.xy, EvaluateSeaStateCoverage(uv, Push));
}
