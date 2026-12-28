implementing OceanRender;

public static const uint OCEAN_FINE_PATCH_QUADS = 64u;
static const uint OCEAN_COARSE_PATCH_QUADS = 16u;
public static const uint COARSE_EDGE_NEG_X = 1u << 0u;
public static const uint COARSE_EDGE_POS_X = 1u << 1u;
public static const uint COARSE_EDGE_NEG_Z = 1u << 2u;
public static const uint COARSE_EDGE_POS_Z = 1u << 3u;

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

public float2 ComputeCdlodSurfaceXZ(OceanCdlodPatch patch,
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

public OceanSurfaceVaryings EvaluateOceanSurfaceVertex(in float2 surfaceXZ, in float quadSize, in uint activeCascadeMask)
{
    const float curvatureDrop = PlanetCurvatureDrop(surfaceXZ);
    const float3 undisplacedWorldPos = float3(surfaceXZ.x, -curvatureDrop, surfaceXZ.y);
    const float viewDistance = length(undisplacedWorldPos - View.CameraPositionTime.xyz);

    const SeaStateSample seaStateEnergy = SeaStateEnergy(surfaceXZ);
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
        // the same energy as the shading, so the geometry and its normals agree
        const float amplitude = sqrt(max(cascadeEnergy, 0.0f));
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
