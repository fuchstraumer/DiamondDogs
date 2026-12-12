implementing OceanRender;

static const uint OCEAN_FINE_PATCH_QUADS = 64u;
static const uint OCEAN_COARSE_PATCH_QUADS = 16u;
static const uint OCEAN_FINE_TILE_QUADS = 8u;
static const uint OCEAN_COARSE_TILE_QUADS = 4u;
static const uint OCEAN_FINE_TILE_VERTS_PER_DIM = 9u;
static const uint OCEAN_COARSE_TILE_VERTS_PER_DIM = 5u;
static const uint OCEAN_MESHLET_FINE_VERTS = 81u;
static const uint OCEAN_MESHLET_FINE_PRIMS = 128u;
static const uint OCEAN_MESHLET_COARSE_VERTS = 25u;
static const uint OCEAN_MESHLET_COARSE_PRIMS = 32u;
static const float INV_OCEAN_FINE_TILES_PER_DIM = 1.0f / float(OCEAN_FINE_TILE_QUADS);
static const float INV_OCEAN_COARSE_TILES_PER_DIM = 1.0f / float(OCEAN_COARSE_TILE_QUADS);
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
    public float QuadSize : QUAD_SIZE;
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

    const float invResolution = 1.0f / float(OCEAN_FINE_PATCH_QUADS);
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
            ((edgeMask & COARSE_EDGE_POS_X) != 0u && (gridCoord.x >= (OCEAN_FINE_PATCH_QUADS))))
        {
            morphWeight.y = 1.0f;
        }

        if (((edgeMask & COARSE_EDGE_NEG_Z) != 0u && (gridCoord.y == 0u)) ||
            ((edgeMask & COARSE_EDGE_POS_Z) != 0u && (gridCoord.y >= (OCEAN_FINE_PATCH_QUADS))))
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

// xyz: the cascade's displacement in meters, w: its Jacobian deviation (J - 1). Both carry the distance fade
float4 SampleCascade(in uint cascade, in float2 surfaceXZ, in float quadSize, in float viewDistance)
{
    const float weight = CascadeDistanceWeight(cascade, viewDistance);

    if (weight > 0.0f)
    {
        const float3 uvw = float3(CascadeUv(surfaceXZ, cascade), float(cascade));
        const float lod = CascadeLod(cascade, quadSize);
        const float4 sampled = Displacement.SampleLevel(OceanSampler, uvw, lod);
        const float2 horizontal = CascadeToWorld(sampled.xz, cascade);
        return float4(horizontal.x, sampled.y, horizontal.y, sampled.w - 1.0f) * weight;
    }

    return float4(0.0f, 0.0f, 0.0f, 0.0f);
}

// The amplitude gain of the two finest cascades on the coarse waves' crests: the shading's crest/trough modulation
// scales their slope variance by 1 + M (1 - J), clamped, so the amplitude takes its square root. The vertex reads the
// coarse compression from the displacement's Jacobian, which it fetches anyway
float CrestAmplitudeGain(in float coarse_jacobian_deviation)
{
    if (Frame.UseCrestModulation == 0u)
    {
        return 1.0f;
    }

    const float varianceGain = clamp(1.0f - Frame.CrestModulationStrength * coarse_jacobian_deviation, 0.15f, 3.5f);
    return sqrt(varianceGain);
}

OceanSurfaceVaryings EvaluateOceanSurfaceVertex(in float2 surfaceXZ, in float quadSize, in uint activeCascadeMask)
{
    static const float k_VertMaskWeights[5] = { 0.0f, 0.30f, 0.45f, 0.85f, 0.95f };
    const float curvatureDrop = PlanetCurvatureDrop(surfaceXZ);
    const float3 undisplacedWorldPos = float3(surfaceXZ.x, -curvatureDrop, surfaceXZ.y);
    const float viewDistance = length(undisplacedWorldPos - View.CameraPositionTime.xyz);

    const float seaStateEnergy = SeaStateEnergy(surfaceXZ);
    const float firstAmplitude = sqrt(CascadeSeaStateEnergy(0u, seaStateEnergy, viewDistance));
    const float4 first = SampleCascade(0u, surfaceXZ, quadSize, viewDistance) * firstAmplitude;
    float3 displacement = first.xyz;
    // the coarse cascades run first, so their compression is known before the fine ones are scaled by it
    float coarseJacobianDeviation = first.w;

    [unroll]
    for (uint cascade = 1u; cascade < OCEAN_CASCADE_COUNT; ++cascade)
    {
        // a cascade past its fade adds nothing, and the ones after it are finer and faded too
        if ((activeCascadeMask & (1u << (cascade - 1u))) == 0u)
        {
            continue;
        }

        const float cascadeEnergy = CascadeSeaStateEnergy(cascade, seaStateEnergy, viewDistance);
        const float amplitude = lerp(1.0f, sqrt(max(cascadeEnergy, 0.0f)), k_VertMaskWeights[cascade]);
        const float4 sampled = SampleCascade(cascade, surfaceXZ, quadSize, viewDistance) * amplitude;

        if (cascade + 2u >= OCEAN_CASCADE_COUNT)
        {
            displacement += sampled.xyz * CrestAmplitudeGain(coarseJacobianDeviation);
        }
        else
        {
            displacement += sampled.xyz;
            coarseJacobianDeviation += sampled.w;
        }
    }

    const float3 worldPosition = undisplacedWorldPos + displacement;
    OceanSurfaceVaryings result = {};
    result.Position = WorldToClip(worldPosition);
    result.SurfaceXZ = surfaceXZ;
    result.Displacement = displacement;
    result.QuadSize = quadSize;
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
        const uint2 iCoord = uint2(round(patchVertex.GridUv * float(OCEAN_FINE_PATCH_QUADS)));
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

    return EvaluateOceanSurfaceVertex(surfaceXZ, quadSize, 0xFu);
}

public struct OceanAmplificationPayload
{
    float2 WorldOriginXz;
    float PatchScale;
    // level in bits 0...3, edge mask in bits 4...7, activeCascadeMask in bits 8...11
    uint LodAndEdgeMask;
    // bit i = (tile (i & 7, i >> 3)) is visible
    uint2 VisibleTileMask;
    uint2 FineTileMask; // 1 = 8x8 quads, 0 = 4x4 quads
};

public struct OceanMeshletPrimitive
{
    bool Cull : SV_CullPrimitive;
};

groupshared OceanAmplificationPayload s_Data;
groupshared uint2 s_TileMask;
groupshared uint2 s_FineMask;
groupshared uint s_MinDistBits;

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

struct TileTestData
{
    float2 TileMinXz;
    float2 TileMaxXz;
    float MinDist;
    bool IsVisible;
    bool IsFine;
};

TileTestData TestTile(in uint tileX,
                      in uint tileY,
                      uniform OceanCdlodPatch patch)
{
    TileTestData testResult;
    const float tileScale = patch.PatchScale * INV_OCEAN_FINE_TILES_PER_DIM;
    testResult.TileMinXz = patch.WorldOriginXz + float2(tileX, tileY) * tileScale;
    testResult.TileMaxXz = testResult.TileMinXz + tileScale;
    testResult.IsVisible = IsTileVisible(testResult.TileMinXz, testResult.TileMaxXz);
    
    testResult.MinDist = testResult.IsVisible ?
                         MinDistanceToBox(testResult.TileMinXz, testResult.TileMaxXz, View.CameraPositionTime.xyz) :
                         3.4e38f;
    // Coarse only where the CDLOD morph is complete over the whole tile: there every odd vertex already sits on an
    // even one, so the 4x4 mesh is the same geometry as the 8x8, and patch and tile edges still match.
    // The distance is the one ComputeCdlodSurfaceXZ morphs by: the flat y = 0 plane, no curvature drop.
    const uint level = patch.LodAndEdgeMask & 0xFu;
    const float3 cameraPos = View.CameraPositionTime.xyz;
    const float2 nearestXz = clamp(cameraPos.xz, testResult.TileMinXz, testResult.TileMaxXz);
    const float flatMinDist = length(float3(nearestXz.x - cameraPos.x, cameraPos.y, nearestXz.y - cameraPos.z));
    const float morphEnd = patch.PatchScale * (Frame.MorphStartPerScale + (1.0f / Frame.InvMorphRangePerScale));
    const bool morphComplete = (level != 0u) && (flatMinDist >= morphEnd);

    testResult.IsFine = !morphComplete;
    return testResult;
}

float MinDistanceToBox(in float2 boxMinXz, in float2 boxMaxXz, in float3 cameraPos)
{
    const float2 clampedXz = clamp(cameraPos.xz, boxMinXz, boxMaxXz);
    const float2 nearDelta = abs(clampedXz - cameraPos.xz);
    const float2 farDelta = max(abs(boxMinXz - cameraPos.xz),
                                abs(boxMaxXz - cameraPos.xz));

    // planetary curvature drop is monotonic with horizontal distance
    const float minY = -PlanetCurvatureDropAtOffset(farDelta);
    const float maxY = -PlanetCurvatureDropAtOffset(nearDelta);
    const float clampedY = clamp(cameraPos.y, minY, maxY);
    
    const float3 delta = float3(nearDelta.x, clampedY - cameraPos.y, nearDelta.y);
    return length(delta);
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

    float2 tileMinXz0, tileMaxXz0;
    float2 tileMinXz1, tileMaxXz1;
    const float distanceMax = 3.4e38f;

    TileTestData test0 = TestTile(tileX0, tileY0, patch);
    TileTestData test1 = TestTile(tileX1, tileY1, patch);
    const float threadMinDist = min(test0.MinDist, test1.MinDist);

    // build mask of active tiles - using ballot if we can! 
    // super efficient and very densely packed
    uint2 mask = uint2(0u, 0u);
    uint2 fineMask = uint2(0u, 0u);
    float minPatchDistance = 3.4e38f;
    if (OCEAN_USE_WAVE_OPS && (WaveGetLaneCount() >= 32u))
    {
        // .x because ballot returns uint4, and we are only checking first 32 lanes of the wave
        mask.x = WaveActiveBallot(test0.IsVisible).x;
        mask.y = WaveActiveBallot(test1.IsVisible).x;
        fineMask.x = WaveActiveBallot(test0.IsFine).x;
        fineMask.y = WaveActiveBallot(test1.IsFine).x;
        minPatchDistance = WaveActiveMin(threadMinDist);
    }
    else
    {
        // fallback path: check threadIdx, use interlockeds
        if (threadIdx == 0u)
        {
            s_TileMask = 0u.xx;
            s_FineMask = 0u.xx;
            s_MinDistBits = asuint(3.4e38f);
        }

        GroupMemoryBarrierWithGroupSync();

        if (test0.IsVisible)
        {
            InterlockedOr(s_TileMask.x, 1u << threadIdx);
        }

        if (test0.IsFine)
        {
            InterlockedOr(s_FineMask.x, 1u << threadIdx);
        }

        if (test1.IsVisible)
        {
            InterlockedOr(s_TileMask.y, 1u << threadIdx);
        }

        if (test1.IsFine)
        {
            InterlockedOr(s_FineMask.y, 1u << threadIdx);
        }

        InterlockedMin(s_MinDistBits, asuint(threadMinDist));

        GroupMemoryBarrierWithGroupSync();

        mask = s_TileMask;
        fineMask = s_FineMask;
        minPatchDistance = asfloat(s_MinDistBits);
    }

    if (threadIdx == 0u)
    {
        s_Data.WorldOriginXz = patch.WorldOriginXz;
        s_Data.PatchScale = patch.PatchScale;
        s_Data.VisibleTileMask = mask;
        s_Data.FineTileMask = fineMask;

        uint activeCascadeMask = 0u;
        [unroll]
        for (uint cascade = 1u; cascade < OCEAN_CASCADE_COUNT; ++cascade)
        {
            const float fadeStart = View.LodParameters.x * ViewLengthScale(cascade);
            if ((ViewCascadeWeight(cascade) > 0.0f) && (minPatchDistance < 2.0f * fadeStart))
            {
                activeCascadeMask |= (1u << (cascade - 1u));
            }
        }

        s_Data.LodAndEdgeMask = (patch.LodAndEdgeMask & 0xFFu) | ((activeCascadeMask & 0xFu) << 8u);
    }

    // every thread passes s_Data to DispatchMesh, so thread 0's writes must be visible first
    // not required in experiments (at least on nvidia), but this ensures correctness across all hardware
    GroupMemoryBarrierWithGroupSync();

    const uint visibleTileCount = countbits(mask.x) + countbits(mask.y);
    DispatchMesh(visibleTileCount, 1u, 1u, s_Data);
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

bool IsTileFineInPayload(in uint2 fineMask, in uint tileX, in uint tileY)
{
    const uint tileIndex = (tileY << 3u) | tileX;
    return (fineMask[tileIndex >> 5u] & (1u << (tileIndex & 31u))) != 0u;
}

uint BuildTileCoarseNeighborMask(in uint2 fineMask, in uint tileX, in uint tileY)
{
    // check four neighbors (negX, posX, negY, posY) to see if they are fine
    uint neighborMask = 0u;

    if ((tileX > 0u) && !IsTileFineInPayload(fineMask, tileX - 1u, tileY))
    {
        neighborMask |= COARSE_EDGE_NEG_X;
    }

    if ((tileX < 7u) && !IsTileFineInPayload(fineMask, tileX + 1u, tileY))
    {
        neighborMask |= COARSE_EDGE_POS_X;
    }

    if ((tileY > 0u) && !IsTileFineInPayload(fineMask, tileX, tileY - 1u))
    {
        neighborMask |= COARSE_EDGE_NEG_Z;
    }

    if ((tileY < 7u) && !IsTileFineInPayload(fineMask, tileX, tileY + 1u))
    {
        neighborMask |= COARSE_EDGE_POS_Z;
    }

    return neighborMask;
}

// Snaps odd vertex coordinates on coarse-flagged patch borders down to even coords!
// returns the local 0...80 meshlet vidx
uint StitchedLocalVertexIndex(in uint2 localCoord,
                              in uint2 tileOrigin,
                              in uint edgeMask,
                              in uint tileNeighborMask)
{
    const uint2 globalCoord = tileOrigin + localCoord;
    uint2 local = localCoord;

    const bool snapPatchX =
        (((edgeMask & COARSE_EDGE_NEG_X) != 0u) && (globalCoord.x == 0u)) ||
        (((edgeMask & COARSE_EDGE_POS_X) != 0u) && (globalCoord.x == OCEAN_FINE_PATCH_QUADS));
    const bool snapTileX =
        (((tileNeighborMask & COARSE_EDGE_NEG_X) != 0u) && (localCoord.x == 0u)) ||
        (((tileNeighborMask & COARSE_EDGE_POS_X) != 0u) && (localCoord.x == OCEAN_FINE_TILE_QUADS));

    if (snapPatchX || snapTileX)
    {
        local.y &= ~1u;
    }

    const bool snapPatchZ =
        (((edgeMask & COARSE_EDGE_NEG_Z) != 0u) && (globalCoord.y == 0u)) ||
        (((edgeMask & COARSE_EDGE_POS_Z) != 0u) && (globalCoord.y == OCEAN_FINE_PATCH_QUADS));
    const bool snapTileZ =
        (((tileNeighborMask & COARSE_EDGE_NEG_Z) != 0u) && (localCoord.y == 0u)) ||
        (((tileNeighborMask & COARSE_EDGE_POS_Z) != 0u) && (localCoord.y == OCEAN_FINE_TILE_QUADS));

    if (snapPatchZ || snapTileZ)
    {
        local.x &= ~1u;
    }

    return local.y * OCEAN_FINE_TILE_VERTS_PER_DIM + local.x;
}


// 81 verts, 128 tris. may need to tweak this based on profiling.
[shader("mesh")][outputtopology("triangle")][numthreads(64,1,1)]
void OceanSurfaceMS(uint3 groupID : SV_GroupID,
                    uint3 groupThreadID : SV_GroupThreadID,
                    in payload OceanAmplificationPayload payload,
                    out vertices OceanSurfaceVaryings verts[OCEAN_MESHLET_FINE_VERTS],
                    out indices uint3 tris[OCEAN_MESHLET_FINE_PRIMS],
                    out primitives OceanMeshletPrimitive prims[OCEAN_MESHLET_FINE_PRIMS])
{

    const uint threadIdx = groupThreadID.x;
    const uint meshletIdx = groupID.x;

    // sorta messy bitwise test from above, but means that payload struct stays *dense* as hell
    const uint lowCount = countbits(payload.VisibleTileMask.x);
    const uint tileIndex = (meshletIdx < lowCount) ? 
                            NthSetBit32(payload.VisibleTileMask.x, meshletIdx) :
                            32u + NthSetBit32(payload.VisibleTileMask.y, meshletIdx - lowCount);
    const uint2 tileOrigin = uint2(tileIndex & 7u, tileIndex >> 3u) * OCEAN_FINE_TILE_QUADS;

    OceanCdlodPatch patch;
    patch.WorldOriginXz = payload.WorldOriginXz;
    patch.PatchScale = payload.PatchScale;
    patch.LodAndEdgeMask = payload.LodAndEdgeMask;

    const uint activeCascadeMask = (payload.LodAndEdgeMask >> 8u) & 0xFu;
    const uint fineWord = payload.FineTileMask[tileIndex >> 5u];
    const bool isFine = (fineWord & (1u << (tileIndex & 31u))) != 0u;

    const uint vertCount = isFine ? OCEAN_MESHLET_FINE_VERTS : OCEAN_MESHLET_COARSE_VERTS;
    const uint primCount = isFine ? OCEAN_MESHLET_FINE_PRIMS : OCEAN_MESHLET_COARSE_PRIMS;
    const uint vertsPerDim = isFine ? OCEAN_FINE_TILE_VERTS_PER_DIM : OCEAN_COARSE_TILE_VERTS_PER_DIM;
    const uint coordStep = isFine ? 1u : 2u;
    SetMeshOutputCounts(vertCount, primCount);

    // emit the 81 vertices first. threads 0...16 will fire off two, 17...63 will fire one each
    for (uint vIdx = threadIdx; vIdx < vertCount; vIdx += 64)
    {
        const uint localY = isFine ? ((vIdx * 57u) >> 9u) : ((vIdx * 205u) >> 10u);
        const uint localX = vIdx - (localY * vertsPerDim);
        const uint2 localCoord = uint2(localX, localY) * coordStep;
        const uint2 globalCoord = tileOrigin + localCoord;
        float quadSize = 1.0f;
        const float2 surfaceXZ = ComputeCdlodSurfaceXZ(patch, globalCoord, /*snapCoarseEdges=*/true, quadSize);
        verts[vIdx] = EvaluateOceanSurfaceVertex(surfaceXZ, quadSize, activeCascadeMask);
    }

    // now emit the tris
    if (threadIdx < (primCount >> 1u))
    {
        uint2 quad = 0u.xx;
        uint v00 = 0u;
        uint v10 = 0u;
        uint v01 = 0u;
        uint v11 = 0u;

        if (isFine)
        {
            quad = uint2(threadIdx & 7u, threadIdx >> 3u);
            const uint edgeMask = (payload.LodAndEdgeMask >> 4u) & 0xFu;
            const uint tileX = tileIndex & 7u;
            const uint tileY = tileIndex >> 3u;
            const uint tileNeighborMask = BuildTileCoarseNeighborMask(payload.FineTileMask, tileX, tileY);
            v00 = StitchedLocalVertexIndex(quad + 0.xx, tileOrigin, edgeMask, tileNeighborMask);
            v10 = StitchedLocalVertexIndex(quad + uint2(1, 0), tileOrigin, edgeMask, tileNeighborMask);
            v01 = StitchedLocalVertexIndex(quad + uint2(0, 1), tileOrigin, edgeMask, tileNeighborMask);
            v11 = StitchedLocalVertexIndex(quad + 1.xx, tileOrigin, edgeMask, tileNeighborMask);
        }
        else
        {
            quad = uint2(threadIdx & 3u, threadIdx >> 2u);
            const uint base = (quad.y * OCEAN_COARSE_TILE_VERTS_PER_DIM) + quad.x;
            v00 = base;
            v10 = base + 1u;
            v01 = base + OCEAN_COARSE_TILE_VERTS_PER_DIM;
            v11 = base + OCEAN_COARSE_TILE_VERTS_PER_DIM + 1u;
        }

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
}
