module PlanetTerrain;
import ddHealpix;
import SceneGBuffer;

// The planet terrain (PlanetView README, "Terrain" and "Terrain LOD"): one opaque producer of the shared GBuffer. The
// CPU selects a restricted quadtree of HEALPix nodes; each node is a patch of 16 x 16 quads, drawn as 4 meshlets of
// 8 x 8 quads. The task stage culls patches by the frustum; the mesh stage makes the meshlets and snaps the edges that
// touch a coarser neighbour. The fragment stage samples the heights again for the colour and the normal, so a coarse
// patch far away still shows the data at full resolution.
//
// Frames (terrain plan T0-1 and T0-3):
// - The planet frame: centred on the planet, the frame of the HEALPix directions.
// - The view frame: the local tangent frame at sea level below the camera, +Y up. The atmosphere and SceneDeferred
//   work in it. ViewRotation turns planet-frame vectors into it.
// The GPU never sees a planet-frame position: each patch record holds its centre relative to the view frame origin,
// made in double on the CPU, in planet-frame axes. A vertex adds R * HealpixFaceOffset and the height to it.

public static const uint k_PatchQuads = 16u;
public static const uint k_MeshletQuads = 8u;
public static const uint k_MeshletsPerPatch = 4u;
// patches per task group: one thread each
public static const uint k_TaskPatches = 32u;
internal static const uint k_MeshletVerts = (k_MeshletQuads + 1u) * (k_MeshletQuads + 1u);
internal static const uint k_MeshletPrims = k_MeshletQuads * k_MeshletQuads * 2u;

// CoarserEdges bits: the neighbour across that patch edge is one level coarser
internal static const uint k_EdgeMinusX = 1u;
internal static const uint k_EdgePlusX = 2u;
internal static const uint k_EdgeMinusY = 4u;
internal static const uint k_EdgePlusY = 8u;

public struct PlanetTerrainFrame
{
    // rows of the planet -> view frame rotation; w unused
    public float4 ViewRotation[3];
    // view frame -> jittered clip space of this frame
    public float4 ViewProjection[4];
    // view frame of this frame -> jittered clip space of the previous frame
    public float4 CurrentToPreviousClip[4];
    // left, right, bottom, top and near planes in the view frame, normalized: inside when dot(xyz, p) + w >= 0
    public float4 FrustumPlanes[5];
    // xy: this frame's jitter in NDC, zw: the previous frame's
    public float4 JitterNdc;
    // x: radius (m), y: height scale (vertical exaggeration), z: 1 / data cells per face side, w: the river threshold
    // (log10 of the drainage area in km^2)
    public float4 Planet;
    // x: patch count, y: 1 to tint each patch by its level, z: the overlay (0 none, 1 rivers, 2 basins, 3 depressions),
    // w: unused
    public uint4 Counts;
};

public struct PlanetTerrainPatch
{
    // xyz: the patch centre at sea level minus the view frame origin, in planet-frame axes (m); w unused
    public float4 Centre;
    // xyz: the bound sphere centre minus the view frame origin, in planet-frame axes (m); w: its radius (m)
    public float4 Bound;
    // x: face, y: level | CoarserEdges << 8, z: pixel x, w: pixel y (the HEALPix pixel at order = level)
    public uint4 Node;
};

ConstantBuffer<PlanetTerrainFrame> TerrainFrame;
StructuredBuffer<PlanetTerrainPatch> TerrainPatches;
// Elevation above sea level (m), one layer per HEALPix face: texel (x + 1, y + 1) = the face pixel at the data order,
// with a one-texel apron from the neighbouring faces
Texture2DArray<float> Heights;
SamplerState HeightSampler;
// The drainage classification (PlanetView README, "Drainage classification"), same layout as Heights: x = log10 of the
// drainage area (km^2), y = basin hue in [0, 1), z = pond depth (m, above 0 inside a closed depression), w = log10 of
// the whole basin's area (km^2)
Texture2DArray<float4> Drainage;
// Flood-basalt cover (km), same layout as Heights; 0 where the capture has none
Texture2DArray<float> Basalt;

struct TerrainPayload
{
    uint Patches[k_TaskPatches];
};

struct TerrainVaryings
{
    float4 Position : SV_Position;
    float4 CurrentClip : TEXCOORD0;
    float4 PreviousClip : TEXCOORD1;
    // the face coordinates: linear inside a patch, so interpolation is exact in the face domain
    float2 FaceXy : TEXCOORD2;
    nointerpolation uint Face : TEXCOORD3;
    nointerpolation uint Level : TEXCOORD4;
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
    // face [0, 1] -> the texels inside the apron; at a face edge the bilinear weights then mix both faces equally
    const float cell = TerrainFrame.Planet.z;
    const float2 uv = (xy + cell) / (1.0f + 2.0f * cell);
    return Heights.SampleLevel(HeightSampler, float3(uv, float(face)), 0.0f);
}

// The drainage texel of the cell that holds xy, with no filter: labels must not blend
internal float4 LoadDrainage(uint face, float2 xy)
{
    const uint side = uint(round(1.0f / TerrainFrame.Planet.z));
    const uint2 cell = min(uint2(xy * float(side)), uint2(side - 1u, side - 1u));
    return Drainage.Load(int4(int2(cell + 1u), int(face), 0));
}

internal float3 HueColor(float hue)
{
    return saturate(abs(frac(hue + float3(0.0f, 2.0f / 3.0f, 1.0f / 3.0f)) * 6.0f - 3.0f) - 1.0f);
}

// Flood-basalt trap rock over the land colour: dark grey-brown, fading in over the first 0.6 km of cover. One band per
// 400 m of elevation, the lower part of each band darker, so the stacked flows read as steps (PlanetView README,
// "Flood basalt").
internal float3 ApplyBasalt(float3 color, uint face, float2 xy, float elevation)
{
    const float cell = TerrainFrame.Planet.z;
    const float2 uv = (xy + cell) / (1.0f + 2.0f * cell);
    const float cover = Basalt.SampleLevel(HeightSampler, float3(uv, float(face)), 0.0f);
    const float amount = smoothstep(0.05f, 0.6f, cover);
    const float band = frac(elevation / 400.0f);
    const float3 trap = float3(0.075f, 0.065f, 0.058f) * lerp(0.8f, 1.1f, smoothstep(0.2f, 0.8f, band));
    return lerp(color, trap, amount);
}

// The overlay over the land colour (Counts.z)
internal float3 ApplyOverlay(float3 color, uint face, float2 xy, bool water)
{
    const uint overlay = TerrainFrame.Counts.z;

    if (overlay == 0u || water)
    {
        return color;
    }

    if (overlay == 1u)
    {
        // bilinear, so a river reads as a line across cells
        const float cell = TerrainFrame.Planet.z;
        const float2 uv = (xy + cell) / (1.0f + 2.0f * cell);
        const float logArea = Drainage.SampleLevel(HeightSampler, float3(uv, float(face)), 0.0f).x;
        const float threshold = TerrainFrame.Planet.w;
        const float river = smoothstep(threshold, threshold + 0.25f, logArea);
        const float3 riverColor = lerp(float3(0.03f, 0.12f, 0.30f), float3(0.10f, 0.35f, 0.75f), saturate((logArea - threshold) / 2.0f));
        return lerp(color, riverColor, river);
    }

    const float4 texel = LoadDrainage(face, xy);

    if (overlay == 2u)
    {
        // basins below the river threshold (mostly one-cell coastal basins) stay grey, so only real basins get a hue
        const float3 basinColor = (texel.w >= TerrainFrame.Planet.w) ? 0.5f * HueColor(texel.y) : float3(0.12f, 0.12f, 0.12f);
        return lerp(color, basinColor, 0.7f);
    }

    // depressions: cyan, deeper is stronger
    return lerp(color, float3(0.05f, 0.30f, 0.40f), (texel.z > 0.0f ? 1.0f : 0.0f) * (0.4f + 0.6f * saturate(texel.z / 1000.0f)));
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

// One displaced surface point, relative to the patch centre at sea level, in planet-frame axes
struct SurfacePoint
{
    float3 Offset;
    float2 FaceXy;
};

internal SurfacePoint EvaluateSurface(uint face, float2 patchCentre, float2 xy)
{
    SurfacePoint point;
    point.Offset = DisplacedOffset(face, patchCentre, xy, TerrainFrame.Planet.x);
    point.FaceXy = xy;
    return point;
}

// The surface normal at a face point, in planet-frame axes
internal float3 SurfaceNormal(uint face, float2 xy)
{
    const float radius = TerrainFrame.Planet.x;
    const float cell = TerrainFrame.Planet.z;
    const float3 direction = HealpixFaceToDirection(face, xy);

    // central differences of displaced points (terrain plan S2); at a face edge the step reaches into the apron, and
    // the face map continues past the edge
    const float2 xPlus = float2(xy.x + cell, xy.y);
    const float2 xMinus = float2(xy.x - cell, xy.y);
    const float2 yPlus = float2(xy.x, xy.y + cell);
    const float2 yMinus = float2(xy.x, xy.y - cell);
    const float3 alongX = DisplacedOffset(face, xy, xPlus, radius) - DisplacedOffset(face, xy, xMinus, radius);
    const float3 alongY = DisplacedOffset(face, xy, yPlus, radius) - DisplacedOffset(face, xy, yMinus, radius);
    const float3 normal = normalize(cross(alongX, alongY));
    return (dot(normal, direction) < 0.0f) ? -normal : normal;
}

// The midpoint of two surface points: an odd edge vertex beside a coarser patch lies on that patch's straight edge
internal SurfacePoint Midpoint(SurfacePoint a, SurfacePoint b)
{
    SurfacePoint point;
    point.Offset = 0.5f * (a.Offset + b.Offset);
    point.FaceXy = 0.5f * (a.FaceXy + b.FaceXy);
    return point;
}

// The patch vertex (i, j), 0..16 on each axis, with the edges beside a coarser patch snapped (terrain plan S5)
internal SurfacePoint PatchVertex(uint face, uint2 pixel, float patchSide, float2 patchCentre, uint coarserEdges, uint2 vertex)
{
    const float step = patchSide / float(k_PatchQuads);
    const float2 origin = float2(pixel) * patchSide;
    const bool oddX = (vertex.x & 1u) != 0u;
    const bool oddY = (vertex.y & 1u) != 0u;
    const bool snapAlongY = oddY && (((vertex.x == 0u) && ((coarserEdges & k_EdgeMinusX) != 0u)) ||
                                     ((vertex.x == k_PatchQuads) && ((coarserEdges & k_EdgePlusX) != 0u)));
    const bool snapAlongX = oddX && (((vertex.y == 0u) && ((coarserEdges & k_EdgeMinusY) != 0u)) ||
                                     ((vertex.y == k_PatchQuads) && ((coarserEdges & k_EdgePlusY) != 0u)));

    if (snapAlongY)
    {
        const SurfacePoint below = EvaluateSurface(face, patchCentre, origin + float2(vertex.x, vertex.y - 1u) * step);
        const SurfacePoint above = EvaluateSurface(face, patchCentre, origin + float2(vertex.x, vertex.y + 1u) * step);
        return Midpoint(below, above);
    }

    if (snapAlongX)
    {
        const SurfacePoint left = EvaluateSurface(face, patchCentre, origin + float2(vertex.x - 1u, vertex.y) * step);
        const SurfacePoint right = EvaluateSurface(face, patchCentre, origin + float2(vertex.x + 1u, vertex.y) * step);
        return Midpoint(left, right);
    }

    return EvaluateSurface(face, patchCentre, origin + float2(vertex) * step);
}

internal TerrainVaryings MakeVaryings(float3 centreRelative, SurfacePoint point, uint face, uint level)
{
    const float3 position = RotateToView(centreRelative + point.Offset);

    TerrainVaryings result;
    result.CurrentClip = Transform(TerrainFrame.ViewProjection, position);
    result.PreviousClip = Transform(TerrainFrame.CurrentToPreviousClip, position);
    result.Position = result.CurrentClip;
    result.FaceXy = point.FaceXy;
    result.Face = face;
    result.Level = level;
    return result;
}

internal bool InsideFrustum(float3 centreView, float boundRadius)
{
    for (uint plane = 0u; plane < 5u; ++plane)
    {
        const float4 p = TerrainFrame.FrustumPlanes[plane];

        if (dot(p.xyz, centreView) + p.w < -boundRadius)
        {
            return false;
        }
    }

    return true;
}

groupshared TerrainPayload s_Payload;
groupshared uint s_VisibleCount;

// One thread per patch: keep the patches whose bound sphere touches the frustum, then launch 4 meshlets for each
[shader("amplification")]
[numthreads(k_TaskPatches, 1, 1)]
void PlanetTerrainTS(uint3 groupId : SV_GroupID, uint3 threadId : SV_GroupThreadID)
{
    if (threadId.x == 0u)
    {
        s_VisibleCount = 0u;
    }

    GroupMemoryBarrierWithGroupSync();

    const uint patch = groupId.x * k_TaskPatches + threadId.x;

    if (patch < TerrainFrame.Counts.x)
    {
        const float4 bound = TerrainPatches[patch].Bound;

        if (InsideFrustum(RotateToView(bound.xyz), bound.w))
        {
            uint slot;
            InterlockedAdd(s_VisibleCount, 1u, slot);
            s_Payload.Patches[slot] = patch;
        }
    }

    // every thread passes s_Payload to DispatchMesh, so every write must be visible first
    GroupMemoryBarrierWithGroupSync();
    DispatchMesh(s_VisibleCount * k_MeshletsPerPatch, 1u, 1u, s_Payload);
}

// One group per meshlet: group = payload slot * 4 + meshlet. 128 threads: one triangle each, and the first 81 one
// vertex each.
[shader("mesh")]
[outputtopology("triangle")]
[numthreads(128, 1, 1)]
void PlanetTerrainMS(uint3 groupId : SV_GroupID,
                     uint3 threadId : SV_GroupThreadID,
                     in payload TerrainPayload payload,
                     out vertices TerrainVaryings verts[k_MeshletVerts],
                     out indices uint3 tris[k_MeshletPrims])
{
    SetMeshOutputCounts(k_MeshletVerts, k_MeshletPrims);

    const PlanetTerrainPatch record = TerrainPatches[payload.Patches[groupId.x / k_MeshletsPerPatch]];
    const uint meshlet = groupId.x % k_MeshletsPerPatch;
    const uint face = record.Node.x;
    const uint level = record.Node.y & 0xFFu;
    const uint coarserEdges = (record.Node.y >> 8u) & 0xFu;
    const uint2 patchPixel = record.Node.zw;
    const float patchSide = 1.0f / float(1u << level);
    const float2 patchCentre = (float2(patchPixel) + 0.5f) * patchSide;
    const uint2 meshletOrigin = uint2(meshlet & 1u, meshlet >> 1u) * k_MeshletQuads;
    const uint thread = threadId.x;

    if (thread < k_MeshletVerts)
    {
        const uint2 local = uint2(thread % (k_MeshletQuads + 1u), thread / (k_MeshletQuads + 1u));
        const SurfacePoint point = PatchVertex(face, patchPixel, patchSide, patchCentre, coarserEdges, meshletOrigin + local);
        verts[thread] = MakeVaryings(record.Centre.xyz, point, face, level);
    }

    const uint quad = thread / 2u;
    const uint2 quadCoord = uint2(quad % k_MeshletQuads, quad / k_MeshletQuads);
    const uint v00 = quadCoord.y * (k_MeshletQuads + 1u) + quadCoord.x;
    const uint v10 = v00 + 1u;
    const uint v01 = v00 + (k_MeshletQuads + 1u);
    const uint v11 = v01 + 1u;
    tris[thread] = ((thread & 1u) == 0u) ? uint3(v00, v10, v11) : uint3(v00, v11, v01);
}

// A debug tint per LOD level, so the selection is visible
internal float3 LevelTint(uint level)
{
    const float3 tints[6] = { float3(1.0f, 0.35f, 0.35f), float3(1.0f, 0.75f, 0.3f), float3(0.9f, 1.0f, 0.3f),
                              float3(0.35f, 1.0f, 0.45f), float3(0.35f, 0.8f, 1.0f), float3(0.7f, 0.45f, 1.0f) };
    return tints[level % 6u];
}

// Height and slope colour (terrain plan T0-7), linear, near the scene working primaries
internal float3 TerrainColor(float elevation, float slope)
{
    if (elevation < 0.0f)
    {
        // shelf, then ridges (about 2.5 km), abyssal plains (5-6 km) and trenches (7-8 km) stay apart
        const float3 shelf = float3(0.03f, 0.10f, 0.14f);
        const float3 ridge = float3(0.012f, 0.035f, 0.08f);
        const float3 trench = float3(0.002f, 0.005f, 0.02f);
        const float3 upper = lerp(shelf, ridge, smoothstep(0.0f, 2500.0f, -elevation));
        return lerp(upper, trench, smoothstep(2500.0f, 8000.0f, -elevation));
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
    const float elevation = SampleElevation(input.Face, input.FaceXy);
    const float3 normal = RotateToView(SurfaceNormal(input.Face, input.FaceXy));
    const float3 up = RotateToView(HealpixFaceToDirection(input.Face, input.FaceXy));
    const float slope = 1.0f - saturate(dot(normal, up));
    const bool water = elevation < 0.0f;

    const float2 currentNdc = input.CurrentClip.xy / max(1e-7f, input.CurrentClip.w) - TerrainFrame.JitterNdc.xy;
    const float2 previousNdc = input.PreviousClip.xy / max(1e-7f, input.PreviousClip.w) - TerrainFrame.JitterNdc.zw;

    SceneGBufferOutput output;
    const float3 groundColor = TerrainColor(elevation, slope);
    const float3 landColor = water ? groundColor : ApplyBasalt(groundColor, input.Face, input.FaceXy, elevation);
    float3 baseColor = ApplyOverlay(landColor, input.Face, input.FaceXy, water);

    if (TerrainFrame.Counts.y != 0u)
    {
        baseColor *= 1.5f * LevelTint(input.Level);
    }

    output.BaseColorFlags = EncodeBaseColor(baseColor, 0u);
    output.Normal = EncodeNormal(water ? up : normal);
    output.Material = float4(water ? 0.3f : 0.9f, 0.0f, 1.0f, 0.0f);
    output.Motion = (currentNdc - previousNdc) * float2(0.5f, -0.5f);
    output.ClassFlags = EncodeClassFlags(k_SceneClassStandard, 0u);
    output.Emissive = float4(0.0f, 0.0f, 0.0f, 0.0f);
    return output;
}
