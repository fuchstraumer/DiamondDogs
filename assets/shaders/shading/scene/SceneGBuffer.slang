module SceneGBuffer;

// The shared opaque GBuffer that every geometry producer writes (terrain, scatter, trees). The C++ mirror of these
// constants is modules/SceneDeferred/include/SceneGBufferLayout.hpp: change both together.
//
// RT0 RGB10A2_UNORM  sqrt(base colour) in the scene working primaries; .a = lighting flags (2 bits) only
// RT1 R32_UINT       octahedral normal, two snorm16 values
// RT2 RGBA8_UNORM    perceptual roughness, metalness, custom 0, custom 1
// RT3 RG16_FLOAT     screen motion in UV units (current minus previous)
// RT4 R8 class       5 bits class + 3 bits flags. R8_UNORM until Lodestone has R8_UINT: the value is code / 255.
// SceneEmissive      RGBA16_FLOAT, emissive and baked indirect radiance, added by the lighting pass

public static const uint k_SceneClassBits = 5u;
public static const uint k_SceneClassMask = (1u << k_SceneClassBits) - 1u;

// Class 0 is the cleared value: the sky. Classification gives it its own tile list, and class != 0 means foreground.
public static const uint k_SceneClassSky = 0u;
public static const uint k_SceneClassStandard = 1u;

public static const uint k_SceneFlagReactive = 1u << 5u;
public static const uint k_SceneFlagReceivesDecals = 1u << 6u;

public static const uint k_SceneTileSize = 8u;

// One tile list per class that has a lighting pass: the sky and the standard class.
public static const uint k_SceneTileListCount = 2u;

// 8K (7680 x 4320) has 960 x 540 = 518400 tiles of 8 x 8.
public static const uint k_SceneMaxTilesPerList = 524288u;

// Each list has one indirect dispatch: x = the tile count, y = 1, z = 1.
public static const uint k_SceneTileArgsStride = 3u;

public struct SceneGBufferOutput
{
    public float4 BaseColorFlags : SV_Target0;
    public uint Normal : SV_Target1;
    public float4 Material : SV_Target2;
    public float2 Motion : SV_Target3;
    public float ClassFlags : SV_Target4;
    public float4 Emissive : SV_Target5;
};

// sqrt storage gives about 145 codes below linear 0.02, against 20 for linear 10-bit.
public float4 EncodeBaseColor(float3 linearColor, uint lightingFlags)
{
    return float4(sqrt(saturate(linearColor)), float(lightingFlags & 3u) / 3.0f);
}

public float3 DecodeBaseColor(float4 stored)
{
    return stored.rgb * stored.rgb;
}

internal float2 OctWrap(float2 v)
{
    return (1.0f - abs(v.yx)) * float2(v.x >= 0.0f ? 1.0f : -1.0f, v.y >= 0.0f ? 1.0f : -1.0f);
}

public uint EncodeNormal(float3 normal)
{
    float2 p = normal.xy / (abs(normal.x) + abs(normal.y) + abs(normal.z));

    if (normal.z < 0.0f)
    {
        p = OctWrap(p);
    }

    const int2 snorm = int2(round(clamp(p, -1.0f, 1.0f) * 32767.0f));
    return (uint(snorm.x) & 0xFFFFu) | (uint(snorm.y) << 16u);
}

public float3 DecodeNormal(uint packed)
{
    const int2 snorm = int2(int(packed << 16u) >> 16, int(packed) >> 16);
    const float2 p = max(float2(snorm) / 32767.0f, -1.0f);
    float3 normal = float3(p, 1.0f - abs(p.x) - abs(p.y));
    const float fold = saturate(-normal.z);
    normal.xy += float2(normal.x >= 0.0f ? -fold : fold, normal.y >= 0.0f ? -fold : fold);
    return normalize(normal);
}

public float EncodeClassFlags(uint shadingClass, uint flags)
{
    return float((shadingClass & k_SceneClassMask) | (flags & ~k_SceneClassMask & 0xFFu)) / 255.0f;
}

public uint DecodeClassFlags(float stored)
{
    return uint(round(saturate(stored) * 255.0f));
}

public uint DecodeClass(float stored)
{
    return DecodeClassFlags(stored) & k_SceneClassMask;
}
