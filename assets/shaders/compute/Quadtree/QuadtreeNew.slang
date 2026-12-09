implementing Quadtree;
__include QuadtreeBindings;
__include QuadtreeCommon;

internal static const uint k_QuadTreeNewThreadsX = 256u;
internal static const uint k_SplitLevel = 4u;
internal static const uint k_MaxGroupNodes = 512u;

groupshared uint s_Nodes[2 * k_MaxGroupNodes];
groupshared uint s_CurrCount;
groupshared uint s_NextCount;
groupshared uint s_ReadBank;

// Walk levels 0-3, inside the two 512-entry groupshared s_Nodes arrays
[shader("compute")][numthreads(k_QuadTreeNewThreadsX, 1, 1)]
void QuadtreeTopLevelCS(uint3 threadID : SV_DispatchThreadID)
{
    // Clear the emitted patch counter, set the groupshared data for the first round
    if (threadID.x == 0)
    {
        NodeCounts[0] = 0;
        s_Nodes[0] = 0u;
        // there's always at least the root node
        s_CurrCount = 1u;
        s_NextCount = 0u;
        s_ReadBank = 0u;
    }

    GroupMemoryBarrierWithGroupSync();

    const float2 rootOrigin = QuadtreeParams.RootCenter - (0.50f.xx * QuadtreeParams.WorldExtent);

    [unroll]
    for (uint level = 0; level < k_SplitLevel - 1; ++level)
    {
        const uint currCount = s_CurrCount;
        const uint readOffset = s_ReadBank * k_MaxGroupNodes;
        const uint writeOffset = (s_ReadBank ^ 1u) * k_MaxGroupNodes;
        const float nodeScale = QuadtreeParams.WorldExtent / float(1u << level);

        for (uint idx = threadID.x; idx < s_CurrCount; idx += k_QuadTreeNewThreadsX)
        {
            const uint key = s_Nodes[readOffset + idx];
            uint3 nodePos;
            DecodeQuadtreePosition(key, nodePos);

            const float2 minXz = rootOrigin + float2(nodePos.xy) * nodeScale;
            if (IsNodeCulled(minXz, nodeScale))
            {
                continue;
            }

            bool shouldSubdivide = NodeSubdivides(minXz, nodeScale, level);
            if (!shouldSubdivide)
            {
                uint4 childNodes;
                QuadtreeChildrenFromKey(key, childNodes);

                uint writeIdx = 0u;
                if (QUADTREE_USE_WAVE_OPS && (QUADTREE_WAVE_SIZE > 0u))
                {
                    const uint waveCount = WaveActiveCountBits(true);
                    const uint laneOffset = WavePrefixCountBits(true);
                    uint waveBase = 0u;
                    if (WaveIsFirstLane())
                    {
                        InterlockedAdd(s_NextCount, waveCount * 4u, waveBase);
                    }
                    waveBase = WaveReadLaneFirst(waveBase);
                    writeIdx = waveBase + (laneOffset * 4u);
                }
                else
                {
                    InterlockedAdd(s_NextCount, 4u, writeIdx);
                }

                if ((writeIdx + 3u) < k_MaxGroupNodes)
                {
                    s_Nodes[writeOffset + writeIdx + 0u] = childNodes.x;
                    s_Nodes[writeOffset + writeIdx + 1u] = childNodes.y;
                    s_Nodes[writeOffset + writeIdx + 2u] = childNodes.z;
                    s_Nodes[writeOffset + writeIdx + 3u] = childNodes.w;
                }
                else
                {
                    // LDS storage full, don't subdivide
                    shouldSubdivide = false;
                }
            }

            if (shouldSubdivide)
            {
                EmitSelectedPatch(nodePos.xy, rootOrigin, minXz, nodeScale, level);
            }
        }

        GroupMemoryBarrierWithGroupSync();

        if (threadID.x == 0u)
        {
            s_ReadBank ^= 1u;
            s_CurrCount = min(s_NextCount, k_MaxGroupNodes);
            s_NextCount = 0u;
        }

        GroupMemoryBarrierWithGroupSync();
    }


    const uint survivingCount = s_CurrCount;
    const uint finalReadOffset = s_ReadBank * k_MaxGroupNodes;
    for (uint i = threadID.x; i < survivingCount; i += k_QuadTreeNewThreadsX)
    {
        SubtreeRoots[i] = s_Nodes[finalReadOffset + i];
    }

    if (threadID.x == 0u)
    {
        IndirectDispatchArgs[0].GroupCountX = survivingCount;
        IndirectDispatchArgs[0].GroupCountY = 1;
        IndirectDispatchArgs[0].GroupCountZ = 1;
    }
}

// Each surviving level-4 node from the last pass now has a workgroup here:
// SubtreeRoots[groupIdx.x] contains the key of each surviving node, and since
// we wrote the dispatch size last pass - it's exact, and compacted!
// Bonus: these are all disjoint in space now! each node processed here doesn't
// depend on any others, so no roundtrips or group syncs after the initial load.
[shader("compute")][numthreads(k_QuadTreeNewThreadsX, 1, 1)]
void QuadtreeSubtreesCS(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID)
{
    if (groupThreadID.x == 0u)
    {
        s_Nodes[0] = SubtreeRoots[groupID.x];
        s_CurrCount = 1u;
        s_NextCount = 0u;
        s_ReadBank = 0u;
    }

    GroupMemoryBarrierWithGroupSync();
    
    const float2 rootOrigin = QuadtreeParams.RootCenter - (0.50f.xx * QuadtreeParams.WorldExtent);

    for (uint level = k_SplitLevel; level <= QuadtreeParams.MaxLevel; ++level)
    {
        const uint currCount = s_CurrCount;
        const uint readOffset = s_ReadBank * k_MaxGroupNodes;
        const uint writeOffset = (s_ReadBank ^ 1u) * k_MaxGroupNodes;
        const float nodeScale = QuadtreeParams.WorldExtent / float(1u << level);

        // think of this like a geometric progression: at first, only thread 0 runs. then likely
        // threads0-4. then threads 0-64. then threads 0-300, etc
        for (uint threadIdx = groupThreadID.x; threadIdx < currCount; threadIdx += k_QuadTreeNewThreadsX)
        {
            const uint threadKey = s_Nodes[readOffset + threadIdx];
            uint3 nodePos;
            DecodeQuadtreePosition(threadKey, nodePos);

            const float2 minXz = rootOrigin + float2(nodePos.xy) * nodeScale;
            if (IsNodeCulled(minXz, nodeScale))
            {
                continue;
            }

            bool shouldSubdivide = NodeSubdivides(minXz, nodeScale, level);
            if (!shouldSubdivide)
            {
                uint4 childNodes;
                QuadtreeChildrenFromKey(threadKey, childNodes);

                uint writeIdx = 0u;
                if (QUADTREE_USE_WAVE_OPS && (QUADTREE_WAVE_SIZE > 0u))
                {
                    const uint waveCount = WaveActiveCountBits(true);
                    const uint laneOffset = WavePrefixCountBits(true);
                    uint waveBase = 0u;
                    if (WaveIsFirstLane())
                    {
                        InterlockedAdd(s_NextCount, waveCount * 4u, waveBase);
                    }
                    waveBase = WaveReadLaneFirst(waveBase);
                    writeIdx = waveBase + (laneOffset * 4u);
                }
                else
                {
                    InterlockedAdd(s_NextCount, 4u, writeIdx);
                }

                if ((writeIdx + 3u) < k_MaxGroupNodes)
                {
                    s_Nodes[writeOffset + writeIdx + 0u] = childNodes.x;
                    s_Nodes[writeOffset + writeIdx + 1u] = childNodes.y;
                    s_Nodes[writeOffset + writeIdx + 2u] = childNodes.z;
                    s_Nodes[writeOffset + writeIdx + 3u] = childNodes.w;
                }
                else
                {
                    // LDS storage full, don't subdivide
                    shouldSubdivide = false;
                }
            }

            if (shouldSubdivide)
            {
                EmitSelectedPatch(nodePos.xy, rootOrigin, minXz, nodeScale, level);
            }
        }

        GroupMemoryBarrierWithGroupSync();

        if (groupThreadID.x == 0u)
        {
            s_ReadBank ^= 1u;
            s_CurrCount = min(s_NextCount, k_MaxGroupNodes);
            s_NextCount = 0u;
        }

        GroupMemoryBarrierWithGroupSync();
    }
}

// note tiny dispatch size: only one workgroup, hopefully
[shader("compute")][numthreads(16, 1, 1)]
void QuadtreeBuildArgsCS(uint3 threadID : SV_DispatchThreadID)
{
    if (threadID.x != 0u)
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

    // no counter reset needed for this set, because they handle it better than the other
}
