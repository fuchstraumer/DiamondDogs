implementing OceanRender;

static const uint OCEAN_PATCH_QUADS = 64u;
static const uint OCEAN_TILE_QUADS = 8u;
static const uint OCEAN_TILE_VERTS_1D = 9u;
static const uint OCEAN_MESHLET_VERTS = 81u;
static const uint OCEAN_MESHLET_PRIMS = 128u;
static const uint OCEAN_TILES_PER_DIM = 8u;
static const uint OCEAN_TILES_TOTAL = 64u;
static const uint COARSE_EDGE_NEG_X = 1u << 0u;
static const uint COARSE_EDGE_POS_X = 1u << 1u;
static const uint COARSE_EDGE_NEG_Z = 1u << 2u;
static const uint COARSE_EDGE_POS_Z = 1u << 3u;

// todo-ship: we really need to compressed and reduce this. this is a silly
// amount of interpolators, especially for the mesh shader which will choke
// on payload capacity needs
public struct OceanSurfaceVaryings
{
    public float4 Position : SV_Position;
    // the undisplaced grid position: the textures are indexed by it, not by the displaced one
    public float2 SurfaceXZ : SURFACE_XZ;
    public float3 Displacement : DISPLACEMENT;
};

float PlanetCurvatureDrop(float2 surfaceXZ)
{
    const float2 relXz = surfaceXZ - View.CameraPositionTime.xz;
    return 0.50f * dot(relXz, relXz) / (Frame.PlanetRadius);
}

float2 ComputeCdlodSurfaceXZ(OceanCdlodPatch patch,
                             uint2 gridCoord,
                             bool snapCoarseEdges,
                             out float outQuadSize)
{
    const uint level = patch.LodAndEdgeMask & 0xFu;
    const uint edgeMask = (patch.LodAndEdgeMask >> 4u) & 0xFu;

    const float invResolution = 1.0f / float(OCEAN_PATCH_QUADS);
    const float2 unmorphedWorldXz =
        patch.WorldOriginXz + ((float2(gridCoord) * invResolution) * patch.PatchScale);
    
    // undisplaced distance matches the QuadtreeSubtreeCS split metric
    const float vertexDistance =
        length(float3(unmorphedWorldXz.x, 0.0f, unmorphedWorldXz.y) - View.CameraPositionTime.xyz);
    
    // todo: load this from a UBO based on `level`, instead of storing it per-patch
    float rawMorph;
    if (level == 0u)
    {
        rawMorph = 0.0f;
    }
    else
    {
        const float factor = vertexDistance - (patch.PatchScale * Frame.MorphStartPerScale);
        rawMorph = saturate((factor * Frame.InvMorphRangePerScale) / patch.PatchScale);
    }
    const float morphFactor = smoothstep(0.0f, 1.0f, rawMorph);

    const float2 morphOffset = float2(gridCoord & 1u.xx);
    float2 morphWeight = float2(morphFactor.xx);

    if (snapCoarseEdges)
    {
        if (((edgeMask & COARSE_EDGE_NEG_X) != 0u && (gridCoord.x == 0u)) ||
            ((edgeMask & COARSE_EDGE_POS_X) != 0u && (gridCoord.x >= (OCEAN_PATCH_QUADS))))
        {
            morphWeight.y = 1.0f;
        }

        if (((edgeMask & COARSE_EDGE_NEG_Z) != 0u && (gridCoord.y == 0u)) ||
            ((edgeMask & COARSE_EDGE_POS_Z) != 0u && (gridCoord.y >= (OCEAN_PATCH_QUADS))))
        {
            morphWeight.x = 1.0f;
        }
    }

    const float2 morphedGridCoord = float2(gridCoord) - morphOffset * morphWeight;
    const float2 surfaceXZ =
        patch.WorldOriginXz + (morphedGridCoord * invResolution) * patch.PatchScale;
    // continuous mip quadSize infdependent of patch.PatchScale/level eliminates border +
    // diagonal mip cracks
    const float curvatureDrop = PlanetCurvatureDrop(surfaceXZ);
    const float morphedDistance =
        length(float3(surfaceXZ.x, -curvatureDrop, surfaceXZ.y) - View.CameraPositionTime.xyz);
    outQuadSize = max(Frame.CdlodMinQuadSize, morphedDistance * Frame.CdlodQuadSizePerMeter);
    return surfaceXZ;
}

OceanSurfaceVaryings EvaluateOceanSurfaceVertex(in float2 surfaceXZ, in float quadSize)
{
    const float curvatureDrop = PlanetCurvatureDrop(surfaceXZ);
    const float3 undisplacedWorldPos = float3(surfaceXZ.x, -curvatureDrop, surfaceXZ.y);
    const float viewDistance = length(undisplacedWorldPos - View.CameraPositionTime.xyz);

    float3 displacement = float3(0.0f, 0.0f, 0.0f);
    [unroll]
    for (uint cascade = 0u; cascade < OCEAN_CASCADE_COUNT; ++cascade)
    {
        const float weight = CascadeDistanceWeight(cascade, viewDistance);
        // doesn't this become a dependent texture read? might be worth pipelining
        if (weight > 0.0f)
        {
            const float3 uvw = float3(CascadeUv(surfaceXZ, cascade), float(cascade));
            const float lod = CascadeLod(cascade, quadSize);
            const float3 sampled = Displacement.SampleLevel(OceanSampler, uvw, lod).xyz;
            const float2 horizontal = CascadeToWorld(sampled.xz, cascade);
            displacement += float3(horizontal.x, sampled.y, horizontal.y) * weight;
        }
    }

    const float3 worldPosition = undisplacedWorldPos + displacement;
    OceanSurfaceVaryings result = {};
    result.Position = WorldToClip(worldPosition);
    result.SurfaceXZ = surfaceXZ;
    result.Displacement = displacement;
    return result;
}

[shader("vertex")]
OceanSurfaceVaryings OceanSurfaceVS(
    uint vertexId : SV_VertexID,
    uint instanceId : SV_InstanceID,
    uniform OceanGridParameters Grid)
{
    float2 surfaceXZ = float2(0.0f);
    float quadSize = 1.0f;

    if (Frame.UseCdlod != 0u)
    {
        const OceanPatchVertex patchVertex = PatchVertices.Load(vertexId);
        const OceanCdlodPatch patch = SelectedPatches.Load(instanceId);
        const uint2 iCoord = uint2(round(patchVertex.GridUv * float(OCEAN_PATCH_QUADS)));
        surfaceXZ = ComputeCdlodSurfaceXZ(patch, iCoord, /*snapCoarseEdges=*/true, quadSize);
    }
    else
    {
        uint2 quad;
        const float2 corner = GridCorner(vertexId, Grid.Resolution, quad);
        uint2 vertex = quad + uint2(corner);
        const int2 tile = RingTile(Grid.Ring, instanceId);

        // on an edge that borders the coarser next ring, snap onto that ring's vertices: the triangles there collapse,
        // and the two rings share every edge vertex
        bool onOuterEdge = false;

        if (Grid.OuterResolution < Grid.Resolution)
        {
            const uint ratio = Grid.Resolution / Grid.OuterResolution;
            const int r = int(Grid.Ring);
            const bool onOuterX = (tile.x == r && vertex.x == Grid.Resolution) || (tile.x == -r && vertex.x == 0u);
            const bool onOuterZ = (tile.y == r && vertex.y == Grid.Resolution) || (tile.y == -r && vertex.y == 0u);
            onOuterEdge = onOuterX || onOuterZ;

            if (onOuterX)
            {
                vertex.y = (vertex.y / ratio) * ratio;
            }

            if (onOuterZ)
            {
                vertex.x = (vertex.x / ratio) * ratio;
            }
        }

        surfaceXZ = Grid.Origin + (float2(tile) + float2(vertex) / float(Grid.Resolution)) * Grid.Size;

        const uint lodResolution = onOuterEdge ? Grid.OuterResolution : Grid.Resolution;
        quadSize = Grid.Size / float(lodResolution);
    }

    return EvaluateOceanSurfaceVertex(surfaceXZ, quadSize);
}

public struct OceanAmplificationPayload
{
    float2 WorldOriginXz;
    float PatchScale;
    // level in bits 0...3, edge mask in bits 4...7
    uint LodAndEdgeMask;
    // bit i = (tile (i & 7, i >> 3)) is visible
    uint2 VisibleTileMask;
};

public struct OceanMeshletPrimitive
{
    bool Cull : SV_CullPrimitive;
};

groupshared OceanAmplificationPayload s_Data;
groupshared uint2 s_TileMask;

bool IsTileVisible(in float2 tileMinXz, in float2 tileMaxXz)
{
    const float2 minXz = tileMinXz - Frame.CdLodMaxHorizDisplacement.xx;
    const float2 maxXz = tileMaxXz + Frame.CdLodMaxHorizDisplacement.xx;
    
    const float2 camXz = View.CameraPositionTime.xz;
    const float2 clampedCamXz = clamp(camXz, minXz, maxXz);
    
    const float2 nearDelta = abs(clampedCamXz - camXz);
    const float minCurvatureDrop = PlanetCurvatureDropAtOffset(nearDelta);

    const float2 farDelta = max(abs(minXz - camXz), abs(maxXz - camXz));
    const float maxCurvatureDrop = PlanetCurvatureDropAtOffset(farDelta);

    // the drop lowers the surface: the nearest point is the highest, the farthest the lowest
    const float minY = -Frame.CdLodMaxHorizDisplacement - maxCurvatureDrop;
    const float maxY = Frame.CdLodMaxHorizDisplacement - minCurvatureDrop;

    const float3 center = float3(0.50f * (minXz.x + maxXz.x),
                                 0.50f * (minY + maxY),
                                 0.50f * (minXz.y + maxXz.y));
    const float3 extents = float3(0.50f * (maxXz.x - minXz.x),
                                  0.50f * (maxY - minY),
                                  0.50f * (maxXz.y - minXz.y));

    [unroll]
    for (uint i = 0u; i < 6u; ++i)
    {
        const float4 plane = View.FrustumPlanes[i];
        const float dist = dot(plane.xyz, center) + dot(abs(plane.xyz), extents) + plane.w;
        if (dist < 0.0f)
        {
            return false;
        }
    }
    
    return true;
}

bool TestTile(in uint tileX, in uint tileY, in OceanCdlodPatch patch)
{
    const float tileScale = patch.PatchScale * (1.0f / float(OCEAN_TILES_PER_DIM));
    const float2 tileMinXz = patch.WorldOriginXz + float2(tileX, tileY) * tileScale;
    const float2 tileMaxXz = tileMinXz + tileScale;
    return IsTileVisible(tileMinXz, tileMaxXz);
}

// Each thread will process two tiles
[shader("amplification")][numthreads(32, 1, 1)]
void OceanSurfaceAmplification(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID)
{
    const uint threadIdx = groupThreadID.x;
    const OceanCdlodPatch patch = SelectedPatches.Load(groupID.x);

    const uint tileX0 = threadIdx & 7u;
    const uint tileY0 = threadIdx >> 3u;
    const uint tileX1 = tileX0;
    const uint tileY1 = tileY0 + 4u;

    bool visible0 = TestTile(tileX0, tileY0, patch);
    bool visible1 = TestTile(tileX1, tileY1, patch);

    // build mask of active tiles - using ballot if we can! 
    // super efficient and very densely packed
    uint2 mask = uint2(0u, 0u);
    if (OCEAN_USE_WAVE_OPS && (WaveGetLaneCount() >= 32u))
    {
        // .x because ballot returns uint4, and we are only checking first 32 lanes of the wave
        mask.x = WaveActiveBallot(visible0).x;
        mask.y = WaveActiveBallot(visible1).x;
    }
    else
    {
        // fallback path: check threadIdx, use interlockeds
        if (threadIdx == 0u)
        {
            s_TileMask = 0u.xx;
        }

        GroupMemoryBarrierWithGroupSync();

        if (visible0)
        {
            InterlockedOr(s_TileMask.x, 1u << threadIdx);
        }

        if (visible1)
        {
            InterlockedOr(s_TileMask.y, 1u << threadIdx);
        }

        GroupMemoryBarrierWithGroupSync();

        mask = s_TileMask;
    }

    if (threadIdx == 0u)
    {
        s_Data.WorldOriginXz = patch.WorldOriginXz;
        s_Data.PatchScale = patch.PatchScale;
        s_Data.LodAndEdgeMask = patch.LodAndEdgeMask;
        s_Data.VisibleTileMask = mask;
    }

    // every thread passes s_Data to DispatchMesh, so thread 0's writes must be visible first
    // not required in experiments (at least on nvidia), but this ensures correctness across all hardware
    GroupMemoryBarrierWithGroupSync();

    const uint visibleTileCount = countbits(mask.x) + countbits(mask.y);
    DispatchMesh(visibleTileCount, 1u, 1u, s_Data);
}

// Snaps odd vertex coordinates on coarse-flagged patch borders down to even coords!
// returns the local 0...80 meshlet vidx
uint StitchedLocalVertexIndex(uint2 localCoord, uint2 tileOrigin, uint edgeMask)
{
    uint2 globalCoord = tileOrigin + localCoord;
    uint2 local = localCoord;

    if (((edgeMask & COARSE_EDGE_NEG_X) != 0u) && (globalCoord.x == 0u) ||
        ((edgeMask & COARSE_EDGE_POS_X) != 0u) && (globalCoord.x == OCEAN_PATCH_QUADS))
    {
        local.y &= ~1u; // snap down to even coordinate
    }

    if (((edgeMask & COARSE_EDGE_NEG_Z) != 0u) && (globalCoord.y == 0u) ||
        ((edgeMask & COARSE_EDGE_POS_Z) != 0u) && (globalCoord.y == OCEAN_PATCH_QUADS))
    {
        local.x &= ~1u; // snap down to even coordinate
    }

    return local.y * OCEAN_TILE_VERTS_1D + local.x;
}

uint NthSetBit32(in uint mask_in, in uint k_in)
{
    uint mask = mask_in;
    uint k = k_in;
    uint bit = 0u;
    uint setBits = countbits(mask & 0x0000FFFFu);
    if (k >= setBits)
    {
        k -= setBits;
        mask >>= 16u;
        bit += 16u;
    }

    setBits = countbits(mask & 0x00FFu);
    if (k >= setBits)
    {
        k -= setBits;
        mask >>= 8u;
        bit += 8u;
    }

    setBits = countbits(mask & 0x000Fu);
    if (k >= setBits)
    {
        k -= setBits;
        mask >>= 4u;
        bit += 4u;
    }

    setBits = countbits(mask & 0x0003u);
    if (k >= setBits)
    {
        k -= setBits;
        mask >>= 2u;
        bit += 2u;
    }

    setBits = countbits(mask & 0x0001u);
    if (k >= setBits)
    {
        k -= setBits;
        mask >>= 1u;
        bit += 1u;
    }

    return bit;
}

// 81 verts, 128 tris. may need to tweak this based on profiling.
[shader("mesh")][outputtopology("triangle")][numthreads(64,1,1)]
void OceanSurfaceMS(uint3 groupID : SV_GroupID,
                    uint3 groupThreadID : SV_GroupThreadID,
                    in payload OceanAmplificationPayload payload,
                    out vertices OceanSurfaceVaryings verts[OCEAN_MESHLET_VERTS],
                    out indices uint3 tris[OCEAN_MESHLET_PRIMS],
                    out primitives OceanMeshletPrimitive prims[OCEAN_MESHLET_PRIMS])
{
    SetMeshOutputCounts(OCEAN_MESHLET_VERTS, OCEAN_MESHLET_PRIMS);

    const uint threadIdx = groupThreadID.x;
    const uint meshletIdx = groupID.x;

    // sorta messy bitwise test from above, but means that payload struct stays *dense* as hell
    const uint lowCount = countbits(payload.VisibleTileMask.x);
    const uint tileIndex = (meshletIdx < lowCount) ? 
                            NthSetBit32(payload.VisibleTileMask.x, meshletIdx) :
                            32u + NthSetBit32(payload.VisibleTileMask.y, meshletIdx - lowCount);
    const uint2 tileOrigin = uint2(tileIndex & 7u, tileIndex >> 3u) * OCEAN_TILE_QUADS;

    OceanCdlodPatch patch;
    patch.WorldOriginXz = payload.WorldOriginXz;
    patch.PatchScale = payload.PatchScale;
    patch.LodAndEdgeMask = payload.LodAndEdgeMask;

    // emit the 81 vertices first. threads 0...16 will fire off two, 17...63 will fire one each
    for (uint vIdx = threadIdx; vIdx < OCEAN_MESHLET_VERTS; vIdx += 64)
    {
        // todo-ship: this division may be expensive. could we optimize it with a specific shortcut/mask/shift?
        // prob not because ocean_tile_verts is power of THREE (sob)
        const uint2 localCoord = uint2(vIdx % OCEAN_TILE_VERTS_1D, vIdx / OCEAN_TILE_VERTS_1D);
        const uint2 globalCoord = tileOrigin + localCoord;
        float quadSize = 1.0f;
        const float2 surfaceXZ = ComputeCdlodSurfaceXZ(patch, globalCoord, /*snapCoarseEdges=*/true, quadSize);
        verts[vIdx] = EvaluateOceanSurfaceVertex(surfaceXZ, quadSize);
    }

    // now emit the tris
    const uint2 quad = uint2(threadIdx & 7u, threadIdx >> 3u);
    const uint edgeMask = (payload.LodAndEdgeMask >> 4u) & 0xFu;
    const uint v00 = StitchedLocalVertexIndex(quad + 0.xx, tileOrigin, edgeMask);
    const uint v10 = StitchedLocalVertexIndex(quad + uint2(1, 0), tileOrigin, edgeMask);
    const uint v01 = StitchedLocalVertexIndex(quad + uint2(0, 1), tileOrigin, edgeMask);
    const uint v11 = StitchedLocalVertexIndex(quad + 1.xx, tileOrigin, edgeMask);

    // using checkboard diagonals should guarantee watertight 3-tri fans on all edges and corners
    // winding below produces +Y geometric normals. do we nee dto swap yz for our front-face? idts
    uint3 tri0;
    uint3 tri1;
    if (((quad.x ^ quad.y) & 1u) == 0u)
    {
        tri0 = uint3(v00, v01, v11);
        tri1 = uint3(v00, v11, v10);
    }
    else
    {
        tri0 = uint3(v00, v01, v10);
        tri1 = uint3(v10, v01, v11);
    }

    const uint prim0 = threadIdx * 2u;
    const uint prim1 = prim0 + 1u;

    tris[prim0] = tri0;
    tris[prim1] = tri1;
    // Cull triangles collapsed by coarse-edge stitching so the rasterizer drops them immediately.
    prims[prim0].Cull = (tri0.x == tri0.y) || (tri0.y == tri0.z) || (tri0.z == tri0.x);
    prims[prim1].Cull = (tri1.x == tri1.y) || (tri1.y == tri1.z) || (tri1.z == tri1.x);
}
