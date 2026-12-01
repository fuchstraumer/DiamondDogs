implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;


internal static const uint SearchUnrollDepth = 4u;

struct NearestCandidate
{
    float Cosine;
    int Index;
};

NearestCandidate NoCandidate()
{
    return { -2.0f, -1 };
}

NearestCandidate MakeCandidate(float3 worldPoint, float4 frontPoint)
{
    return { dot(worldPoint, frontPoint.xyz), int(asuint(frontPoint.w)) };
}

NearestCandidate Nearest(NearestCandidate lhs, NearestCandidate rhs)
{
    if (rhs.Cosine > lhs.Cosine)
    {
        return rhs;
    }

    if (rhs.Cosine == lhs.Cosine && rhs.Index >= 0 && (lhs.Index < 0 || rhs.Index < lhs.Index))
    {
        return rhs;
    }

    return lhs;
}

void StoreFrontPointData(uint where, float3 position, uint point)
{
    FrontPoints.Store(where, float4(position, asfloat(point)));
}

/*
    The job of these entry points is to process all the points on subduction fronts,
    where one plate is diving underneath another. These are the points from previous 
    stages where we set FrontSubduction to 1. At N=100k, there are about 1200 of these
    (so there are relatively few of them compared to the total number of points, which
    is to be expected in a plate tectonics simulation if you think about it - most points
    are just on plates floating on the mantle!).
*/

[shader("compute")]
[numthreads(64, 1, 1)]
void CountFrontPointsCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;
    if (point >= StepParams.PointCount)
    {
        return;
    }

    const FrontState frontState = LoadFrontStateIn(point);
    const uint frontType = frontState.GetSubduction();
    if (frontType == FrontTypeNone)
    {
        return;
    }

    const OwnersData owners = LoadOwnersIn(point);
    const int plate = owners.GetBestPlate();
    if (plate < 0)
    {
        return;
    }

    PlateFrontPointCount.Add(uint(plate), 1u);
    if (frontType == FrontTypeCollision && owners.GetSecondPlate() >= 0)
    {
        PlateFrontPointCount.Add(uint(owners.GetSecondPlate()), 1u);
    }
}

[shader("compute")]
[numthreads(32, 1, 1)]
void OffsetFrontPointsCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint plate = threadId.x;
    const bool isActive = plate < StepParams.PlateCount;
    const uint count = isActive ? PlateFrontPointCountIn.Load(plate) : 0u;
    const uint waveOffset = WavePrefixSum(count);
    const uint waveTotal = WaveActiveSum(count);

    if (isActive)
    {
        PlateFrontPointOffset.Store(plate, waveOffset);
    }

    if (WaveIsFirstLane())
    {
        PlateFrontPointOffset.Store(StepParams.PlateCount, waveTotal);
        FrontTileDispatch.Store(0u, (waveTotal + 63u) / 64u);
        FrontTileDispatch.Store(1u, 1u);
        FrontTileDispatch.Store(2u, 1u);
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void ScatterFrontPointsCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;
    // skip points out of range or not on a subduction front
    if (point >= StepParams.PointCount)
    {
        return;
    }

    const FrontState frontState = LoadFrontStateIn(point);
    const uint frontType = frontState.GetSubduction();
    if (frontType == FrontTypeNone)
    {
        return;
    }

    // determine which slot this current point goes into - then convert it from the flattened
    // integral slot in the lattice to an actual 3D point in space: write that out, along
    // with it's point index into a dense array of front points for further processing.
    const OwnersData owners = LoadOwnersIn(point);
    const int bestPlate = owners.GetBestPlate();
    if (bestPlate < 0)
    {
        return;
    }

    const uint plate = uint(bestPlate);
    // `PlateFrontPointCursor` is an atomic counter, so multiple threads can increment it concurrently
    // to write to the same plate's front point slots without causing race conditions.
    const uint slot = PlateFrontPointOffset.Load(plate) + PlateFrontPointCursor.Add(plate, 1u);
    const float3 position = HealpixPixToVec(uint(point), StepParams.HealpixOrder);
    StoreFrontPointData(slot, position, point);

    if (frontType == FrontTypeCollision && owners.GetSecondPlate() >= 0)
    {
        const uint secondPlate = uint(owners.GetSecondPlate());
        const uint secondSlot = PlateFrontPointOffset.Load(secondPlate) + PlateFrontPointCursor.Add(secondPlate, 1u);
        StoreFrontPointData(secondSlot, position, point);
    }
}

internal static const uint SortGroupSize = 256u;
// 4096 uints = 16 KiB shared memory: stays within the WebGPU baseline workgroup storage limit while
// covering Order-9 plates by looping in 2048-key (SortGroupSize * KeysPerThread) chunks.
internal static const uint MaxSortableFrontsPerPlate = 4096u;
groupshared uint SharedSortPixels[MaxSortableFrontsPerPlate];

[shader("compute")][numthreads(SortGroupSize, 1, 1)]
void SortFrontPointsCS(uint3 groupID : SV_GroupID, uint3 laneInGroup : SV_GroupThreadID)
{
    const uint plate = groupID.x;
    if (plate >= StepParams.PlateCount)
    {
        return;
    }

    const uint begin = PlateFrontPointOffset.Load(plate);
    const uint end = PlateFrontPointOffset.Load(plate + 1u);
    const uint count = end - begin;

    if (count <= 1u || count > MaxSortableFrontsPerPlate)
    {
        return;
    }

    // compute the next power-of-2 greater than or equal to count, with a minimum of 128
    const uint paddedCount = max(128u, 1u << (firstbithigh(count - 1u) + 1u));

    // Setup register array: we do 8 keys locally, purely on this thread, before bouncing out to waves then SMEM
    static const uint KeysPerThread = 8u; // making a constant for now so we can tweak and tune if needed (occupancy)
    static const uint ChunkKeys = SortGroupSize * KeysPerThread;
    uint localKeys[KeysPerThread];
    const uint waveSize = WaveGetLaneCount();
    const uint waveBlockSize = waveSize * KeysPerThread;
    const uint thisLaneLocal = WaveGetLaneIndex();
    const uint thisLaneGlobal = laneInGroup.x;

    // try something different; perfectly coalesced load into SMEM, and then one barrier
    // the previous approach was hitting different cache lines for each thread's keys, causing inefficient memory access patterns
    // this should be cleaner, but it requires one barrier: benchmark to compare.
    for (uint i = thisLaneGlobal; i < paddedCount; i += SortGroupSize)
    {
        SharedSortPixels[i] = (i < count) ? asuint(FrontPoints.Load(begin + i).w) : 0xFFFFFFFFu;
    }

    GroupMemoryBarrierWithGroupSync(); // ensure all threads have finished writing to SharedSortPixels before proceeding

    const uint maxWaveStepSize = min(waveBlockSize, paddedCount);
    const uint waveStartingStep = KeysPerThread << 1u; // 2 times the keys per thread

    // Process disjoint 2048-key chunks so a 256-thread workgroup sorts up to MaxSortableFrontsPerPlate keys
    // with no extra register pressure and no barrier between chunks.
    for (uint chunkBase = 0u; chunkBase < paddedCount; chunkBase += ChunkKeys)
    {
        const uint localKeyStart = chunkBase + thisLaneGlobal * KeysPerThread;

        // populate the threadlocal array from SMEM
        [unroll]
        for (uint k = 0u; k < KeysPerThread; ++k)
        {
            const uint globalIdx = localKeyStart + k;
            localKeys[k] = (globalIdx < paddedCount) ? SharedSortPixels[globalIdx] : 0xFFFFFFFFu;
        }

        // now run the local sort
        [unroll]
        for (uint stepSize = 2u; stepSize <= KeysPerThread; stepSize <<= 1u) // <<= 1u instead of multiplying by 2 each iteration
        {
            [unroll]
            for (uint stride = stepSize >> 1u; stride > 0u; stride >>= 1u) // again, shift instead of doing math bc this is power-of-2
            {
                [unroll]
                for (uint i = 0; i < KeysPerThread; ++i)
                {
                    const bool isLow = (i & stride) == 0u;
                    if (isLow)
                    {
                        const uint partnerIdx = i | stride;
                        const bool ascending = ((localKeyStart + i) & stepSize) == 0u;
                        const uint key = localKeys[i];
                        const uint partnerKey = localKeys[partnerIdx];
                        const uint minKey = min(key, partnerKey);
                        const uint maxKey = max(key, partnerKey);
                        localKeys[i] = ascending ? minKey : maxKey;
                        localKeys[partnerIdx] = ascending ? maxKey : minKey;
                    }
                }
            }
        }

        // thread-local step done: now we go out to the waves
        for (uint waveStepSize = waveStartingStep; waveStepSize <= maxWaveStepSize; waveStepSize <<= 1u)
        {
            for (uint waveStride = waveStepSize >> 1u; waveStride > 0u; waveStride >>= 1u)
            {
                if (waveStride >= KeysPerThread)
                {
                    const uint laneStride = waveStride / KeysPerThread;
                    const uint partnerLane = thisLaneLocal ^ laneStride; // xor to find partner index
                    const bool isLow = (thisLaneLocal & laneStride) == 0u; // similar approach as fft butterfly...
                    [unroll]
                    for (uint i = 0u; i < KeysPerThread; ++i)
                    {
                        const bool ascending = ((localKeyStart + i) & waveStepSize) == 0u;
                        const uint laneValue = localKeys[i];
                        // should be a super fast lane-to-lane read within the wave (check nsight)
                        const uint partnerLaneValue = WaveReadLaneAt(laneValue, partnerLane);
                        localKeys[i] = (isLow == ascending) ? min(laneValue, partnerLaneValue) : max(laneValue, partnerLaneValue);
                    }
                }
                else
                {
                    [unroll]
                    for (uint i = 0u; i < KeysPerThread; ++i)
                    {
                        const bool isLow = (i & waveStride) == 0u;
                        if (isLow)
                        {
                            const uint partnerIdx = i | waveStride;
                            const bool ascending = ((localKeyStart + i) & waveStepSize) == 0u;
                            const uint key = localKeys[i];
                            const uint partnerKey = localKeys[partnerIdx];
                            const uint minKey = min(key, partnerKey);
                            const uint maxKey = max(key, partnerKey);
                            localKeys[i] = ascending ? minKey : maxKey;
                            localKeys[partnerIdx] = ascending ? maxKey : minKey;
                        }
                    }
                }
            }
        }

        // now flush the sorted thread and wave blocks back to SMEM
        if (localKeyStart < paddedCount)
        {
            [unroll]
            for (uint i = 0u; i < KeysPerThread; ++i)
            {
                SharedSortPixels[localKeyStart + i] = localKeys[i];
            }
        }
    }

    // first barrier, way later than our initial implementation... we got a titanic amount of work done,
    // and having the barrier this late means the scheduler has ample opportunity to hide memory latency
    // by interleaving other threads' work before we synchronize.
    GroupMemoryBarrierWithGroupSync();

    // phase 3: the cross-warp shared memory sort. the slowest part because of all the barriers, but now
    // we've reduced the workload into larger chunks (so each wave now handles more data, keeping it busier
    // between barriers, and reducing the barriers as much as possible compared to a naive implementation)
    for (uint crossWaveStepSize = waveBlockSize << 1u; crossWaveStepSize <= paddedCount; crossWaveStepSize <<= 1u)
    {
        for (uint crossWaveStrideSize = crossWaveStepSize >> 1u; crossWaveStrideSize > 0u; crossWaveStrideSize >>= 1u)
        {
            if (crossWaveStrideSize >= waveBlockSize)
            {
                // have to use SMEM for this part
                for (uint pairIdx = thisLaneGlobal; pairIdx < (paddedCount >> 1u); pairIdx += SortGroupSize)
                {
                    const uint low = ((pairIdx & ~(crossWaveStrideSize - 1u)) << 1u) | (pairIdx & (crossWaveStrideSize - 1u));
                    const uint high = low | crossWaveStrideSize;
                    const bool ascending = ((low & crossWaveStepSize) == 0u);
                    const uint lowKey = SharedSortPixels[low];
                    const uint highKey = SharedSortPixels[high];
                    if ((ascending && (lowKey > highKey)) || (!ascending && (lowKey < highKey)))
                    {
                        SharedSortPixels[low] = highKey;
                        SharedSortPixels[high] = lowKey;
                    }
                }
                GroupMemoryBarrierWithGroupSync(); // sadge
            }
            else
            {
                // once stride is below wave capacity, we can get back to wave intrinsics to crush what's left
                for (uint chunkBase = 0u; chunkBase < paddedCount; chunkBase += ChunkKeys)
                {
                    const uint localKeyStart = chunkBase + thisLaneGlobal * KeysPerThread;

                    if (localKeyStart < paddedCount)
                    {
                        [unroll]
                        for (uint k = 0u; k < KeysPerThread; ++k)
                        {
                            localKeys[k] = SharedSortPixels[localKeyStart + k];
                        }
                    }

                    // divide inner stride by 2 each iteration
                    for (uint innerStride = crossWaveStrideSize; innerStride > 0u; innerStride >>= 1u)
                    {
                        if (innerStride >= KeysPerThread)
                        {
                            const uint laneStride = innerStride / KeysPerThread;
                            const uint partnerLane = thisLaneLocal ^ laneStride;
                            const bool isLow = (thisLaneLocal & laneStride) == 0u;
                            [unroll]
                            for (uint i = 0u; i < KeysPerThread; ++i)
                            {
                                const bool ascending = ((localKeyStart + i) & crossWaveStepSize) == 0u;
                                const uint laneKey = localKeys[i];
                                const uint partnerKey = WaveReadLaneAt(laneKey, partnerLane);
                                localKeys[i] = (isLow == ascending) ? min(laneKey, partnerKey) : max(laneKey, partnerKey);
                            }
                        }
                        else
                        {
                            // entirely thread-local comparison and swapping
                            [unroll]
                            for (uint i = 0u; i < KeysPerThread; ++i)
                            {
                                const bool isLow = ((i & innerStride) == 0u);
                                if (isLow)
                                {
                                    const uint partnerIndex = i | innerStride;
                                    const bool ascending = ((localKeyStart + i) & crossWaveStepSize) == 0u;
                                    const uint threadKey = localKeys[i];
                                    const uint partnerKey = localKeys[partnerIndex];
                                    localKeys[i] = (ascending == (threadKey < partnerKey)) ? threadKey : partnerKey;
                                    localKeys[partnerIndex] = (ascending == (threadKey < partnerKey)) ? partnerKey : threadKey;
                                }
                            }
                        }
                    }

                    if (localKeyStart < paddedCount)
                    {
                        [unroll]
                        for (uint i = 0u; i < KeysPerThread; ++i)
                        {
                            SharedSortPixels[localKeyStart + i] = localKeys[i];
                        }
                    }
                }

                GroupMemoryBarrierWithGroupSync();

                // all remaining threads have written their local keys back to shared memory
                break;
            }
        }
    }

    // now write back the completed output
    for (uint i = thisLaneGlobal; i < count; i += SortGroupSize)
    {
        const uint pixelIndex = SharedSortPixels[i];
        const float3 position = HealpixPixToVec(pixelIndex, StepParams.HealpixOrder);
        StoreFrontPointData(begin + i, position, pixelIndex);
    }
}

internal static const uint SearchBlockSize = 64u;
internal static const uint MaxWavesPerGroup = 4u;
internal static const float MaxFrontAngleRad = 1850.0f / 6370.0f;
groupshared float4 SharedFrontPoints[SearchBlockSize];
groupshared float3 SharedGroupCenterSum[MaxWavesPerGroup];
groupshared float SharedGroupMinCos[MaxWavesPerGroup];
groupshared float3 SharedGroupCenter;
groupshared float SharedGroupAngle;
groupshared float3 SharedTileCenterSum[MaxWavesPerGroup];
groupshared float SharedTileMinCos[MaxWavesPerGroup];
groupshared float3 SharedTileCenter;
groupshared float SharedTileAngle;
groupshared uint SharedGroupHasContinentWaves[MaxWavesPerGroup];
groupshared uint SharedGroupHasContinent;

[shader("compute")]
[numthreads(64, 1, 1)]
void BuildFrontTileCapsCS(uint3 groupID : SV_GroupID, uint3 laneInGroup : SV_GroupThreadID)
{
    const uint totalFronts = PlateFrontPointOffset.Load(StepParams.PlateCount);
    const uint slot = groupID.x * SearchBlockSize + laneInGroup.x;
    const bool valid = slot < totalFronts;
    const float3 pt = valid ? FrontPoints.Load(slot).xyz : float3(0.0f, 0.0f, 0.0f);

    const uint waveSize = WaveGetLaneCount();
    const uint waveCount = (SearchBlockSize + waveSize - 1u) / waveSize;
    const uint waveIndex = laneInGroup.x / waveSize;

    const float3 waveSum = WaveActiveSum(pt);
    if (WaveIsFirstLane())
    {
        SharedTileCenterSum[waveIndex] = waveSum;
    }

    GroupMemoryBarrierWithGroupSync();

    if (laneInGroup.x == 0u)
    {
        float3 sum = float3(0.0f, 0.0f, 0.0f);
        for (uint w = 0u; w < waveCount; ++w)
        {
            sum += SharedTileCenterSum[w];
        }
        const float len = length(sum);
        if (len < 1e-5f)
        {
            SharedTileCenter = float3(0.0f, 0.0f, 1.0f);
            SharedTileAngle = 3.14159265f;
        }
        else
        {
            SharedTileCenter = sum / len;
            SharedTileAngle = 0.0f;
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const float3 tileCenter = SharedTileCenter;
    const float tileCos = valid ? dot(pt, tileCenter) : 1.0f;
    const float waveMinCos = WaveActiveMin(tileCos);
    if (WaveIsFirstLane())
    {
        SharedTileMinCos[waveIndex] = waveMinCos;
    }

    GroupMemoryBarrierWithGroupSync();

    if (laneInGroup.x == 0u)
    {
        float tileAngle = SharedTileAngle;
        if (tileAngle == 0.0f)
        {
            float minCos = 1.0f;
            for (uint w = 0u; w < waveCount; ++w)
            {
                minCos = min(minCos, SharedTileMinCos[w]);
            }
            tileAngle = acos(clamp(minCos, -1.0f, 1.0f));
        }
        FrontTileCaps.Store(groupID.x, float4(tileCenter, tileAngle));
    }
}

// Ocean relief (arcs, plateaus, seamounts) relaxes at one rate, whatever its orogeny tag. The decay has the form of
// the continental one: an e-folding time of PeakElevation / OceanErosion My.
