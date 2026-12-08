implementing Quadtree;
__include QuadtreeBindings;
__include QuadtreeCommon;

[shader("compute")]
[numthreads(64, 1, 1)]
void QuadtreeUpdateCS(
    uniform QuadtreePushConstants PushParams,
    uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint level = PushParams.CurrentLevel;
    const uint threadIdx = dispatchThreadId.x;
    const uint nodeCount = NodeCounts[1u + level];
    if (threadIdx >= nodeCount)
    {
        return;
    }

    const uint key = PrevNodes[threadIdx];
    uint3 pos;
    DecodeQuadtreePosition(key, pos);

    const float nodeScale = QuadtreeParams.WorldExtent / float(1u << level);
    const float2 rootOrigin = QuadtreeParams.RootCenter - 0.5f * QuadtreeParams.WorldExtent;
    const float2 minXz = rootOrigin + float2(pos.xy) * nodeScale;
    const float2 maxXz = minXz + nodeScale;

    bool culled = IsNodeCulled(minXz, nodeScale);

    if (culled)
    {
        return;
    }

    const bool shouldSubdivide = NodeSubdivides(minXz, nodeScale, level);

    if (shouldSubdivide)
    {
        uint4 children;
        QuadtreeChildrenFromKey(key, children);
        uint writeIdx;
        if (QUADTREE_USE_WAVE_OPS && QUADTREE_WAVE_SIZE > 0u)
        {
            const uint waveCount = WaveActiveCountBits(true);
            const uint laneOffset = WavePrefixCountBits(true);
            uint waveBase = 0u;
            if (WaveIsFirstLane())
            {
                InterlockedAdd(NodeCounts[2u + level], waveCount * 4u, waveBase);
            }
            waveBase = WaveReadLaneFirst(waveBase);
            writeIdx = waveBase + laneOffset * 4u;
        }
        else
        {
            InterlockedAdd(NodeCounts[2u + level], 4u, writeIdx);
        }

        if (writeIdx + 3u < QuadtreeParams.MaxNodes)
        {
            CurrNodes[writeIdx + 0u] = children.x;
            CurrNodes[writeIdx + 1u] = children.y;
            CurrNodes[writeIdx + 2u] = children.z;
            CurrNodes[writeIdx + 3u] = children.w;
        }
    }
    else
    {
        EmitSelectedPatch(pos.xy, rootOrigin, minXz, nodeScale, level);
    }
}

[shader("compute")]
[numthreads(16, 1, 1)]
void QuadtreeBuildIndirectArgsCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (dispatchThreadId.x != 0u)
    {
        return;
    }

    const uint patchCount = min(NodeCounts[0], QuadtreeParams.MaxSelectedPatches);

    
    if (!QUADTREE_USE_MESH_SHADERS)
    {
        // VkDrawIndexedIndirectCommand:
        // indexCount = 64 * 64 * 6 = 24576
        // instanceCount = patchCount
        // firstIndex = 0
        // vertexOffset = 0
        // firstInstance = 0
        IndirectDrawIndexedArgs[0] = {}; // slang requires zero-initialization for default ctor
        IndirectDrawIndexedArgs[0].IndexCount = 64u * 64u * 6u;
        IndirectDrawIndexedArgs[0].InstanceCount = patchCount;
    }
    else
    {
        // VkDrawMeshTasksIndirectCommandEXT
        // GroupCountX, GroupCountY, GroupCountZ
        // Effectively just an indirect compute dispatch. Task shader will fill out grid based
        // on
        IndirectTaskArgs[0].GroupCountX = patchCount;
        IndirectTaskArgs[0].GroupCountY = 1u;
        IndirectTaskArgs[0].GroupCountZ = 1u;
    }

    // Reset counters for the next dispatch:
    // patchCount = 0
    // nodeCount = 1 (seed root node)
    // child counts for level 1..31 = 0
    NodeCounts[0] = 0u;
    NodeCounts[1] = 1u;
    [unroll]
    for (uint i = 2u; i < 32u; ++i)
    {
        NodeCounts[i] = 0u;
    }

    // Reset root node (level 0, x=0, y=0 -> key = 0) in CurrNodes
    CurrNodes[0] = 0u;
}