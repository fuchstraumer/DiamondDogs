module PlanetTerrain;
import ddHealpix;
import SceneGBuffer;

// The T0 planet terrain (PlanetView README, "Terrain"): one opaque producer of the shared GBuffer. The planet is drawn
// as every HEALPix pixel of order k_PatchOrder, each pixel a patch of 16 x 16 quads, as 4 meshlets of 8 x 8 quads.
// There is no LOD and no culling yet.
//
// Frames (terrain plan T0-1 and T0-3):
// - The planet frame: centred on the planet, the frame of the HEALPix directions.
// - The view frame: the local tangent frame at sea level below the camera, +Y up. The atmosphere and SceneDeferred
//   work in it. ViewRotation turns planet-frame vectors into it.
// The GPU never sees a planet-frame position: PatchCentres holds each patch centre relative to the view frame origin,
// made in double on the CPU, in planet-frame axes. A vertex adds R * HealpixFaceOffset and the height to it.

public static const uint k_PatchOrder = 4u;
public static const uint k_PatchesPerFaceSide = 1u << k_PatchOrder;
public static const uint k_PatchCount = 12u * k_PatchesPerFaceSide * k_PatchesPerFaceSide;
public static const uint k_PatchQuads = 16u;
public static const uint k_MeshletQuads = 8u;
public static const uint k_MeshletsPerPatch = 4u;
internal static const uint k_MeshletVerts = (k_MeshletQuads + 1u) * (k_MeshletQuads + 1u);
internal static const uint k_MeshletPrims = k_MeshletQuads * k_MeshletQuads * 2u;

public struct PlanetTerrainFrame
{
    // rows of the planet -> view frame rotation; w unused
    public float4 ViewRotation[3];
    // view frame -> jittered clip space of this frame
    public float4 ViewProjection[4];
    // view frame of this frame -> jittered clip space of the previous frame
    public float4 CurrentToPreviousClip[4];
    // xy: this frame's jitter in NDC, zw: the previous frame's
    public float4 JitterNdc;
    // x: radius (m), y: height scale (vertical exaggeration), z: 1 / data cells per face side, w: unused
    public float4 Planet;
};

ConstantBuffer<PlanetTerrainFrame> TerrainFrame;
// xyz: the patch centre at sea level minus the view frame origin, in planet-frame axes (m); w unused.
// Index = face * 256 + y * 16 + x, in the face's pixel coordinates at k_PatchOrder.
StructuredBuffer<float4> PatchCentres;
// Elevation above sea level (m), one layer per HEALPix face, texel (x, y) = the face pixel at the data order
Texture2DArray<float> Heights;
SamplerState HeightSampler;

struct TerrainVaryings
{
    float4 Position : SV_Position;
    float4 CurrentClip : TEXCOORD0;
    float4 PreviousClip : TEXCOORD1;
    float3 NormalView : TEXCOORD2;
    float3 UpView : TEXCOORD3;
    float Elevation : TEXCOORD4;
};

internal float3 RotateToView(float3 planetVector)
{
    return float3(dot(TerrainFrame.ViewRotation[0].xyz, planetVector),
                  dot(TerrainFrame.ViewRotation[1].xyz, planetVector),
                  dot(TerrainFrame.ViewRotation[2].xyz, planetVector));
}

internal float4 Transform(float4 rows[4], float3 position)
{
    const float4 p = float4(position, 1.0f);
    return float4(dot(rows[0], p), dot(rows[1], p), dot(rows[2], p), dot(rows[3], p));
}

internal float SampleElevation(uint face, float2 xy)
{
    return Heights.SampleLevel(HeightSampler, float3(xy, float(face)), 0.0f);
}

// The drawn height: the sea is a plain sphere at sea level (terrain plan D8)
internal float DrawnHeight(float elevation)
{
    return max(elevation, 0.0f) * TerrainFrame.Planet.y;
}

// The displaced point minus the displaced point at ref, in planet-frame axes
internal float3 DisplacedOffset(uint face, float2 ref, float2 xy, float radius)
{
    const float3 direction = HealpixFaceToDirection(face, xy);
    return radius * HealpixFaceOffset(face, ref, xy - ref) + DrawnHeight(SampleElevation(face, xy)) * direction;
}

internal TerrainVaryings MakeVertex(uint face, float2 patchCentre, float3 centreRelative, float2 xy)
{
    const float radius = TerrainFrame.Planet.x;
    const float cell = TerrainFrame.Planet.z;
    const float3 direction = HealpixFaceToDirection(face, xy);
    const float elevation = SampleElevation(face, xy);
    const float3 offset = radius * HealpixFaceOffset(face, patchCentre, xy - patchCentre) + DrawnHeight(elevation) * direction;
    const float3 position = RotateToView(centreRelative + offset);

    // central differences of displaced points (terrain plan S2), one-sided at the face edges
    const float2 xPlus = float2(min(xy.x + cell, 1.0f), xy.y);
    const float2 xMinus = float2(max(xy.x - cell, 0.0f), xy.y);
    const float2 yPlus = float2(xy.x, min(xy.y + cell, 1.0f));
    const float2 yMinus = float2(xy.x, max(xy.y - cell, 0.0f));
    const float3 alongX = DisplacedOffset(face, xy, xPlus, radius) - DisplacedOffset(face, xy, xMinus, radius);
    const float3 alongY = DisplacedOffset(face, xy, yPlus, radius) - DisplacedOffset(face, xy, yMinus, radius);
    float3 normal = normalize(cross(alongX, alongY));

    if (dot(normal, direction) < 0.0f)
    {
        normal = -normal;
    }

    TerrainVaryings result;
    result.CurrentClip = Transform(TerrainFrame.ViewProjection, position);
    result.PreviousClip = Transform(TerrainFrame.CurrentToPreviousClip, position);
    result.Position = result.CurrentClip;
    result.NormalView = RotateToView(normal);
    result.UpView = RotateToView(direction);
    result.Elevation = elevation;
    return result;
}

// One group per meshlet: group = patch * 4 + meshlet. 128 threads: one triangle each, and the first 81 one vertex each.
[shader("mesh")]
[outputtopology("triangle")]
[numthreads(128, 1, 1)]
void PlanetTerrainMS(uint3 groupId : SV_GroupID,
                     uint3 threadId : SV_GroupThreadID,
                     out vertices TerrainVaryings verts[k_MeshletVerts],
                     out indices uint3 tris[k_MeshletPrims])
{
    SetMeshOutputCounts(k_MeshletVerts, k_MeshletPrims);

    const uint patch = groupId.x / k_MeshletsPerPatch;
    const uint meshlet = groupId.x % k_MeshletsPerPatch;
    const uint face = patch / (k_PatchesPerFaceSide * k_PatchesPerFaceSide);
    const uint inFace = patch % (k_PatchesPerFaceSide * k_PatchesPerFaceSide);
    const uint2 patchPixel = uint2(inFace % k_PatchesPerFaceSide, inFace / k_PatchesPerFaceSide);
    const float patchSide = 1.0f / float(k_PatchesPerFaceSide);
    const float2 patchCentre = (float2(patchPixel) + 0.5f) * patchSide;
    const float3 centreRelative = PatchCentres[patch].xyz;
    const uint2 meshletOrigin = uint2(meshlet & 1u, meshlet >> 1u) * k_MeshletQuads;
    const uint thread = threadId.x;

    if (thread < k_MeshletVerts)
    {
        const uint2 local = uint2(thread % (k_MeshletQuads + 1u), thread / (k_MeshletQuads + 1u));
        const float2 inPatch = float2(meshletOrigin + local) / float(k_PatchQuads);
        const float2 xy = (float2(patchPixel) + inPatch) * patchSide;
        verts[thread] = MakeVertex(face, patchCentre, centreRelative, xy);
    }

    const uint quad = thread / 2u;
    const uint2 quadCoord = uint2(quad % k_MeshletQuads, quad / k_MeshletQuads);
    const uint v00 = quadCoord.y * (k_MeshletQuads + 1u) + quadCoord.x;
    const uint v10 = v00 + 1u;
    const uint v01 = v00 + (k_MeshletQuads + 1u);
    const uint v11 = v01 + 1u;
    tris[thread] = ((thread & 1u) == 0u) ? uint3(v00, v10, v11) : uint3(v00, v11, v01);
}

// Height and slope colour (terrain plan T0-7), linear, near the scene working primaries
internal float3 TerrainColor(float elevation, float slope)
{
    if (elevation < 0.0f)
    {
        const float depth = saturate(-elevation / 5000.0f);
        return lerp(float3(0.015f, 0.045f, 0.09f), float3(0.004f, 0.012f, 0.035f), depth);
    }

    const float3 lowland = float3(0.07f, 0.11f, 0.035f);
    const float3 upland = float3(0.16f, 0.12f, 0.07f);
    const float3 highRock = float3(0.22f, 0.21f, 0.19f);
    const float3 snow = float3(0.75f, 0.76f, 0.78f);

    float3 color = lerp(lowland, upland, smoothstep(200.0f, 1200.0f, elevation));
    color = lerp(color, highRock, smoothstep(1200.0f, 2600.0f, elevation));
    color = lerp(color, highRock, smoothstep(0.04f, 0.12f, slope));
    color = lerp(color, snow, smoothstep(3000.0f, 3800.0f, elevation) * (1.0f - smoothstep(0.03f, 0.08f, slope)));
    return color;
}

[shader("fragment")]
SceneGBufferOutput PlanetTerrainGBufferFS(TerrainVaryings input)
{
    const float3 normal = normalize(input.NormalView);
    const float3 up = normalize(input.UpView);
    const float slope = 1.0f - saturate(dot(normal, up));
    const bool water = input.Elevation < 0.0f;

    const float2 currentNdc = input.CurrentClip.xy / max(1e-7f, input.CurrentClip.w) - TerrainFrame.JitterNdc.xy;
    const float2 previousNdc = input.PreviousClip.xy / max(1e-7f, input.PreviousClip.w) - TerrainFrame.JitterNdc.zw;

    SceneGBufferOutput output;
    output.BaseColorFlags = EncodeBaseColor(TerrainColor(input.Elevation, slope), 0u);
    output.Normal = EncodeNormal(water ? up : normal);
    output.Material = float4(water ? 0.3f : 0.9f, 0.0f, 1.0f, 0.0f);
    output.Motion = (currentNdc - previousNdc) * float2(0.5f, -0.5f);
    output.ClassFlags = EncodeClassFlags(k_SceneClassStandard, 0u);
    output.Emissive = float4(0.0f, 0.0f, 0.0f, 0.0f);
    return output;
}
