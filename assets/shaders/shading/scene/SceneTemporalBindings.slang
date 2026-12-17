implementing SceneTemporal;

[ls_axis_boolean][ls_axis_kind("capability")]
public extern static const bool DEFERRED_USE_WAVE_OPS = true;

internal static const float k_MiddleGray = 0.18f;

public struct TaaPushConstants
{
    public uint2 Dimensions;
    public float2 InvDimensions;
    // 0: the current colour passes through (TAA off, or repeatable frames)
    public uint UseTaa;
    public float BlendAlpha;
    public float2 Padding;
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

[ls_extent_2d("1920", "1080")]
public Texture2D<float4> HdrLightingInput;

// The shared GBuffer motion (RT3): current UV minus previous UV.
[ls_extent_2d("1920", "1080")]
public Texture2D<float2> SceneMotionTexture;

[ls_extent_2d("1920", "1080")]
public Texture2D<float4> HistoryColorTexture;
public SamplerState LinearClampSampler;

[format("rgba16f")]
[ls_extent_2d("1920", "1080")]
public RWTexture2D<float4> HdrResolvedOutput;

[format("rgba16f")]
[ls_extent_2d("1920", "1080")]
public RWTexture2D<float4> NextHistoryOutput;

[ls_extent_2d("1920", "1080")]
public Texture2D<float4> HdrResolvedInput;

[ls_element_count("1")]
public RWStructuredBuffer<float4> ExposureStateBuffer;

// the exposure in stops that the color pipe's composite reads (ColorPipe's ExposureSource::Consumer)
[ls_element_count("1")]
public RWStructuredBuffer<float> CompositeExposureEv;

// one partial log2 luminance sum per 16x16 tile, from SceneExposureReduceCS; 131072 tiles cover 33.5 Mpixel
internal static const uint k_ExposureTileSize = 16u;
internal static const uint k_MaxExposureTiles = 131072u;

[ls_element_count("131072")]
public RWStructuredBuffer<float> ExposurePartials;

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
