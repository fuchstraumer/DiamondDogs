implementing SceneDeferred;

import HillaireAtmosphere;
import SceneGBuffer;

public struct SceneTilePushConstants
{
    public uint2 Dimensions;
    public uint2 TileCounts;
};

public struct SceneLightingPushConstants
{
    public float4 InvViewProjection[4];
    // xyz: the camera position; w: the sky intensity scale
    public float4 CameraPositionSkyScale;
    // xyz: the direction to the sun; w: 1 for the atmosphere sky, 0 for black
    public float4 SunDirectionUseAtmosphere;
    public uint2 Dimensions;
    public float2 InvDimensions;
};

// Each list holds [count, groups x, groups y, groups z]: the count from classification, then the indirect dispatch.
internal static const uint k_TileArgsStride = 4u;

// The indirect dispatch is 2D: WebGPU and the Vulkan minimum allow only 65535 groups on one axis.
internal static const uint k_TileGroupsPerRow = 4096u;

public ConstantBuffer<HillaireAtmosphereParameters> SceneAtmosphereParams;

[ls_extent_2d("1920", "1080")]
public Texture2D<float4> GBufferBaseColor;

[ls_extent_2d("1920", "1080")]
public Texture2D<uint> GBufferNormal;

[ls_extent_2d("1920", "1080")]
public Texture2D<float4> GBufferMaterial;

[ls_extent_2d("1920", "1080")]
public Texture2D<float> GBufferClass;

[ls_extent_2d("1920", "1080")]
public Texture2D<float4> SceneEmissiveTexture;

[ls_extent_2d("1920", "1080")]
public Texture2D<float> SceneDepthTexture;

public extern struct TileArgsBuffer : IAtomicBuffer<uint>;

[ls_element_count("8")]
public TileArgsBuffer TileArgs;

[ls_element_count("1048576")]
public RWStructuredBuffer<uint> TileLists;

[ls_element_count("8")]
public StructuredBuffer<uint> TileArgsIn;

[ls_element_count("1048576")]
public StructuredBuffer<uint> TileListsIn;

[ls_extent_2d("256", "64")]
public Texture2D<float4> SceneTransmittanceLut;

[ls_extent_2d("200", "100")]
public Texture2D<float4> SceneSkyViewLut;

[ls_extent_3d("32", "32", "32")]
public Texture3D<float4> SceneAerialPerspectiveLut;

[ls_element_count("1")]
public StructuredBuffer<HillaireLightingData> SceneAtmosphereLighting;

public SamplerState SceneSkyViewSampler;
public SamplerState SceneLinearSampler;

[format("rgba16f")]
[ls_extent_2d("1920", "1080")]
public WTexture2D<float4> SceneColorOutput;

[format("r32f")]
[ls_extent_2d("1920", "1080")]
public WTexture2D<float> OpaqueDepthOutput;

internal float3 SceneClipToWorld(float4 clip, float4 invVp[4])
{
    const float4 worldH = float4(
        dot(invVp[0], clip),
        dot(invVp[1], clip),
        dot(invVp[2], clip),
        dot(invVp[3], clip)
    );
    return worldH.xyz / max(1e-7f, worldH.w);
}

// The pixel that this thread lights, from the tile list of one class. False when the thread has no pixel.
internal bool TilePixel(uint list, uint3 groupId, uint3 threadId, uint2 dimensions, out int2 coord)
{
    coord = int2(0, 0);
    const uint tileIndex = groupId.y * k_TileGroupsPerRow + groupId.x;
    const uint tileCount = min(TileArgsIn[list * k_TileArgsStride], k_SceneMaxTilesPerList);

    if (tileIndex >= tileCount)
    {
        return false;
    }

    const uint packed = TileListsIn[list * k_SceneMaxTilesPerList + tileIndex];
    const uint2 tile = uint2(packed & 0xFFFFu, packed >> 16u);
    const uint2 pixel = tile * k_SceneTileSize + threadId.xy;

    if (any(pixel >= dimensions))
    {
        return false;
    }

    coord = int2(pixel);
    return true;
}
