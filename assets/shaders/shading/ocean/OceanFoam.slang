implementing OceanRender;

// Persistent foam: a world-space clipmap of FOAM_LEVELS square levels (array layers) of N x N texels around the
// orbit target. Each level is a toroidal window in the drift frame: texel a (absolute, in texels) holds the foam of
// drift-frame point (a + 0.5) * texelSize, stored at a mod N, and world = drift frame + View.FoamDrift.xy. The window
// scrolls with the target, and drift moves the frame with the wind, but no texel is ever resampled: a texel that just
// entered the window starts from 0.
//
// The foam integrates the same coverage the fragment stage draws (EvaluateWhitecapCoverage, unbiased), as
// df/dt = production * coverage - f / tau. The fragment stage reads it back twice: as a raise of the breaking
// threshold, so foam near a crest keeps the whitecaps' detail, and as residual foam that dissolves through the foam
// material's mask

public static const uint FOAM_LEVELS = 2u;

public struct OceanFoamStepParameters
{
    // the window origin of each level in absolute texels: xy level 0, zw level 1
    public int4 WindowOrigins;
    // the origins of the step before. A texel outside that window is new, and starts from 0
    public int4 PreviousOrigins;
    // exp(-dt / tau)
    public float DecayFactor;
    // production rate per second times dt: coverage 1 for 1 / rate seconds fills a texel
    public float ProductionStep;
    // 1 clears every texel this step (the replay sets it on its first step)
    public uint Reset;
    public uint Pad0;
    // xy: the drift-frame offset in world meters, the same value as View.FoamDrift.xy for this step. zw unused
    public float4 Drift;
    // x: exp(-dt/tau_subsurface)
    // y: subsurface production rate * dt
    // z: diffusion weight per step at level 0
    // w: unused
    public float4 SubsurfaceParameters;
};

internal float FoamTexelSize(uint level)
{
    return level == 0u ? View.PersistentFoamParameters.z : View.PersistentFoamParameters.w;
}

// the absolute texel in [origin, origin + N) that storage texel `stored` holds
internal int2 FoamAbsoluteTexel(int2 stored, int2 origin, int size)
{
    const int2 wrapped = ((stored - origin) % size + size) % size;
    return origin + wrapped;
}

// dispatch (N / 8, N / 8, FOAM_LEVELS), after the simulation tick and its mips
[shader("compute")]
[numthreads(8, 8, 1)]
void OceanFoamStepCS(uniform OceanFoamStepParameters StepParams, uint3 id : SV_DispatchThreadID)
{
    uint width;
    uint height;
    uint levels;
    FoamClipmapStorage.GetDimensions(width, height, levels);
    const int size = int(width);

    const uint level = id.z;
    const int2 origin = level == 0u ? StepParams.WindowOrigins.xy : StepParams.WindowOrigins.zw;
    const int2 previousOrigin = level == 0u ? StepParams.PreviousOrigins.xy : StepParams.PreviousOrigins.zw;
    const int2 absolute = FoamAbsoluteTexel(int2(id.xy), origin, size);
    const bool entered = any(absolute < previousOrigin) || any(absolute >= previousOrigin + size);

    const float texelSize = FoamTexelSize(level);
    const float2 surfaceXZ = (float2(absolute) + 0.5f) * texelSize + StepParams.Drift.xy;
    // unbiased: biasing the injection by the foam itself would feed back and run away
    const float coverage = EvaluateWhitecapCoverage(surfaceXZ, float2(texelSize, 0.0f), float2(0.0f, texelSize), 0.0f);

    float2 previous = float2(0.0f);
    if (StepParams.Reset == 0u)
    {
        if (!entered)
        {
            previous = FoamClipmapPrevious[id].rg;
        }
        else if (level == 0u)
        {
            const float texelSize1 = FoamTexelSize(1u);
            const float2 framePos = (float2(absolute) + 0.5f) * texelSize;
            const float2 texel1 = framePos / texelSize1 - 0.5f;
            const int2 baseTexel1 = int2(floor(texel1));
            const int2 prevOrigin1 = StepParams.PreviousOrigins.zw;

            if (all(baseTexel1 >= prevOrigin1) && all(baseTexel1 + 1 < prevOrigin1 + size))
            {
                const float2 f = texel1 - float2(baseTexel1);
                const int2 c00 = ((baseTexel1 % size) + size) % size;
                const int2 c10 = (((baseTexel1 + int2(1, 0)) % size) + size) % size;
                const int2 c01 = (((baseTexel1 + int2(0, 1)) % size) + size) % size;
                const int2 c11 = (((baseTexel1 + int2(1, 1)) % size) + size) % size;

                const float2 s00 = FoamClipmapPrevious[uint3(uint2(c00), 1u)].rg;
                const float2 s10 = FoamClipmapPrevious[uint3(uint2(c10), 1u)].rg;
                const float2 s01 = FoamClipmapPrevious[uint3(uint2(c01), 1u)].rg;
                const float2 s11 = FoamClipmapPrevious[uint3(uint2(c11), 1u)].rg;

                previous = lerp(lerp(s00, s10, f.x), lerp(s01, s11, f.x), f.y);
            }
        }
    }

    // 5-tap cross diffusion for the subsurface bubble plume only (channel G).
    // Scale by (dx0 / dx)^2 so physical spread rate matches between level 0 and level 1
    float prevSubsurface = previous.y;
    const float levelScale = FoamTexelSize(0u) / max(1e-4f, texelSize);
    const float diffusion = saturate(StepParams.SubsurfaceParameters.z * levelScale * levelScale);
    if (StepParams.Reset == 0u && !entered && diffusion > 0.0f)
    {
        static const int2 kOffsets[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
        float neighborSum = 0.0f;

        [unroll]
        for (uint i = 0u; i < 4u; ++i)
        {
            const int2 nAbs = absolute + kOffsets[i];
            if (all(nAbs >= previousOrigin) && all(nAbs < previousOrigin + size))
            {
                const int2 nStored = (int2(id.xy) + kOffsets[i] + size) % size;
                neighborSum += FoamClipmapPrevious[uint3(uint2(nStored), level)].g;
            }
            else
            {
                neighborSum += previous.y;
            }
        }

        prevSubsurface = lerp(previous.y, 0.25f * neighborSum, diffusion);
    }

    const float nextSurface = saturate(previous.x * StepParams.DecayFactor + StepParams.ProductionStep * coverage);
    const float subsurfaceX = prevSubsurface * StepParams.SubsurfaceParameters.x;
    const float subsurfaceY = StepParams.SubsurfaceParameters.y * coverage;
    const float nextSubsurface = saturate(subsurfaceX + subsurfaceY);
    FoamClipmapStorage.Store(id, float2(nextSurface, nextSubsurface));
}

// a cubic B-spline of one level from four bilinear taps (Sigg and Hadwiger, GPU Gems 2 ch. 20). The residual cuts
// the foam at a level, and the contours of a bilinear texture kink at every texel edge; the B-spline's are smooth
internal float2 SampleFoamLevelSmooth(float2 uv, uint level, float size)
{
    const float2 texel = uv * size - 0.5f;
    const float2 base = floor(texel);
    const float2 f = texel - base;
    const float2 f2 = f * f;
    const float2 f3 = f2 * f;
    const float2 w0 = (1.0f - 3.0f * f + 3.0f * f2 - f3) / 6.0f;
    const float2 w1 = (4.0f - 6.0f * f2 + 3.0f * f3) / 6.0f;
    const float2 w2 = (1.0f + 3.0f * f + 3.0f * f2 - 3.0f * f3) / 6.0f;
    const float2 w3 = f3 / 6.0f;
    const float2 g0 = w0 + w1;
    const float2 g1 = w2 + w3;
    // tap positions in texels: the bilinear weights between each pair of texels give the four B-spline weights
    const float2 h0 = (base - 0.5f + w1 / g0) / size;
    const float2 h1 = (base + 1.5f + w3 / g1) / size;
    const float layer = float(level);

    const float2 s00 = FoamClipmap.SampleLevel(OceanSampler, float3(h0.x, h0.y, layer), 0.0f).rg;
    const float2 s10 = FoamClipmap.SampleLevel(OceanSampler, float3(h1.x, h0.y, layer), 0.0f).rg;
    const float2 s01 = FoamClipmap.SampleLevel(OceanSampler, float3(h0.x, h1.y, layer), 0.0f).rg;
    const float2 s11 = FoamClipmap.SampleLevel(OceanSampler, float3(h1.x, h1.y, layer), 0.0f).rg;
    return g0.y * (g0.x * s00 + g1.x * s10) + g1.y * (g0.x * s01 + g1.x * s11);
}

// the persistent foam at a world position, [0, 1]: level 0 near the window center, level 1 beyond, 0 past level 1.
// Each level fades out over the outer part of its window, where filtering would reach across the wrap, and also with
// 3D view distance so high-altitude views drop sub-pixel clipmap levels instead of sampling them
internal float2 SamplePersistentFoam(float2 surface_xz, float view_distance)
{
    if (View.PersistentFoamParameters.x <= 0.0f)
    {
        return 0.0f.xx;
    }

    uint width;
    uint height;
    uint layers;
    FoamClipmap.GetDimensions(width, height, layers);
    const float size = float(width);

    const float2 framePosition = surface_xz - View.FoamDrift.xy;
    const float2 centerFrame = View.FoamDrift.zw - View.FoamDrift.xy;
    float2 foam = 0.0f.xx;
    float remaining = 1.0f;

    [unroll]
    for (uint level = 0u; level < FOAM_LEVELS; ++level)
    {
        const float extent = FoamTexelSize(level) * size;
        const float2 offset = abs(framePosition - centerFrame) / (0.5f * extent);
        const float distanceRatio = view_distance / (2.0f * extent);
        const float edgeMetric = max(max(offset.x, offset.y), distanceRatio);
        const float weight = remaining * (1.0f - smoothstep(0.55f, 0.92f, edgeMetric));
        if (weight > 0.0f)
        {
            const float2 uv = framePosition / extent;
            const float2 sampleVal = (level == 0u)
                ? SampleFoamLevelSmooth(uv, 0u, size)
                : FoamClipmap.SampleLevel(OceanSampler, float3(uv, float(level)), 0.0f).rg;
            foam += weight * sampleVal;
            remaining -= weight;
        }
    }

    return foam;
}

internal struct FoamMaterial
{
    // the opacity mask, uniform on [0, 1]
    float Mask;
    float MacroMask;
    float3 Albedo;
    float2 NormalXY;
    float Roughness;
};

// the foam material at a world position, in the drift frame so it travels with the stored foam
internal FoamMaterial SampleFoamMaterial(float2 surface_xz, float2 grad_x, float2 grad_y, float2 surface_slope)
{
    const float tileSize = max(0.1f, View.FoamResidualParameters.z);
    // gentle warp by wave slope stretches lace across crests and relaxes it in troughs
    const float2 basePos = (surface_xz - View.FoamDrift.xy) + surface_slope * 0.25f;

    // 37-degree rotation + irrational macro scale to kill tiling
    const float2x2 rot = float2x2(0.7986355f, -0.6018150f, 0.6018150f, 0.7986355f);
    const float macroScale = 0.37f;

    const float2 uv0 = basePos / tileSize;
    const float2 ddx0 = grad_x / tileSize;
    const float2 ddy0 = grad_y / tileSize;

    const float2 uv1 = mul(rot, basePos) * (macroScale / tileSize) + float2(0.37f, 0.71f);
    const float2 ddx1 = mul(rot, grad_x) * (macroScale / tileSize);
    const float2 ddy1 = mul(rot, grad_y) * (macroScale / tileSize);

    const float4 s0 = FoamSurface.SampleGrad(OceanSampler, uv0, ddx0, ddy0);
    const float4 s1 = FoamSurface.SampleGrad(OceanSampler, uv1, ddx1, ddy1);

    const float2 n0 = FoamNormal.SampleGrad(OceanSampler, uv0, ddx0, ddy0).xy * 2.0f - 1.0f;
    const float2 n1Raw = FoamNormal.SampleGrad(OceanSampler, uv1, ddx1, ddy1).xy * 2.0f - 1.0f;
    const float2 n1 = mul(n1Raw, rot);

    FoamMaterial material;
    // macro layer breaks up tile repetition while keeping s0's sharp bubble edges
    material.Mask = saturate(s0.r * lerp(0.4f, 1.2f, s1.r));
    material.MacroMask = s1.r;
    const float albedoScalar = lerp(s0.a, s1.a, 0.35f);
    material.Albedo = saturate(albedoScalar * View.FoamTextureParameters.x * View.FoamTextureTint.rgb);
    material.NormalXY = lerp(n0, n1, 0.35f);
    material.Roughness = clamp(lerp(s0.b, s1.b, 0.35f) * Frame.FoamRoughnessScale, 0.0f, 1.0f);
    return material;
}

// the old foam on its own: as the stored foam decays it dissolves through the material's mask, so it breaks into the
// texture's patches and drifts with them. The stored foam is an averaged coverage, and the packer equalized the mask
// to uniform, so the dissolve keeps area: P(mask > 1 - a) = a, and amount * stored of the surface is foam. Once a
// pixel covers a few of the mask's features, its mips have averaged them toward 0.5 and a cut would be wrong, so the
// dissolve blends into its filtered value, the area itself
internal float EvaluateResidualFoam(
    float2 surface_xz,
    float2 grad_x,
    float2 grad_y,
    float stored_foam,
    float mask,
    float macro_mask)
{
    const float area = saturate(max(0.0f, View.FoamResidualParameters.x) * stored_foam);

    uint width;
    uint height;
    uint levels;
    FoamSurface.GetDimensions(0u, width, height, levels);
    const float texelSize = max(0.1f, View.FoamResidualParameters.z) / float(width);
    const float footprint = max(length(grad_x), length(grad_y));
    // Foam002's patches are tens of texels across: from 8 texels per pixel up, the mask stops resolving them
    const float lod = log2(max(footprint / texelSize, 1.0f));
    const float detail = 1.0f - smoothstep(2.5f, 5.0f, lod);

    // Macro layer (0.37x frequency = ~2.7x larger features) stays resolvable ~1.43 mip levels further out
    const float macroDetail = 1.0f - smoothstep(2.5f, 5.0f, lod - 1.434f);
    const float macroFallback = saturate(area * lerp(1.0f, lerp(0.45f, 1.35f, macro_mask), macroDetail));

    const float softness = max(0.01f, View.FoamResidualParameters.y);
    // Soft tail envelope so dying residual lace thins out in opacity instead of leaving 100%-opaque specks
    const float tailEnvelope = smoothstep(0.0f, 0.25f, area);
    const float dissolved = saturate((area - (1.0f - mask)) / softness) * tailEnvelope;
    return lerp(macroFallback, dissolved, detail);
}

// Dissolves active breaking-crest edges through the foam mask while keeping the core crest solid,
// and falls back to raw analytical Dupuy coverage once the pixel footprint exceeds texture detail
internal float EvaluateBreakingFoam(
    float2 grad_x,
    float2 grad_y,
    float breaking,
    float mask,
    float macro_mask)
{
    uint width;
    uint height;
    uint levels;
    FoamSurface.GetDimensions(0u, width, height, levels);
    const float texelSize = max(0.1f, View.FoamResidualParameters.z) / float(width);
    const float footprint = max(length(grad_x), length(grad_y));
    const float lod = log2(max(footprint / texelSize, 1.0f));
    const float detail = 1.0f - smoothstep(2.5f, 5.0f, lod);

    const float macroDetail = 1.0f - smoothstep(2.5f, 5.0f, lod - 1.434f);
    const float macroFallback = saturate(breaking * lerp(1.0f, lerp(0.55f, 1.25f, macro_mask), macroDetail));

    const float softness = max(0.18f, View.FoamResidualParameters.y * 2.5f);
    // 1.35 / 0.65 keeps breaking == 1.0 fully solid while feathering the 0.05-0.6 rim into wispy lace
    const float dissolved = saturate((breaking * 1.35f - (1.0f - mask) * 0.65f) / softness);
    return lerp(macroFallback, dissolved, detail);
}
