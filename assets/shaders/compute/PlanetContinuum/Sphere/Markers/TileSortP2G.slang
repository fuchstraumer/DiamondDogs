implementing ContinuumSphere;
__include Sphere.Markers.Common;

// =============================================================================
// Per-Tile 2-Wave Bitonic Sort (8 keys/thread), Reseed/Prune, P2G, and Trait Smooth
// =============================================================================

[shader("compute")]
[numthreads(64, 1, 1)]
void MarkerTileSortAndP2GCS(uint3 groupId : SV_GroupID,
                            uint3 laneId : SV_GroupThreadID,
                            uniform float timeMidMy,
                            uniform float lipStepFrac)
{
    const uint tile = groupId.x;
    const uint lane = laneId.x;
    const uint tileCount = Uniforms.CellCount >> k_MarkerTileShift;

    if (tile >= tileCount)
    {
        return;
    }

    const uint cell = (tile << k_MarkerTileShift) | lane;
    const uint poolTile = MarkerPageTableIn[tile];

    if (poolTile == k_MarkerNoTile)
    {
        for (uint f = 0u; f < k_MarkerFamilyCount; ++f)
        {
            RockFamilyOut[cell * k_MarkerFamilyCount + f] = 0.0f;
        }

        ResurfaceAgeOut[cell] = 0.0f;
        FoldFieldOut[cell] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        MarkerTraitRawOut[cell] = k_FamilyStiffness[4];
        LipRW[cell] = 0.0f;
        return;
    }

    const uint tileBase = poolTile * k_MarkerTileCapacity;

    // Step 1: Load 8 keys per thread (64 threads x 8 = 512 slots)
    static const uint k_KeysPerThread = 8u;
    uint localKeys[k_KeysPerThread];
    const uint localKeyStart = lane * k_KeysPerThread;

    [unroll]
    for (uint k = 0u; k < k_KeysPerThread; ++k)
    {
        const uint slot = localKeyStart + k;
        const MarkerRecord rec = MarkerPoolRW[tileBase + slot];

        if ((rec.Meta & k_MarkerAliveBit) != 0u)
        {
            const uint lc = HealpixVecToPix(OctDecode(rec.OctPos), Uniforms.Order) & 63u;
            localKeys[k] = (lc << 10u) | slot;
        }
        else
        {
            localKeys[k] = 0xFFFFFFFFu;
        }
    }

    // Step 2: Thread-local register bitonic sort (8 keys, zero barriers)
    [unroll]
    for (uint stepSize = 2u; stepSize <= k_KeysPerThread; stepSize <<= 1u)
    {
        [unroll]
        for (uint stride = stepSize >> 1u; stride > 0u; stride >>= 1u)
        {
            [unroll]
            for (uint i = 0u; i < k_KeysPerThread; ++i)
            {
                if ((i & stride) == 0u)
                {
                    const uint partner = i | stride;
                    const bool ascending = ((localKeyStart + i) & stepSize) == 0u;
                    const uint a = localKeys[i];
                    const uint b = localKeys[partner];
                    localKeys[i] = ascending ? min(a, b) : max(a, b);
                    localKeys[partner] = ascending ? max(a, b) : min(a, b);
                }
            }
        }
    }

    // Step 3: Wave-level bitonic sort (256 keys per 32-lane wave, zero barriers)
    const uint waveSize = WaveGetLaneCount();
    const uint waveLane = WaveGetLaneIndex();
    const uint waveBlockSize = min(waveSize * k_KeysPerThread, k_MarkerTileCapacity);

    for (uint waveStepSize = k_KeysPerThread << 1u; waveStepSize <= waveBlockSize; waveStepSize <<= 1u)
    {
        for (uint waveStride = waveStepSize >> 1u; waveStride > 0u; waveStride >>= 1u)
        {
            if (waveStride >= k_KeysPerThread)
            {
                const uint laneStride = waveStride / k_KeysPerThread;
                const uint partnerLane = waveLane ^ laneStride;
                const bool isLow = (waveLane & laneStride) == 0u;

                [unroll]
                for (uint i = 0u; i < k_KeysPerThread; ++i)
                {
                    const bool ascending = ((localKeyStart + i) & waveStepSize) == 0u;
                    const uint val = localKeys[i];
                    const uint partnerVal = WaveReadLaneAt(val, partnerLane);
                    localKeys[i] = (isLow == ascending) ? min(val, partnerVal) : max(val, partnerVal);
                }
            }
            else
            {
                [unroll]
                for (uint i = 0u; i < k_KeysPerThread; ++i)
                {
                    if ((i & waveStride) == 0u)
                    {
                        const uint partner = i | waveStride;
                        const bool ascending = ((localKeyStart + i) & waveStepSize) == 0u;
                        const uint a = localKeys[i];
                        const uint b = localKeys[partner];
                        localKeys[i] = ascending ? min(a, b) : max(a, b);
                        localKeys[partner] = ascending ? max(a, b) : min(a, b);
                    }
                }
            }
        }
    }

    // Flush wave-sorted blocks to LDS
    [unroll]
    for (uint k = 0u; k < k_KeysPerThread; ++k)
    {
        gs_MarkerKeys[localKeyStart + k] = localKeys[k];
    }

    GroupMemoryBarrierWithGroupSync();

    // Step 4: Cross-warp LDS merge (1 stage on 32-wide waves: size=512, stride=256) + fused wave/register tail
    for (uint stepSize = waveBlockSize << 1u; stepSize <= k_MarkerTileCapacity; stepSize <<= 1u)
    {
        for (uint stride = stepSize >> 1u; stride >= waveBlockSize; stride >>= 1u)
        {
            for (uint pairIdx = lane; pairIdx < (k_MarkerTileCapacity >> 1u); pairIdx += k_MarkerTileCells)
            {
                const uint block = pairIdx / stride;
                const uint offset = pairIdx & (stride - 1u);
                const uint low = block * (stride << 1u) + offset;
                const uint high = low + stride;
                const bool ascending = (low & stepSize) == 0u;
                const uint lowKey = gs_MarkerKeys[low];
                const uint highKey = gs_MarkerKeys[high];

                if ((lowKey > highKey) == ascending)
                {
                    gs_MarkerKeys[low] = highKey;
                    gs_MarkerKeys[high] = lowKey;
                }
            }

            GroupMemoryBarrierWithGroupSync();
        }

        [unroll]
        for (uint k = 0u; k < k_KeysPerThread; ++k)
        {
            localKeys[k] = gs_MarkerKeys[localKeyStart + k];
        }

        for (uint waveStride = waveBlockSize >> 1u; waveStride > 0u; waveStride >>= 1u)
        {
            if (waveStride >= k_KeysPerThread)
            {
                const uint laneStride = waveStride / k_KeysPerThread;
                const uint partnerLane = waveLane ^ laneStride;
                const bool isLow = (waveLane & laneStride) == 0u;

                [unroll]
                for (uint i = 0u; i < k_KeysPerThread; ++i)
                {
                    const bool ascending = ((localKeyStart + i) & stepSize) == 0u;
                    const uint val = localKeys[i];
                    const uint partnerVal = WaveReadLaneAt(val, partnerLane);
                    localKeys[i] = (isLow == ascending) ? min(val, partnerVal) : max(val, partnerVal);
                }
            }
            else
            {
                [unroll]
                for (uint i = 0u; i < k_KeysPerThread; ++i)
                {
                    if ((i & waveStride) == 0u)
                    {
                        const uint partner = i | waveStride;
                        const bool ascending = ((localKeyStart + i) & stepSize) == 0u;
                        const uint a = localKeys[i];
                        const uint b = localKeys[partner];
                        localKeys[i] = ascending ? min(a, b) : max(a, b);
                        localKeys[partner] = ascending ? max(a, b) : min(a, b);
                    }
                }
            }
        }

        [unroll]
        for (uint k = 0u; k < k_KeysPerThread; ++k)
        {
            gs_MarkerKeys[localKeyStart + k] = localKeys[k];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    // Step 5: O(1) cell boundary detection in LDS
    gs_CellStart[lane] = k_MarkerTileCapacity;
    gs_CellEnd[lane] = 0u;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint k = 0u; k < k_KeysPerThread; ++k)
    {
        const uint i = localKeyStart + k;
        const uint key = gs_MarkerKeys[i];

        if (key != 0xFFFFFFFFu)
        {
            const uint lc = key >> 10u;

            if (i == 0u || (gs_MarkerKeys[i - 1u] >> 10u) != lc)
            {
                gs_CellStart[lc] = i;
            }

            if (i == (k_MarkerTileCapacity - 1u) || gs_MarkerKeys[i + 1u] == 0xFFFFFFFFu || (gs_MarkerKeys[i + 1u] >> 10u) != lc)
            {
                gs_CellEnd[lc] = i + 1u;
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    // Step 6: Per-cell prune (> 8), reseed (< 3) with neighbor inheritance, and LIP/Arc event stamping in registers
    const uint cStart = gs_CellStart[lane];
    const uint cEnd = gs_CellEnd[lane];
    const uint cCount = (cStart < cEnd) ? (cEnd - cStart) : 0u;
    const float tSelf = ThicknessIn[cell];
    const float3 cellPos = CellPosIn[cell].xyz;

    gs_CellProtoSlot[lane] = (cCount > 0u) ? (gs_MarkerKeys[cStart] & 0x3FFu) : 0xFFFFFFFFu;
    GroupMemoryBarrierWithGroupSync();

    MarkerRecord kept[k_MarkerMaxPerCell];

    [unroll]
    for (uint initK = 0u; initK < k_MarkerMaxPerCell; ++initK)
    {
        kept[initK].F = float4(1.0f, 0.0f, 0.0f, 1.0f);
        kept[initK].OctPos = float2(0.0f, 0.0f);
        kept[initK].PackedHalfs = 0u;
        kept[initK].Meta = 0u;
    }

    uint keptCount = 0u;

    if (tSelf > k_MarkerAliveThickKm)
    {
        if (cCount > 0u)
        {
            const uint take = min(cCount, k_MarkerMaxPerCell);

            for (uint k = 0u; k < take; ++k)
            {
                const uint pick = cStart + (k * cCount) / take;
                const uint srcSlot = gs_MarkerKeys[pick] & 0x3FFu;
                kept[k] = MarkerPoolRW[tileBase + srcSlot];
            }

            keptCount = take;
        }

        uint protoSlot = 0xFFFFFFFFu;

        if (keptCount == 0u)
        {
            const uint cand[4] = { lane ^ 1u, lane ^ 2u, lane ^ 4u, lane ^ 8u };

            [unroll]
            for (uint n = 0u; n < 4u; ++n)
            {
                const uint s = gs_CellProtoSlot[cand[n]];

                if (s != 0xFFFFFFFFu)
                {
                    protoSlot = s;
                    break;
                }
            }
        }

        while (keptCount < k_MarkerMinPerCell)
        {
            if (keptCount > 0u)
            {
                MarkerRecord clone = kept[0];
                clone.OctPos = OctEncode(JitterCellPosition(cell, keptCount + uint(timeMidMy * 10.0f), cellPos));
                kept[keptCount] = clone;
            }
            else if (protoSlot != 0xFFFFFFFFu)
            {
                MarkerRecord clone = MarkerPoolRW[tileBase + protoSlot];
                clone.OctPos = OctEncode(JitterCellPosition(cell, keptCount + uint(timeMidMy * 10.0f), cellPos));
                kept[keptCount] = clone;
            }
            else
            {
                MarkerRecord fresh;
                fresh.F = float4(1.0f, 0.0f, 0.0f, 1.0f);
                fresh.OctPos = OctEncode(JitterCellPosition(cell, keptCount + uint(timeMidMy * 10.0f), cellPos));
                fresh.PackedHalfs = PackMarkerHalfs(timeMidMy, 0.0f);
                fresh.Meta = PackMarkerMeta(4u, true);
                kept[keptCount] = fresh;
            }

            keptCount += 1u;
        }

        const float lipAdded = (lipStepFrac > 0.0f) ? (LipDepositIn[cell] * lipStepFrac) : 0.0f;

        if (lipAdded > 1e-4f)
        {
            for (uint k = 0u; k < keptCount; ++k)
            {
                const float prevTime = UnpackResurfaceTimeMy(kept[k].PackedHalfs);
                const float newLip = min(UnpackLipKm(kept[k].PackedHalfs) + lipAdded, 60.0f);
                const float newTime = (newLip >= 0.25f) ? timeMidMy : prevTime;
                kept[k].PackedHalfs = PackMarkerHalfs(newTime, newLip);

                if (newLip >= 0.25f)
                {
                    kept[k].Meta = PackMarkerMeta(0u, true);
                }

                if (newLip >= 1.5f)
                {
                    kept[k].F = float4(1.0f, 0.0f, 0.0f, 1.0f);
                }
            }
        }

        const float arcVal = (Uniforms.ArcDepositRate > 0.0f && tSelf > 20.0f && OceanStateIn[cell].y < 0.5f)
            ? ArcIn[cell]
            : 0.0f;

        if (arcVal > 0.05f)
        {
            for (uint k = 0u; k < keptCount; ++k)
            {
                const float curLip = UnpackLipKm(kept[k].PackedHalfs);
                const uint arcFamily = ((k & 1u) == 0u) ? 2u : 1u;
                kept[k].PackedHalfs = PackMarkerHalfs(timeMidMy, curLip);
                kept[k].Meta = PackMarkerMeta(arcFamily, true);

                if (arcVal > 0.20f)
                {
                    kept[k].F = float4(1.0f, 0.0f, 0.0f, 1.0f);
                }
            }
        }
    }

    // Step 7: Compact kept markers back into the tile slab (wait until all threads finish reads)
    gs_TilePrefix[lane] = keptCount;
    GroupMemoryBarrierWithGroupSync();

    if (lane == 0u)
    {
        uint running = 0u;

        for (uint i = 0u; i < k_MarkerTileCells; ++i)
        {
            const uint c = gs_TilePrefix[i];
            gs_TilePrefix[i] = running;
            running += c;
        }

        gs_TileScratch[0] = running;
        MarkerTileCountRW[tile] = running;
    }

    GroupMemoryBarrierWithGroupSync();

    const uint outStart = gs_TilePrefix[lane];
    const uint totalTileCount = gs_TileScratch[0];

    for (uint k = 0u; k < keptCount; ++k)
    {
        MarkerPoolRW[tileBase + outStart + k] = kept[k];
    }

    for (uint s = totalTileCount + lane; s < k_MarkerTileCapacity; s += k_MarkerTileCells)
    {
        MarkerPoolRW[tileBase + s].Meta = 0u;
    }

    // Step 8: Deterministic zero-atomic P2G rasterization (q_k, resurface_age_my, fold fields, Lip, raw Trait)
    if (keptCount == 0u)
    {
        for (uint f = 0u; f < k_MarkerFamilyCount; ++f)
        {
            RockFamilyOut[cell * k_MarkerFamilyCount + f] = 0.0f;
        }

        ResurfaceAgeOut[cell] = 0.0f;
        FoldFieldOut[cell] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        MarkerTraitRawOut[cell] = k_FamilyStiffness[4];
        LipRW[cell] = 0.0f;
        return;
    }

    float famCounts[k_MarkerFamilyCount];

    [unroll]
    for (uint f = 0u; f < k_MarkerFamilyCount; ++f)
    {
        famCounts[f] = 0.0f;
    }

    float3 b1, b2;
    BuildTangentBasis(cellPos, b1, b2);

    float sumAge = 0.0f;
    float sumLip = 0.0f;
    float c00 = 0.0f;
    float c01 = 0.0f;
    float c11 = 0.0f;

    for (uint k = 0u; k < keptCount; ++k)
    {
        const uint fam = min(kept[k].Meta & k_MarkerFamilyMask, k_MarkerFamilyCount - 1u);
        famCounts[fam] += 1.0f;
        sumAge += max(timeMidMy - UnpackResurfaceTimeMy(kept[k].PackedHalfs), 0.0f);
        sumLip += UnpackLipKm(kept[k].PackedHalfs);

        const float3 mp = OctDecode(kept[k].OctPos);
        float3 t1, t2;
        CubeTangentBasis(mp, t1, t2);
        const float3 e1 = kept[k].F.x * t1 + kept[k].F.z * t2;
        const float3 e2 = kept[k].F.y * t1 + kept[k].F.w * t2;

        const float e1x = dot(e1, b1);
        const float e1y = dot(e1, b2);
        const float e2x = dot(e2, b1);
        const float e2y = dot(e2, b2);

        c00 += e1x * e1x + e2x * e2x;
        c01 += e1x * e1y + e2x * e2y;
        c11 += e1y * e1y + e2y * e2y;
    }

    const float invCount = 1.0f / float(keptCount);
    float rawTrait = 0.0f;

    [unroll]
    for (uint f = 0u; f < k_MarkerFamilyCount; ++f)
    {
        const float w = famCounts[f] * invCount;
        RockFamilyOut[cell * k_MarkerFamilyCount + f] = w;
        rawTrait += w * k_FamilyStiffness[f];
    }

    ResurfaceAgeOut[cell] = sumAge * invCount;
    LipRW[cell] = min(sumLip * invCount, tSelf);
    MarkerTraitRawOut[cell] = rawTrait;

    c00 *= invCount;
    c01 *= invCount;
    c11 *= invCount;
    const float tr = c00 + c11;
    const float diff = c00 - c11;
    const float rad = sqrt(max(0.25f * diff * diff + c01 * c01, 0.0f));
    const float lamMax = max(0.5f * tr + rad, k_SmallEps);
    const float lamMin = max(0.5f * tr - rad, 0.0f);
    const float shortening = clamp(sqrt(lamMin), 0.0f, 1.0f);

    float2 vMax = float2(1.0f, 0.0f);

    if (rad > 1e-5f)
    {
        vMax = (abs(c01) > 1e-6f)
            ? normalize(float2(lamMax - c11, c01))
            : ((c00 >= c11) ? float2(1.0f, 0.0f) : float2(0.0f, 1.0f));
    }

    const float3 strike3 = normalize(vMax.x * b1 + vMax.y * b2);
    FoldFieldOut[cell] = float4(strike3, shortening);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MarkerSmoothTraitCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float tSelf = ThicknessIn[idx];

    if (tSelf <= k_MarkerAliveThickKm)
    {
        TraitRW[idx] = tSelf * k_FamilyStiffness[4];
        return;
    }

    const uint4 packedEdges = CellEdgesIn[idx];
    float sum = 0.70f * MarkerTraitRawIn[idx];
    float wSum = 0.70f;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint eIdx = UnpackEdgeIdx(packedEdges[k]);
        const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);

        if (ThicknessIn[nb] > k_MarkerAliveThickKm)
        {
            sum += 0.075f * MarkerTraitRawIn[nb];
            wSum += 0.075f;
        }
    }

    TraitRW[idx] = tSelf * clamp(sum / wSum, -1.0f, 1.0f);
}
