implementing OceanDeferred;
__include OceanDeferredBindings;

internal static const float DEFERRED_INV_PI = 0.31830988618379067154f;
internal static const float k_MiddleGray = 0.18f;

// Push constant definitions
public struct SpecularAaPushConstants
{
    public uint2 Dimensions;
    public float SpecularAaStrength;
    public float Padding;
};

public struct HiZPushConstants
{
    public uint2 DstDimensions;
    public uint2 SrcDimensions;
};

public struct DeferredLightingPushConstants
{
    public float4 InvViewProjection[4];
    public uint2 Dimensions;
    public float2 InvDimensions;
};

public struct TaaPushConstants
{
    public uint2 Dimensions;
    public float2 InvDimensions;
};

public struct AutoExposurePushConstants
{
    public uint2 Dimensions;
    public float DeltaTime;
    public float AdaptationSpeed;
    public float MinLogLum;
    public float MaxLogLum;
    // stops added to the metered exposure
    public float CompensationEv;
    public float Padding;
};

internal float3 ClipToWorld(float4 clip, float4 invVp[4])
{
    const float4 worldH = float4(
        dot(invVp[0], clip),
        dot(invVp[1], clip),
        dot(invVp[2], clip),
        dot(invVp[3], clip)
    );
    return worldH.xyz / max(1e-7f, worldH.w);
}

internal float Erfc(float x)
{
    return 2.0f * exp(-x * x) / (2.319f * x + sqrt(4.0f + 1.52f * x * x));
}

internal float Lambda(float cosTheta, float sigmaSq)
{
    const float v = cosTheta / sqrt(max(1e-5f, (1.0f - cosTheta * cosTheta) * (2.0f * sigmaSq)));
    return max(0.0f, (exp(-v * v) - v * 1.77245385f * Erfc(v)) / max(1e-5f, 2.0f * v * 1.77245385f));
}

internal float EvaluateOceanSpecular(
    float3 L,
    float3 V,
    float3 N,
    float3 Tx,
    float3 Ty,
    float2 sigmaSq)
{
    const float3 H = normalize(L + V);
    const float zH = max(1e-4f, dot(H, N));
    const float zetax = dot(H, Tx) / zH;
    const float zetay = dot(H, Ty) / zH;
    const float zL = max(0.001f, dot(L, N));
    const float zV = max(0.001f, dot(V, N));
    const float zH2 = zH * zH;

    const float p = exp(-0.5f * (zetax * zetax / sigmaSq.x + zetay * zetay / sigmaSq.y))
        / (2.0f * 3.14159265f * sqrt(sigmaSq.x * sigmaSq.y));

    const float vx = dot(V, Tx);
    const float vy = dot(V, Ty);
    const float vLenSq = vx * vx + vy * vy;
    const float cosV2 = (vLenSq > 1e-6f) ? (vx * vx / vLenSq) : 1.0f;
    const float sigmaV2 = sigmaSq.x * cosV2 + sigmaSq.y * (1.0f - cosV2);

    const float lx = dot(L, Tx);
    const float ly = dot(L, Ty);
    const float lLenSq = lx * lx + ly * ly;
    const float cosL2 = (lLenSq > 1e-6f) ? (lx * lx / lLenSq) : 1.0f;
    const float sigmaL2 = sigmaSq.x * cosL2 + sigmaSq.y * (1.0f - cosL2);

    const float tVh = 1.0f - saturate(dot(V, H));
    const float tVh2 = tVh * tVh;
    const float tVh5 = tVh2 * tVh2 * tVh;
    const float fresnel = 0.02f + 0.98f * tVh5;
    const float denom = (1.0f + Lambda(zL, sigmaL2) + Lambda(zV, sigmaV2)) * zV * zH2 * zH2 * 4.0f;

    return (fresnel * p) / max(1e-5f, denom);
}

internal float EvaluateBrunetonMeanFresnel(float cosThetaV, float sigmaV)
{
    const float exponent = 5.0f * exp(-2.69f * sigmaV);
    const float denom = 1.0f + 22.7f * pow(max(0.0f, sigmaV), 1.5f);
    return pow(max(0.0f, 1.0f - cosThetaV), exponent) / max(1e-5f, denom);
}

internal float EvaluateBrunetonFresnel(float3 V, float3 N, float2 sigmaSq)
{
    const float sigmaV = sqrt(max(0.0f, 0.5f * (sigmaSq.x + sigmaSq.y)));
    const float mu = dot(V, N);
    const float muMin = clamp(0.08f + 0.30f * sigmaV, 0.08f, 0.22f);
    const float cosThetaV = saturate(0.5f * (mu + sqrt(mu * mu + muMin * muMin)));
    return 0.02f + 0.98f * EvaluateBrunetonMeanFresnel(cosThetaV, sigmaV);
}

// Smoothly limits away-facing wave back-slopes (nv < 0) to the Smith visible-normal masking bound so back-slopes
// reflect the ambient mid-sky (reflect(-V, N).y >= 0.55 * V.y) instead of clamping onto the 0-degree horizon band.
internal float3 RegularizeGrazingNormal(float3 V, float3 N, float2 sigmaSq)
{
    const float2 vHorizXz = V.xz;
    const float vHorizLen = length(vHorizXz);
    if (vHorizLen < 1e-4f)
    {
        return N;
    }

    const float2 vDirXz = vHorizXz / vHorizLen;
    const float nv = dot(N.xz, vDirXz);
    const float2 nPerpXz = N.xz - nv * vDirXz;

    const float sigmaV = sqrt(max(0.0f, 0.5f * (sigmaSq.x + sigmaSq.y)));
    const float effectiveVy = max(0.05f, V.y + 0.20f * sigmaV);
    const float nvMin = -0.18f * (effectiveVy / vHorizLen) * N.y;
    const float diff = nv - nvMin;
    const float smoothness = 0.08f * N.y;
    const float nvMasked = nvMin + 0.5f * (diff + sqrt(diff * diff + smoothness * smoothness));

    const float2 maskedXz = nPerpXz + nvMasked * vDirXz;
    return normalize(float3(maskedXz.x, max(0.25f, N.y), maskedXz.y));
}

internal float3 RgbToYCoCg(float3 c)
{
    return float3(
        0.25f * c.r + 0.5f * c.g + 0.25f * c.b,
        0.5f * c.r - 0.5f * c.b,
       -0.25f * c.r + 0.5f * c.g - 0.25f * c.b
    );
}

internal float3 YCoCgToRgb(float3 c)
{
    return float3(
        c.x + c.y - c.z,
        c.x + c.z,
        c.x - c.y - c.z
    );
}

// -------------------------------------------------------------------------------------------------
// Atmosphere debug modes (deferred path with the Bruneton sky only). View.ShadingParameters.z stores the mode.
// A mode replaces the lighting output with the gray value s, and a reader decodes value = s * scale
// (value = (s - 0.5) * 2 * scale for the signed modes). Sky pixels are written magenta so that a reader can mask them.
//   1 heighterror    scale 1.0 m     |target height the runtime derives from the camera and the distance - target height from its position|
//   2 muerror        scale 0.0001    |mu_target the runtime derives - mu_target from the target position|
//   3 museam         signed, 0.05    mu_target - mu_horizon(h_target), runtime values
//   4 inscatter      scale 2.0       luminance of the aerial perspective in-scatter (AP1)
//   5 transmittance  scale 1.0       mean of the RGB segment transmittance
//   6 constant       s = 0.5         readback check
//   7 lutformula     scale 64 texels |u_mu by the OLD float formula - u_mu by the stable formula|, both on the old km chain
//                                    (shows the error that the fix removed; it does not run in the shading path)
//   8 luttotal       scale 64 texels |u_mu the runtime looks up - u_mu from the target position and the stable formula|
//   9 museamcam      signed, 0.05    mu_cam - mu_horizon(h_cam), runtime values
// -------------------------------------------------------------------------------------------------

internal static const uint ATMOS_DEBUG_OFF = 0u;
internal static const uint ATMOS_DEBUG_HEIGHT_ERROR = 1u;
internal static const uint ATMOS_DEBUG_MU_ERROR = 2u;
internal static const uint ATMOS_DEBUG_MU_SEAM = 3u;
internal static const uint ATMOS_DEBUG_INSCATTER = 4u;
internal static const uint ATMOS_DEBUG_TRANSMITTANCE = 5u;
internal static const uint ATMOS_DEBUG_CONSTANT = 6u;
internal static const uint ATMOS_DEBUG_LUT_FORMULA = 7u;
internal static const uint ATMOS_DEBUG_LUT_TOTAL = 8u;
internal static const uint ATMOS_DEBUG_MU_SEAM_CAMERA = 9u;

internal struct AtmosphereDebugValues
{
    float HeightErrorMeters;
    float MuError;
    float MuSeam;
    float MuSeamCamera;
    float InscatterLuminance;
    float TransmittanceMean;
    float LutFormulaTexels;
    float LutTotalTexels;
};

internal uint GetAtmosphereDebugMode()
{
    return uint(View.ShadingParameters.z + 0.5f);
}

// mode 3 and 9: mu of the horizon at a height above the ground, from the height directly: 1 - (R/r)^2 = h (2R + h) / r^2
// -------------------------------------------------------------------------------------------------
// SSR debug modes. View.ShadingParameters.w stores the mode. A mode replaces the lighting output with the gray value
// s, and a reader decodes value = s * scale. Sky pixels are written magenta so that a reader can mask them. A pixel
// that the march does not reach (SSR off, or a reflection ray that points high) reads 0 in every mode.
//   1 hit        scale 1     1 when the march hits, 0 when it misses
//   2 weight     scale 2     the final hitWeight, which SsrIntensity caps (the UI allows 2)
//   3 step       scale 12    hit step + 1 (the march has 12 steps), 0 for a miss
//   4 thickness  scale 10 m  view depth in metres by which the ray is behind the scene surface at the hit
//   5 distance   scale 25 m  ray distance from the shaded point at the hit
// -------------------------------------------------------------------------------------------------

internal static const int SSR_STEP_COUNT = 12;
internal static const float SSR_MIN_THICKNESS_METERS = 0.25f;
internal static const float SSR_DISTANCE_FADE_START_METERS = 12.0f;
internal static const float SSR_DISTANCE_FADE_END_METERS = 22.0f;
internal static const float SSR_PIXEL_GATE_START = 1.5f;
internal static const float SSR_PIXEL_GATE_END = 4.5f;

internal static const uint SSR_DEBUG_OFF = 0u;
internal static const uint SSR_DEBUG_HIT = 1u;
internal static const uint SSR_DEBUG_WEIGHT = 2u;
internal static const uint SSR_DEBUG_STEP = 3u;
internal static const uint SSR_DEBUG_THICKNESS = 4u;
internal static const uint SSR_DEBUG_DISTANCE = 5u;

internal uint GetSsrDebugMode()
{
    return uint(View.ShadingParameters.w + 0.5f);
}

internal static const uint SURF_DEBUG_OFF = 0u;
internal static const uint SURF_DEBUG_NORMAL = 1u;
internal static const uint SURF_DEBUG_SLOPE = 2u;
internal static const uint SURF_DEBUG_STRETCH = 3u;
internal static const uint SURF_DEBUG_JACOBIAN = 4u;
internal static const uint SURF_DEBUG_LEAN_SIGMA = 5u;
internal static const uint SURF_DEBUG_MIP_LEVEL = 6u;
internal static const uint SURF_DEBUG_CASCADE_WEIGHTS = 7u;
internal static const uint SURF_DEBUG_REFLECT_DIR = 8u;
internal static const uint SURF_DEBUG_FOAM_TERMS = 9u;
internal static const uint SURF_DEBUG_SPECULAR_SPLIT = 10u;
internal static const uint SURF_DEBUG_SLOPE_DIRECTION = 11u;
internal static const uint SURF_DEBUG_COMPRESSION = 12u;
internal static const uint SURF_DEBUG_FINE_ENERGY = 13u;
internal static const uint SURF_DEBUG_WIREFRAME = 14u;

internal uint GetSurfaceDebugMode()
{
    return uint(View.LodParameters.w + 0.5f);
}

internal float ViewLengthScale(uint cascade)
{
    return View.LengthScales[cascade >> 2u][cascade & 3u];
}

internal float ViewCascadeWeight(uint cascade)
{
    return View.CascadeWeights[cascade >> 2u][cascade & 3u];
}

internal float CascadeDistanceWeight(uint cascade, float distance)
{
    const float fadeStart = View.LodParameters.x * ViewLengthScale(cascade);
    return ViewCascadeWeight(cascade) * (1.0f - smoothstep(fadeStart, 2.0f * fadeStart, distance));
}

internal float EncodeSsrDebugScalar(uint mode, float hit, float weight, int hitStep, float thicknessMeters, float distanceMeters)
{
    switch (mode)
    {
    case SSR_DEBUG_HIT: return hit;
    case SSR_DEBUG_WEIGHT: return weight * 0.5f;
    case SSR_DEBUG_STEP: return float(hitStep + 1) / 12.0f;
    case SSR_DEBUG_THICKNESS: return saturate(thicknessMeters / 10.0f);
    case SSR_DEBUG_DISTANCE: return saturate(distanceMeters / 25.0f);
    default: return 0.0f;
    }
}
