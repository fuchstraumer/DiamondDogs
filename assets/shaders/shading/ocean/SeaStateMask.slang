// The sea-state mask: one wind-sea energy scale per texel of a world-space tile, which the surface and the shading
// apply to the wind-sea cascades. It breaks the repetition of the fine cascades with large calm and gusty patches.
// The ocean only reads the texture, so a weather or climate simulation can write it in place of this pass.
module SeaStateMask;
import LodestoneAttributes;
import NoiseBases;
import NoiseFractal;
import NoiseRules;

public struct SeaStateMaskPushConstants
{
    // the tile's side in meters, and the texel count of that side
    public float WorldSizeMeters;
    public uint Resolution;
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
    // the energy scale at noise -1 and +1
    public float MinEnergy;
    public float MaxEnergy;
    // wind direction in radians (x = cos, z = sin) and along-wind stretch factor (>= 1)
    public float WindDirectionRadians;
    public float Anisotropy;
};

[format("r16f")]
public RWTexture2D<float> SeaStateMaskOut;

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

float EvaluateNoise(float2 position_meters, SeaStateMaskPushConstants push)
{
    const float2 stretched = WindStretchedPosition(position_meters, push);

    // Low-frequency domain warp bends straight wind streaks into sinuous lanes and curving slicks
    Fractal<Simplex3, Fbm> warpField;
    warpField.rule.gain = 0.5f;
    warpField.frequency = push.Frequency * 0.45f;
    warpField.lacunarity = 2.0f;
    warpField.octaveCount = 2;
    warpField.rotateOctaves = 1;

    warpField.seed = push.Seed ^ 0x9E3779B9u;
    const float wx = warpField.eval(float3(stretched.x, 0.0f, stretched.y));
    warpField.seed = push.Seed ^ 0x85EBCA6Bu;
    const float wz = warpField.eval(float3(stretched.x + 137.0f, 0.0f, stretched.y - 89.0f));

    const float warpAmplitude = 0.55f / max(push.Frequency, 1e-6f);
    const float3 warpedPos = float3(stretched.x + wx * warpAmplitude, 0.0f, stretched.y + wz * warpAmplitude);

    Fractal<Simplex3, Fbm> fbm;
    fbm.rule.gain = push.Gain;
    fbm.frequency = push.Frequency;
    fbm.lacunarity = push.Lacunarity;
    fbm.octaveCount = push.OctaveCount;
    fbm.seed = push.Seed;
    fbm.rotateOctaves = 1;
    const float baseFbm = fbm.eval(warpedPos);

    // Medium-scale (~2.2x frequency) elongated slick bands so ship-bridge / low-oblique views see distinct calm
    // pools nearby, not only kilometer-scale wind lanes near the horizon
    Fractal<Simplex3, Fbm> midSlick;
    midSlick.rule.gain = 0.45f;
    midSlick.frequency = push.Frequency * 2.2f;
    midSlick.lacunarity = 2.0f;
    midSlick.octaveCount = 2;
    midSlick.seed = push.Seed ^ 0x27D4EB2Du;
    midSlick.rotateOctaves = 1;
    const float layeredFbm = lerp(baseFbm, midSlick.eval(warpedPos), 0.30f);

    if (push.UseBillow != 0)
    {
        // Swiss turbulence adds filamented wind-shear ridges without the polka-dot cells of isotropic billow
        Fractal<Simplex3, Swiss> swiss;
        swiss.rule.gain = push.Gain;
        swiss.rule.warpStrength = 0.15f;
        swiss.rule.compoundingWarp = 0;
        swiss.rule.warpFalloff = 1;
        swiss.rule.smoothClamp = 1;
        swiss.frequency = push.Frequency * 1.15f;
        swiss.lacunarity = push.Lacunarity;
        swiss.octaveCount = push.OctaveCount;
        swiss.seed = push.Seed ^ 0xC2B2AE35u;
        swiss.rotateOctaves = 1;
        return lerp(layeredFbm, swiss.eval(warpedPos), 0.35f);
    }

    return layeredFbm;
}

// billow is 2|n| - 1, so its mean is below 0. Every texel averages the same fixed samples, far from the tile and
// further apart than a feature, so the estimate's error is one constant offset for the whole mask, not a pattern
static const int k_MeanSampleSide = 6;

float EstimateNoiseMean(SeaStateMaskPushConstants push)
{
    const float spacing = 3.7f / max(push.Frequency, 1e-6f);
    const float2 origin = float2(-11.3f, 17.9f) * push.WorldSizeMeters;
    float sum = 0.0f;

    for (int y = 0; y < k_MeanSampleSide; ++y)
    {
        for (int x = 0; x < k_MeanSampleSide; ++x)
        {
            sum += EvaluateNoise(origin + float2(float(x), float(y)) * spacing, push);
        }
    }

    return sum / float(k_MeanSampleSide * k_MeanSampleSide);
}

// dispatch (Resolution, Resolution, 1) threads
[shader("compute")]
[numthreads(8, 8, 1)]
void SeaStateMaskCS(uint3 id : SV_DispatchThreadID, uniform SeaStateMaskPushConstants Push)
{
    if (any(id.xy >= Push.Resolution.xx))
    {
        return;
    }

    const float worldSize = Push.WorldSizeMeters;
    const float2 uv = (float2(id.xy) + 0.5f) / float(Push.Resolution);
    const float2 position = uv * worldSize;

    // the noise does not tile, so four copies shifted by one tile are blended bilinearly: the blend at u = 1 equals
    // the blend at u = 0. The copies are uncorrelated, so the blend's variance is sum(w^2) of the noise's, as low as
    // 1/4 at the tile centre. The mean stays, and the deviation from it is divided by sqrt(sum(w^2))
    const float4 weights = float4((1.0f - uv.x) * (1.0f - uv.y),
                                  uv.x * (1.0f - uv.y),
                                  (1.0f - uv.x) * uv.y,
                                  uv.x * uv.y);
    const float n00 = EvaluateNoise(position, Push);
    const float n10 = EvaluateNoise(position - float2(worldSize, 0.0f), Push);
    const float n01 = EvaluateNoise(position - float2(0.0f, worldSize), Push);
    const float n11 = EvaluateNoise(position - float2(worldSize, worldSize), Push);
    const float blended = dot(weights, float4(n00, n10, n01, n11));
    const float mean = EstimateNoiseMean(Push);
    const float noise = clamp(mean + (blended - mean) * rsqrt(dot(weights, weights)), -1.0f, 1.0f);

    SeaStateMaskOut[id.xy] = lerp(Push.MinEnergy, Push.MaxEnergy, 0.5f * noise + 0.5f);
}
