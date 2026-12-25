module ddStrata;

// The stratigraphy function s(p) in float (planet_geo README, "Stratigraphy"): which rock layer is at a 3D point.
// geo::EvaluateStrata (modules/PlanetGeo, src/Strata.cpp) is the double reference; StrataGpuTest compares the two.
// u is the horizontal position in a local frame that the caller chooses (m), z the elevation (m). Float steps are
// about 1e-7 of |u|, so keep |u| under about 1000 km: 0.1 m steps.

// The layout of geo::StrataGpuModel.
public struct StrataLayerRecord
{
    // thickness_m, erodibility, talus_deg, diffusivity
    public float4 Rock;
    // linear RGB, scree_deg
    public float4 Color;
    // family, unused x3
    public uint4 Info;
    // bed thickness_m, bed contrast, unused x2
    public float4 Beds;
};

public struct StrataModel
{
    // fold axis xy (unit), dip xy (m per m)
    public float4 AxisDip;
    // datum_m, shortening, wavelength_m, sharpness
    public float4 Fold;
    // phase_rad, warp amplitude_m, warp wavelength_m, plunge variation
    public float4 Warp;
    // fault normal xy (unit), fault spacing_m (0 = no faults), fault throw_m
    public float4 Faults;
    // plunge wavelength_m, basement depth_m, unused x2
    public float4 Plunge;
    // band threshold, unused x2, fault softness
    public float4 Bands;
    // seed, layer count, has basement, has bands
    public uint4 Counts;
    // the repeating layers, then the basement at index layer count, then the rock of its bands
    public StrataLayerRecord Layers[9];
};

public struct StrataSample
{
    public float DatumElevation_m;
    // DatumElevation_m - z: negative above the datum
    public float Depth_m;
    // 0 to layer count - 1, or layer count for the basement
    public uint Layer;
    public float ContactDistance_m;
    // a large value with no faults
    public float FaultDistance_m;
    // the unit normal of the bedding plane, pointing up: x and y along u, z up
    public float3 BeddingNormal;
};

internal static const float k_Pi = 3.14159265358979;
internal static const float k_Sqrt2 = 1.41421356237310;
internal static const float k_Rsqrt2 = 0.70710678118655;
internal static const float k_MinShortening = 0.05;
internal static const float k_FaultHashScale = 1.0 / 16777216.0;
internal static const float k_NoFault_m = 3.0e38;
internal static const uint k_WarpXSalt = 0x9E3779B9u;
internal static const uint k_WarpYSalt = 0x3C6EF372u;
internal static const uint k_PlungeSalt = 0xDAA66D2Bu;
internal static const uint k_FaultSalt = 0x78DDE6E4u;

internal static const float2 k_Gradients[8] =
{
    float2(1.0, 0.0), float2(-1.0, 0.0), float2(0.0, 1.0), float2(0.0, -1.0),
    float2(k_Rsqrt2, k_Rsqrt2), float2(-k_Rsqrt2, k_Rsqrt2), float2(k_Rsqrt2, -k_Rsqrt2), float2(-k_Rsqrt2, -k_Rsqrt2),
};

// lowbias32 (Chris Wellons)
public uint StrataHash(uint value)
{
    value ^= value >> 16u;
    value *= 0x7FEB352Du;
    value ^= value >> 15u;
    value *= 0x846CA68Bu;
    value ^= value >> 16u;
    return value;
}

internal uint HashCell(int x, int y, uint seed)
{
    const uint hashY = StrataHash(uint(y) ^ StrataHash(seed));
    return StrataHash(uint(x) ^ hashY);
}

internal float Fade(float t)
{
    return t * t * t * ((t * ((t * 6.0) - 15.0)) + 10.0);
}

internal float FadeDerivative(float t)
{
    const float fromOne = t - 1.0;
    return 30.0 * t * t * fromOne * fromOne;
}

internal float2 Gradient(int x, int y, uint seed)
{
    return k_Gradients[HashCell(x, y, seed) & 7u];
}

internal uint ChannelSeed(uint seed, uint salt)
{
    return StrataHash(seed + salt);
}

// Gradient noise in [-1, 1], zero at integer points, and its derivatives: { value, d/dx, d/dy }.
public float3 StrataNoiseGradient(float2 p, uint seed)
{
    const float2 cell = floor(p);
    const int ix = int(cell.x);
    const int iy = int(cell.y);
    const float2 f = p - cell;

    const float2 g00 = Gradient(ix, iy, seed);
    const float2 g10 = Gradient(ix + 1, iy, seed);
    const float2 g01 = Gradient(ix, iy + 1, seed);
    const float2 g11 = Gradient(ix + 1, iy + 1, seed);
    const float n00 = dot(g00, f);
    const float n10 = dot(g10, f - float2(1.0, 0.0));
    const float n01 = dot(g01, f - float2(0.0, 1.0));
    const float n11 = dot(g11, f - float2(1.0, 1.0));

    const float sx = Fade(f.x);
    const float sy = Fade(f.y);
    const float bottom = n00 + (sx * (n10 - n00));
    const float top = n01 + (sx * (n11 - n01));

    // the derivatives of bottom and top, then of the blend between them
    const float dsx = FadeDerivative(f.x);
    const float dsy = FadeDerivative(f.y);
    const float2 bottomD = g00 + (sx * (g10 - g00)) + float2(dsx * (n10 - n00), 0.0);
    const float2 topD = g01 + (sx * (g11 - g01)) + float2(dsx * (n11 - n01), 0.0);
    const float2 derivative = bottomD + (sy * (topD - bottomD)) + float2(0.0, dsy * (top - bottom));

    return k_Sqrt2 * float3(bottom + (sy * (top - bottom)), derivative);
}

public float StrataNoise(float2 p, uint seed)
{
    return StrataNoiseGradient(p, seed).x;
}

static const uint k_BendSeed = 0x2B7E1516u;
static const float k_LongestBendM = 60000.0;
static const float k_BendShare = 0.3;

// How far geo::BendStrataEdge moves the point u, by noise with wavelengths from finest_m (not included) up to coarsest_m.
public float2 StrataBend(float2 u, float coarsest_m, float finest_m)
{
    float2 bend = float2(0.0, 0.0);
    uint octave = 0u;

    for (float waveM = k_LongestBendM; waveM > max(finest_m, 1.0); waveM *= 0.5)
    {
        if (waveM <= coarsest_m)
        {
            const float2 p = u / waveM;
            bend += k_BendShare * waveM * float2(StrataNoise(p, k_BendSeed + (2u * octave)), StrataNoise(p, k_BendSeed + (2u * octave) + 1u));
        }

        ++octave;
    }

    return bend;
}

// The geometry part of s(p) at u: the datum elevation, the distance to the nearest fault plane, and the datum's slope
// (d datum / du).
public struct StrataDatumResult
{
    public float Elevation_m;
    public float FaultDistance_m;
    public float2 Slope;
};

public StrataDatumResult StrataDatum(StrataModel model, float2 u)
{
    const uint seed = model.Counts.x;

    // the warp, and its Jacobian: row r of jacobian is d warped[r] / du
    float2 warped = u;
    float2x2 jacobian = float2x2(1.0, 0.0, 0.0, 1.0);

    if (model.Warp.y > 0.0 && model.Warp.z > 0.0)
    {
        const float2 w = u / model.Warp.z;
        const float3 noiseX = StrataNoiseGradient(w, ChannelSeed(seed, k_WarpXSalt));
        const float3 noiseY = StrataNoiseGradient(w, ChannelSeed(seed, k_WarpYSalt));
        const float scale = model.Warp.y / model.Warp.z;
        warped += model.Warp.y * float2(noiseX.x, noiseY.x);
        jacobian = float2x2(1.0 + (scale * noiseX.y), scale * noiseX.z,
                            scale * noiseY.y, 1.0 + (scale * noiseY.z));
    }

    // the folds: a wave across the axis whose steepest limb dips at acos(shortening)
    const float2 axis = model.AxisDip.xy;
    const float across = (warped.y * axis.x) - (warped.x * axis.y);
    const float sharpness = model.Fold.w;
    const float waveNumber = 2.0 * k_Pi / model.Fold.z;
    const float limbDip = acos(clamp(model.Fold.y, k_MinShortening, 1.0));
    const float slopePerAmplitude = waveNumber * ((1.0 - sharpness) + (sharpness * 2.0 / k_Pi));
    const float baseAmplitude = tan(limbDip) / slopePerAmplitude;
    float amplitude = baseAmplitude;
    // d(amplitude) / d(warped)
    float2 amplitudeGradient = float2(0.0, 0.0);

    if (model.Warp.w > 0.0 && model.Plunge.x > 0.0)
    {
        const float3 plunge = StrataNoiseGradient(warped / model.Plunge.x, ChannelSeed(seed, k_PlungeSalt));
        amplitude *= 1.0 - (model.Warp.w * (0.5 - (0.5 * plunge.x)));
        amplitudeGradient = (baseAmplitude * model.Warp.w * 0.5 / model.Plunge.x) * plunge.yz;
    }

    const float angle = (waveNumber * across) + model.Warp.x;
    const float sine = sin(angle);
    const float cosine = cos(angle);
    const float chevron = (2.0 / k_Pi) * asin(sine);
    const float wave = ((1.0 - sharpness) * sine) + (sharpness * chevron);
    const float fold = amplitude * wave;

    // a chevron hinge has no slope, so it takes 0 there
    const float chevronSlope = (cosine == 0.0) ? 0.0 : ((cosine > 0.0) ? (2.0 / k_Pi) : (-2.0 / k_Pi));
    const float waveSlope = waveNumber * (((1.0 - sharpness) * cosine) + (sharpness * chevronSlope));
    const float2 foldByWarped = (amplitude * waveSlope * float2(-axis.y, axis.x)) + (wave * amplitudeGradient);

    // the faults: blocks between parallel vertical planes, each moved up or down by its own throw
    float throw_m = 0.0;
    float faultDistance = k_NoFault_m;

    if (model.Faults.z > 0.0)
    {
        const float blocks = dot(warped, model.Faults.xy) / model.Faults.z;
        const float block = floor(blocks);
        const uint hash = HashCell(int(block), 0, ChannelSeed(seed, k_FaultSalt));
        const float unit = float(hash >> 8u) * k_FaultHashScale;
        throw_m = model.Faults.w * ((2.0 * unit) - 1.0);
        const float within = blocks - block;
        faultDistance = min(within, 1.0 - within) * model.Faults.z;
    }

    StrataDatumResult result;
    result.Elevation_m = model.Fold.x + dot(model.AxisDip.zw, u) + fold + throw_m;
    result.FaultDistance_m = faultDistance;
    result.Slope = model.AxisDip.zw + mul(foldByWarped, jacobian);
    return result;
}

public StrataSample EvaluateStrata(StrataModel model, float2 u, float z)
{
    const StrataDatumResult datum = StrataDatum(model, u);
    const uint layerCount = model.Counts.y;
    const bool hasBasement = model.Counts.z != 0u;
    const float basementDepth = model.Plunge.y;

    StrataSample sample;
    sample.DatumElevation_m = datum.Elevation_m;
    sample.Depth_m = datum.Elevation_m - z;
    sample.FaultDistance_m = datum.FaultDistance_m;
    sample.BeddingNormal = normalize(float3(-datum.Slope, 1.0));

    if (hasBasement && sample.Depth_m >= basementDepth)
    {
        sample.Layer = layerCount;
        sample.ContactDistance_m = sample.Depth_m - basementDepth;
        return sample;
    }

    float period = 0.0;

    for (uint layer = 0u; layer < layerCount; ++layer)
    {
        period += model.Layers[layer].Rock.x;
    }

    const float inPeriod = sample.Depth_m - (period * floor(sample.Depth_m / period));
    float top = 0.0;
    sample.Layer = layerCount - 1u;
    sample.ContactDistance_m = 0.0;

    for (uint layer = 0u; layer < layerCount; ++layer)
    {
        const float bottom = top + model.Layers[layer].Rock.x;

        if (inPeriod < bottom)
        {
            sample.Layer = layer;
            sample.ContactDistance_m = min(inPeriod - top, bottom - inPeriod);
            break;
        }

        top = bottom;
    }

    if (hasBasement)
    {
        sample.ContactDistance_m = min(sample.ContactDistance_m, basementDepth - sample.Depth_m);
    }

    return sample;
}
