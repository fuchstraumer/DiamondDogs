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
    public float2 Padding;
};

[format("r16f")]
public RWTexture2D<float> SeaStateMaskOut;

float EvaluateNoise(float2 position_meters, SeaStateMaskPushConstants push)
{
    const float3 position = float3(position_meters.x, 0.0f, position_meters.y);

    if (push.UseBillow != 0)
    {
        Fractal<Simplex3, Billow> billow;
        billow.rule.gain = push.Gain;
        billow.frequency = push.Frequency;
        billow.lacunarity = push.Lacunarity;
        billow.octaveCount = push.OctaveCount;
        billow.seed = push.Seed;
        billow.rotateOctaves = 1;
        return billow.eval(position);
    }

    Fractal<Simplex3, Fbm> fbm;
    fbm.rule.gain = push.Gain;
    fbm.frequency = push.Frequency;
    fbm.lacunarity = push.Lacunarity;
    fbm.octaveCount = push.OctaveCount;
    fbm.seed = push.Seed;
    fbm.rotateOctaves = 1;
    return fbm.eval(position);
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
