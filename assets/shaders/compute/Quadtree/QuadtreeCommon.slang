
implementing Quadtree;

// Deinterleaving gets us from the bitmask, to the grid coordinates of the Morton code
// based on either masking out even or odd bits in DecodeQuadtreePosition
internal uint DeinterleaveWord(in uint x)
{
    x = (x | (x >> 1u)) & 0x33333333u;
    x = (x | (x >> 2u)) & 0x0F0F0F0Fu;
    x = (x | (x >> 4u)) & 0x00FF00FFu;
    x = (x | (x >> 8u)) & 0x0000FFFFu;
    return x;
}

// pos.xy = deinterleaved Morton code, pos.z = level
// first four bits store the level, leaving the other 28 for the for the code
// this gives us up to a 15 level quadree (including root)
internal uint DecodeQuadtreePosition(in uint key, out uint3 pos)
{
    pos.z = key & 0xFu;
    // mask out the odd bits, leaving only the even bits for the x coordinate
    pos.x = DeinterleaveWord((key >> 4u) & 0x05555555u);
    // mask out the even bits, leaving only the odd bits for the y coordinate (by shifting+1 more)
    pos.y = DeinterleaveWord((key >> 5u) & 0x05555555u);
    return key >> 4u;
}

internal void QuadtreeChildrenFromKey(in uint key, out uint4 child_nodes)
{
    key = (++key & 0xF) | ((key & ~0xF) << 2u);
    child_nodes.x = key;
    child_nodes.y = key | 0x10u;
    child_nodes.z = key | 0x20u;
    child_nodes.w = key | 0x30u;
}

internal uint QuadtreeParentFromKey(in uint key)
{
    return ((--key & 0xF) | ((key >> 2u) & 0x3FFFFFF0u));
}

// Only the upper left child writes data when merging back into the parent node
internal bool NodeIsUpperLeft(in uint key)
{
    return (key & 0x30u) == 0u;
}

internal bool NodeSubdivides(float2 minXz, float scale, uint level)
{
    if (level >= QuadtreeParams.MaxLevel)
    {
        return false;
    }
    const float3 nodeCenter3D = float3(minXz.x + 0.5f * scale, 0.0f, minXz.y + 0.5f * scale);
    const float distanceToNode = max(0.0f, length(QuadtreeParams.CameraPosition.xyz - nodeCenter3D) - 0.70710678f * scale);
    const float lodRange = scale * QuadtreeParams.LodDistanceScale;
    return distanceToNode < lodRange;
}

internal bool IsNodeCulled(in float2 minXz, in float scale)
{
    const float2 maxXz = minXz + scale;
    const float2 nearXz = clamp(QuadtreeParams.CameraPosition.xz, minXz, maxXz) - QuadtreeParams.CameraPosition.xz;
    const float2 farXz = max(abs(minXz - QuadtreeParams.CameraPosition.xz), abs(maxXz - QuadtreeParams.CameraPosition.xz));
    const float minCurveDrop = -0.5f * dot(farXz, farXz) * QuadtreeParams.InvPlanetRadius;
    const float maxCurveDrop = -0.5f * dot(nearXz, nearXz) * QuadtreeParams.InvPlanetRadius;
    const float3 minPoint = float3(minXz.x, minCurveDrop - QuadtreeParams.MaxWaveHeight, minXz.y);
    const float3 maxPoint = float3(maxXz.x, maxCurveDrop + QuadtreeParams.MaxWaveHeight, maxXz.y);

    const float3 center = (minPoint + maxPoint) * 0.5f.xxx;
    const float3 extents = (maxPoint - minPoint) * 0.5f.xxx;
    [unroll]
    for (int i = 0; i < 6; ++i)
    {
        const float4 plane = QuadtreeParams.FrustumPlanes[i];
        // distance from center of aabb to plane
        const float distance = dot(plane.xyz, center) + plane.w;
        // projected radius of the AABB onto the plane normal
        const float radius = dot(extents, abs(plane.xyz));
        // if center is further behind the plane than the radius, cull
        if (distance + radius < 0.0f)
        {
            return true;
        }
    }
    
    return false;
}

// Hidden bit of global state: this writes NodeCounts
internal void EmitSelectedPatch(uint2 gridPos, float2 rootOrigin, float2 minXz, float nodeScale, uint level)
{
    // todo-asap: remove this, precompute
    float morphStart = 1e30f;
    float invMorphRange = 0.0f;
    if (level > 0u)
    {
        const float parentScale = nodeScale * 2.0f;
        const float lodRange = nodeScale * QuadtreeParams.LodDistanceScale;
        const float parentLodRange = parentScale * QuadtreeParams.LodDistanceScale;
        morphStart = lerp(lodRange, parentLodRange, QuadtreeParams.MorphStartRatio);
        const float morphEnd = parentLodRange;
        invMorphRange = 1.0f / max(morphEnd - morphStart, 1e-4f);
    }

    // todo-ship: add skirts and make this more efficient, to cover cases where fft ocean patches
    // still can diverge enough to make regular CDLOD not work as intended.
    uint edgeMask = 0u;
    if (level > 0u)
    {
        const uint parentLevel = level - 1u;
        const uint2 parentPos = gridPos >> 1u;
        const float parentScale = nodeScale * 2.0f;

        if ((gridPos.x & 1u) == 0u && parentPos.x > 0u)
        {
            const int2 nParent = int2(int(parentPos.x) - 1, int(parentPos.y));
            const float2 nMinXz = rootOrigin + float2(nParent) * parentScale;
            if (!NodeSubdivides(nMinXz, parentScale, parentLevel))
            {
                edgeMask |= 1u;
            }
        }

        if ((gridPos.x & 1u) == 1u && (parentPos.x + 1u) < (1u << parentLevel))
        {
            const int2 nParent = int2(int(parentPos.x) + 1, int(parentPos.y));
            const float2 nMinXz = rootOrigin + float2(nParent) * parentScale;
            if (!NodeSubdivides(nMinXz, parentScale, parentLevel))
            {
                edgeMask |= 2u;
            }
        }

        if ((gridPos.y & 1u) == 0u && parentPos.y > 0u)
        {
            const int2 nParent = int2(int(parentPos.x), int(parentPos.y) - 1);
            const float2 nMinXz = rootOrigin + float2(nParent) * parentScale;
            if (!NodeSubdivides(nMinXz, parentScale, parentLevel))
            {
                edgeMask |= 4u;
            }
        }

        if ((gridPos.y & 1u) == 1u && (parentPos.y + 1u) < (1u << parentLevel))
        {
            const int2 nParent = int2(int(parentPos.x), int(parentPos.y) + 1);
            const float2 nMinXz = rootOrigin + float2(nParent) * parentScale;
            if (!NodeSubdivides(nMinXz, parentScale, parentLevel))
            {
                edgeMask |= 8u;
            }
        }
    }

    uint patchIdx;
    if (QUADTREE_USE_WAVE_OPS && QUADTREE_WAVE_SIZE > 0u)
    {
        const uint waveCount = WaveActiveCountBits(true);
        const uint laneOffset = WavePrefixCountBits(true);
        uint waveBase = 0u;
        if (WaveIsFirstLane())
        {
            InterlockedAdd(NodeCounts[0], waveCount, waveBase);
        }
        waveBase = WaveReadLaneFirst(waveBase);
        patchIdx = waveBase + laneOffset;
    }
    else
    {
        InterlockedAdd(NodeCounts[0], 1u, patchIdx);
    }

    if (patchIdx < QuadtreeParams.MaxSelectedPatches)
    {
        OceanCdlodPatch patch;
        patch.WorldOriginXz = minXz;
        patch.PatchScale = nodeScale;
        patch.LodAndEdgeMask = (level & 0xFu) | ((edgeMask & 0xFu) << 4u);
        patch.MorphStart = morphStart;
        patch.InvMorphRange = invMorphRange;
        patch.Padding = float2(0.0f, 0.0f);

        SelectedPatches.Store(patchIdx, patch);
    }
}