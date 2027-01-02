implementing ContinuumSphere;
__include Sphere.Markers.Common;

// =============================================================================
// Per-Tile 2-Wave Bitonic Sort (8 keys/thread), Reseed/Prune, P2G, and Trait Smooth
// =============================================================================

internal void CompareSwapMarkerKey(inout uint hiA, inout uint loA, inout uint hiB, inout uint loB, bool ascending)
{
    const bool aGreater = (hiA > hiB) || (hiA == hiB && loA > loB);

    if (aGreater == ascending)
    {
        const uint tHi = hiA;
        const uint tLo = loA;
        hiA = hiB;
        loA = loB;
        hiB = tHi;
        loB = tLo;
    }
}

internal bool IsMarkerContentBefore(MarkerRecord a, MarkerRecord b)
{
    const uint wordsA[12] =
    {
        asuint(a.OctPos.x), asuint(a.OctPos.y),
        asuint(a.F.x), asuint(a.F.y), asuint(a.F.z), asuint(a.F.w),
        a.LipHalf, a.Meta, a.TerraneVolc, a.VolcHalfs, a.CoverHalfs, a.TectHalfs,
    };
    const uint wordsB[12] =
    {
        asuint(b.OctPos.x), asuint(b.OctPos.y),
        asuint(b.F.x), asuint(b.F.y), asuint(b.F.z), asuint(b.F.w),
        b.LipHalf, b.Meta, b.TerraneVolc, b.VolcHalfs, b.CoverHalfs, b.TectHalfs,
    };

    for (uint w = 0u; w < 12u; ++w)
    {
        if (wordsA[w] != wordsB[w])
        {
            return wordsA[w] < wordsB[w];
        }
    }

    return false;
}

// Markers that meet at one position stay together, and their slots come from an atomic counter. So their content
// decides the order. Each lane changes only the keys of its own cell.
internal void OrderTiedMarkersByContent(uint tileBase, uint cellStart, uint cellEnd)
{
    for (uint i = cellStart + 1u; i < cellEnd; ++i)
    {
        for (uint j = i; j > cellStart; --j)
        {
            const uint keyLo = gs_MarkerKeyLo[j];
            const uint previousLo = gs_MarkerKeyLo[j - 1u];
            const bool isTie = (gs_MarkerKeyHi[j] == gs_MarkerKeyHi[j - 1u])
                && ((keyLo & ~0x1FFu) == (previousLo & ~0x1FFu));

            if (!isTie)
            {
                break;
            }

            const MarkerRecord current = MarkerPoolRW[tileBase + (keyLo & 0x1FFu)];
            const MarkerRecord previous = MarkerPoolRW[tileBase + (previousLo & 0x1FFu)];

            if (!IsMarkerContentBefore(current, previous))
            {
                break;
            }

            gs_MarkerKeyLo[j] = previousLo;
            gs_MarkerKeyLo[j - 1u] = keyLo;
        }
    }
}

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

        FoldFieldOut[cell] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        MarkerHistoryOut[cell] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        VolcHistoryOut[cell] = float4(0.0f, -1.0f, 0.0f, 0.0f);
        TectHistoryOut[cell] = float4(0.0f, 0.0f, 0.0f, -1.0f);
        RockTimesOut[cell] = float4(0.0f, -1.0f, 0.0f, 0.0f);
        MarkerTraitRawOut[cell] = k_FamilyStiffness[4];
        LipRW[cell] = 0.0f;
        return;
    }

    const uint tileBase = poolTile * k_MarkerTileCapacity;

    // Step 1: Load 8 keys per thread (64 threads x 8 = 512 slots).
    // A 48-bit hash of OctPos orders the markers of a cell. The slot only names the marker.
    static const uint k_KeysPerThread = 8u;
    uint localKeyHi[k_KeysPerThread];
    uint localKeyLo[k_KeysPerThread];
    const uint localKeyStart = lane * k_KeysPerThread;

    [unroll]
    for (uint k = 0u; k < k_KeysPerThread; ++k)
    {
        const uint slot = localKeyStart + k;
        const MarkerRecord rec = MarkerPoolRW[tileBase + slot];

        if ((rec.Meta & k_MarkerAliveBit) != 0u)
        {
            const uint lc = HealpixVecToPix(OctDecode(rec.OctPos), Uniforms.Order) & 63u;
            uint h1, h2;
            HashOctPos(rec.OctPos, h1, h2);
            localKeyHi[k] = (lc << 25u) | (h1 & 0x01FFFFFFu);
            localKeyLo[k] = (h2 & 0xFFFFFE00u) | (slot & 0x1FFu);
        }
        else
        {
            localKeyHi[k] = 0xFFFFFFFFu;
            localKeyLo[k] = 0xFFFFFFFFu;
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
                    CompareSwapMarkerKey(localKeyHi[i], localKeyLo[i], localKeyHi[partner], localKeyLo[partner], ascending);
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
                    const uint valHi = localKeyHi[i];
                    const uint valLo = localKeyLo[i];
                    const uint partnerHi = WaveReadLaneAt(valHi, partnerLane);
                    const uint partnerLo = WaveReadLaneAt(valLo, partnerLane);
                    const bool partnerSmaller = (partnerHi < valHi) || (partnerHi == valHi && partnerLo < valLo);
                    const bool takePartner = (isLow == ascending)
                        ? partnerSmaller
                        : (!partnerSmaller && (partnerHi != valHi || partnerLo != valLo));
                    localKeyHi[i] = takePartner ? partnerHi : valHi;
                    localKeyLo[i] = takePartner ? partnerLo : valLo;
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
                        CompareSwapMarkerKey(localKeyHi[i], localKeyLo[i], localKeyHi[partner], localKeyLo[partner], ascending);
                    }
                }
            }
        }
    }

    // Flush wave-sorted blocks to LDS
    [unroll]
    for (uint k = 0u; k < k_KeysPerThread; ++k)
    {
        gs_MarkerKeyHi[localKeyStart + k] = localKeyHi[k];
        gs_MarkerKeyLo[localKeyStart + k] = localKeyLo[k];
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
                uint lowHi = gs_MarkerKeyHi[low];
                uint lowLo = gs_MarkerKeyLo[low];
                uint highHi = gs_MarkerKeyHi[high];
                uint highLo = gs_MarkerKeyLo[high];
                CompareSwapMarkerKey(lowHi, lowLo, highHi, highLo, ascending);
                gs_MarkerKeyHi[low] = lowHi;
                gs_MarkerKeyLo[low] = lowLo;
                gs_MarkerKeyHi[high] = highHi;
                gs_MarkerKeyLo[high] = highLo;
            }

            GroupMemoryBarrierWithGroupSync();
        }

        [unroll]
        for (uint k = 0u; k < k_KeysPerThread; ++k)
        {
            localKeyHi[k] = gs_MarkerKeyHi[localKeyStart + k];
            localKeyLo[k] = gs_MarkerKeyLo[localKeyStart + k];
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
                    const uint valHi = localKeyHi[i];
                    const uint valLo = localKeyLo[i];
                    const uint partnerHi = WaveReadLaneAt(valHi, partnerLane);
                    const uint partnerLo = WaveReadLaneAt(valLo, partnerLane);
                    const bool partnerSmaller = (partnerHi < valHi) || (partnerHi == valHi && partnerLo < valLo);
                    const bool takePartner = (isLow == ascending)
                        ? partnerSmaller
                        : (!partnerSmaller && (partnerHi != valHi || partnerLo != valLo));
                    localKeyHi[i] = takePartner ? partnerHi : valHi;
                    localKeyLo[i] = takePartner ? partnerLo : valLo;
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
                        CompareSwapMarkerKey(localKeyHi[i], localKeyLo[i], localKeyHi[partner], localKeyLo[partner], ascending);
                    }
                }
            }
        }

        [unroll]
        for (uint k = 0u; k < k_KeysPerThread; ++k)
        {
            gs_MarkerKeyHi[localKeyStart + k] = localKeyHi[k];
            gs_MarkerKeyLo[localKeyStart + k] = localKeyLo[k];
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
        const uint keyHi = gs_MarkerKeyHi[i];

        if (keyHi != 0xFFFFFFFFu)
        {
            const uint lc = (keyHi >> 25u) & 63u;

            if (i == 0u || ((gs_MarkerKeyHi[i - 1u] >> 25u) & 63u) != lc)
            {
                gs_CellStart[lc] = i;
            }

            if (i == (k_MarkerTileCapacity - 1u) || gs_MarkerKeyHi[i + 1u] == 0xFFFFFFFFu || ((gs_MarkerKeyHi[i + 1u] >> 25u) & 63u) != lc)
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
    OrderTiedMarkersByContent(tileBase, cStart, cEnd);

    const float tSelf = ThicknessIn[cell];
    // the buffer has thickness x damage
    const float dmgSelf = DamageIn[cell] / max(tSelf, k_TracerFloor);
    const float3 cellPos = CellPosIn[cell].xyz;
    const uint province = ProvinceOfCell(cell);

    gs_CellProtoSlot[lane] = (cCount > 0u) ? (gs_MarkerKeyLo[cStart] & 0x1FFu) : 0xFFFFFFFFu;
    GroupMemoryBarrierWithGroupSync();

    MarkerRecord kept[k_MarkerMaxPerCell];

    [unroll]
    for (uint initK = 0u; initK < k_MarkerMaxPerCell; ++initK)
    {
        kept[initK].F = float4(1.0f, 0.0f, 0.0f, 1.0f);
        kept[initK].OctPos = float2(0.0f, 0.0f);
        kept[initK].LipHalf = 0u;
        kept[initK].Meta = 0u;
        kept[initK].TerraneVolc = 0u;
        kept[initK].VolcHalfs = 0u;
        kept[initK].CoverHalfs = 0u;
        kept[initK].TectHalfs = 0u;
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
                const uint srcSlot = gs_MarkerKeyLo[pick] & 0x1FFu;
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
                const uint srcHash = HashUint(asuint(clone.OctPos.x) ^ (asuint(clone.OctPos.y) * 1664525u));
                clone.OctPos = OctEncode(JitterCellPosition(cell, srcHash ^ (keptCount * 73856093u + uint(timeMidMy * 10.0f)), cellPos));
                kept[keptCount] = clone;
            }
            else if (protoSlot != 0xFFFFFFFFu)
            {
                MarkerRecord clone = MarkerPoolRW[tileBase + protoSlot];
                const uint srcHash = HashUint(asuint(clone.OctPos.x) ^ (asuint(clone.OctPos.y) * 1664525u));
                clone.OctPos = OctEncode(JitterCellPosition(cell, srcHash ^ (keptCount * 73856093u + uint(timeMidMy * 10.0f)), cellPos));
                kept[keptCount] = clone;
            }
            else
            {
                // Newly crusted cell with no neighbor in this tile: default to mafic_volcanic (new L0 rift/spreading crust)
                const uint freshId = EventTerrane((province << 8u) ^ uint(timeMidMy * k_InvTerraneBirthMy) ^ 0x1A2B3C4Du);
                MarkerRecord fresh;
                fresh.F = float4(1.0f, 0.0f, 0.0f, 1.0f);
                fresh.OctPos = OctEncode(JitterCellPosition(cell, keptCount + uint(timeMidMy * 10.0f), cellPos));
                fresh.LipHalf = PackLipKm(0.0f);
                fresh.Meta = PackMarkerMetaFull(0u, true, tSelf, dmgSelf);
                fresh.TerraneVolc = PackTerraneVolc(freshId, k_VolcSourceRift, k_MetaGradeNone);
                fresh.VolcHalfs = PackVolcHalfs(timeMidMy, 1.0f);
                fresh.CoverHalfs = k_LandTimeSea << k_LandTimeShift;
                fresh.TectHalfs = PackTectHalfs(k_NoEruptionTimeMy, 0.0f, RandomLowGroundBit(freshId ^ (cell * 31u) ^ keptCount), 0u);
                kept[keptCount] = fresh;
            }

            keptCount += 1u;
        }

        // Update running maxima of burial thickness, fault damage, metamorphic grade, marine shelf cover,
        // orogeny episodes (with hysteresis), and cumulative rift extension for all live markers in this cell.
        // Stamp the surface-only exhumed metamorphic bit once unroofed by >= 15 km; column rockFamily stays
        // unchanged so cratons keep their stiffness and weak orogen belts stay weak (Wilson cycle).
        const float4 gradCell = CellGradIn[cell];
        const float divV = gradCell.x + gradCell.w;
        const float flexKm = FlexureOffsetIn[cell];
        const float oceanY = OceanStateIn[cell].y;
        const float elevKm = UnifiedElevationKm(
            tSelf,
            OceanElevIn[cell],
            oceanY,
            flexKm,
            DynamicTopoIn[cell] - SeaStateIn[0].y) - SeaStateIn[0].x;
        const bool isSubmergedShelf = (tSelf > 20.0f && elevKm < 0.0f && elevKm > k_ShelfFloorKm);
        const bool isWarmLat = (abs(cellPos.z) < 0.5f);
        // Active foreland troughs, convergent forearcs, and fault-damaged margins shed turbid clastics instead
        // of clear-water tropical carbonate platforms.
        const float clasticBias = max(
            max(saturate((-flexKm - 0.35f) / 0.75f), (oceanY > 0.5f || IsForearc(oceanY)) ? 0.85f : 0.0f),
            saturate((dmgSelf - 0.35f) / 0.50f));
        // Basin fill lies on top, so it goes first and is not wear of the crust.
        const float wornStepKm = max(WearStepIn[cell] - BasinFillIn[cell], 0.0f);
        const float laidKm = max(-WearStepIn[cell], 0.0f);
        const float shelfGrowthKm = (isSubmergedShelf && laidKm <= 0.0f) ? (Uniforms.DtMy * k_ShelfKmPerMy) : 0.0f;
        const float warmShare = isWarmLat ? (1.0f - clasticBias) : 0.0f;
        // Squeezed crust thickens, stretched crust thins, and an arc adds to it. This is before the wear.
        const float arcGrowth = (tSelf > k_OceanMarginKm && !IsForearc(OceanStateIn[cell].y))
            ? ArcGrowthAt(cell, tSelf)
            : 0.0f;
        const float scrapeGrowth = (tSelf > k_OceanMarginKm) ? ScrapeGrowthAt(cell, tSelf) : 0.0f;
        const float upliftNow = Uniforms.CrustBuoyancy * (arcGrowth + scrapeGrowth - (tSelf * divV));
        const float upliftKept = exp(-Uniforms.DtMy / k_UpliftMemoryMy);
        const uint stampNow = TimeStamp(timeMidMy);
        const float strainRate = EdotIn[cell];
        const float coldStrainStep = (strainRate > k_BreakingPerMy) ? (strainRate * Uniforms.DtMy) : 0.0f;
        const float coldStrainKept = exp(-wornStepKm * Uniforms.InvColdRockKm);
        const bool enterOrogeny = (divV < -0.008f && tSelf > 42.0f);
        const bool exitOrogeny = (divV > -0.002f || tSelf < 38.0f);
        const float extInc = (tSelf > 6.0f && tSelf < 44.0f && divV > 0.015f)
            ? ((divV - 0.015f) * Uniforms.DtMy)
            : 0.0f;
        // Basin inversion: strong continental compression heals previously opened rift extension.
        const float extInvDecay = (tSelf > 36.0f && divV < -0.005f)
            ? exp((divV + 0.005f) * Uniforms.DtMy * 2.5f)
            : 1.0f;

        for (uint k = 0u; k < keptCount; ++k)
        {
            uint metaK = UpdateMarkerMetaPeaks(kept[k].Meta, tSelf, dmgSelf);
            const float peakT = DecodePeakThick(metaK);
            const float peakD = DecodePeakDamage(metaK);

            if ((peakT - tSelf) >= k_ExhumationMetaKm)
            {
                metaK |= k_MetaExhumedBit;
            }

            // Time of the last mountain building, with a bit of hysteresis
            float lastOrogMy = UnpackLastOrogenyTimeMy(kept[k].TectHalfs);
            float peakExt = min(UnpackPeakExtension(kept[k].TectHalfs) * extInvDecay + extInc, 8.0f);
            const bool wasInOrog = (metaK & k_MetaInOrogenyBit) != 0u;

            if (enterOrogeny)
            {
                metaK |= k_MetaInOrogenyBit;
                lastOrogMy = timeMidMy;
            }
            else if (exitOrogeny && wasInOrog)
            {
                metaK &= ~k_MetaInOrogenyBit;
            }

            const uint ditherSeed = HashUint(
                asuint(kept[k].OctPos.x) ^ (asuint(kept[k].OctPos.y) * 1664525u) ^ asuint(timeMidMy));
            kept[k].Meta = (extInc > 0.0f) ? ReplaceHotTime(metaK, stampNow) : metaK;
            const float uplift = lerp(upliftNow, UnpackUplift(kept[k].LipHalf), upliftKept);
            kept[k].LipHalf = ReplaceUplift(kept[k].LipHalf, uplift, ditherSeed);
            kept[k].TectHalfs = PackTectHalfs(lastOrogMy, peakExt, kept[k].TectHalfs & k_LowGroundBit, ditherSeed);

            // Regional burial metamorphic grade (strictly 2-bit P-T grade 0..3; contact aureoles are detail-pass only)
            uint regGrade = k_MetaGradeNone;

            if (peakT >= 68.0f)
            {
                regGrade = k_MetaGradeGranulite;
            }
            else if (peakT >= 54.0f)
            {
                regGrade = k_MetaGradeAmphibolite;
            }
            else if (peakT >= 42.0f || (peakT >= 36.0f && peakD >= 0.45f))
            {
                regGrade = k_MetaGradeGreenschist;
            }

            const uint nextGrade = max(UnpackMetaGrade(kept[k].TerraneVolc), regGrade);
            const float wornKm = UnpackWornKm(kept[k].TerraneVolc) + wornStepKm;
            kept[k].TerraneVolc = ReplaceGradeAndWorn(kept[k].TerraneVolc, nextGrade, wornKm, ditherSeed);

            const float coldStrain = (UnpackColdStrain(kept[k].VolcHalfs) * coldStrainKept) + coldStrainStep;
            kept[k].VolcHalfs = ReplaceColdStrain(kept[k].VolcHalfs, coldStrain, ditherSeed);

            // Wear takes shelf rock first. The sea lays down what the planet wore off elsewhere, and grows its own rock where none arrives.
            const float shelfBefore = UnpackWarmCarbonateKm(kept[k].CoverHalfs) + UnpackCoolClasticKm(kept[k].CoverHalfs);
            const float shelfLeft = max(shelfBefore - wornStepKm, 0.0f) / max(shelfBefore, k_SmallEps);
            const float warmCov = (UnpackWarmCarbonateKm(kept[k].CoverHalfs) * shelfLeft) + (shelfGrowthKm * warmShare);
            const float coolCov = (UnpackCoolClasticKm(kept[k].CoverHalfs) * shelfLeft) + (shelfGrowthKm * (1.0f - warmShare)) + laidKm;
            const uint landBefore = UnpackLandTime(kept[k].CoverHalfs);
            const uint landTime = (elevKm <= 0.0f) ? k_LandTimeSea : ((landBefore == k_LandTimeSea) ? stampNow : landBefore);
            kept[k].CoverHalfs = PackCover(warmCov, coolCov, landTime, ditherSeed);
        }

        // Active continental rift volcanism (decompression melting in extending, fault-damaged crust, e.g. East
        // African Rift / Basin & Range). Label-only so crustal stiffness (Trait) stays unchanged.
        if (tSelf > 6.0f && tSelf < 42.0f)
        {
            const float riftIntensity = saturate((divV - 0.025f) / 0.12f) * saturate((dmgSelf - 0.15f) / 0.45f);

            if (riftIntensity > 0.05f)
            {
                for (uint k = 0u; k < keptCount; ++k)
                {
                    kept[k].Meta &= ~k_MetaExhumedBit;
                    kept[k].TerraneVolc = ReplaceVolcSource(kept[k].TerraneVolc, k_VolcSourceRift);
                    kept[k].VolcHalfs = ReplaceEruption(kept[k].VolcHalfs, timeMidMy, riftIntensity);
                    kept[k].Meta = ReplaceHotTime(kept[k].Meta, stampNow);
                }
            }
        }

        // LIPs always write lipKm cover; basement q_k, terraneId, peaks,
        // and F reset only when basalt dominates the crustal column (thick rift trap / oceanic plateau).
        const float lipAdded = (lipStepFrac > 0.0f) ? (LipDepositIn[cell] * lipStepFrac) : 0.0f;

        if (lipAdded > 1e-4f)
        {
            const uint lipTerraneId = EventTerrane(uint(timeMidMy * 0.1f) ^ 0x55AA33CCu);
            const float lipIntensity = max(saturate(lipAdded / 0.15f), 0.35f);

            for (uint k = 0u; k < keptCount; ++k)
            {
                const float newLip = min(UnpackLipKm(kept[k].LipHalf) + lipAdded, 60.0f);
                kept[k].LipHalf = ReplaceLipKm(kept[k].LipHalf, newLip);

                if (newLip >= 0.25f)
                {
                    kept[k].Meta &= ~k_MetaExhumedBit;
                    kept[k].TerraneVolc = ReplaceVolcSource(kept[k].TerraneVolc, k_VolcSourceLip);
                    kept[k].VolcHalfs = ReplaceEruption(kept[k].VolcHalfs, timeMidMy, lipIntensity);
                    kept[k].Meta = ReplaceHotTime(kept[k].Meta, stampNow);
                }

                if (newLip >= 0.5f * tSelf)
                {
                    const uint orogBits = kept[k].Meta & (k_MetaInOrogenyBit | k_HotTimeBits);
                    kept[k].Meta = PackMarkerMetaFull(0u, true, tSelf, 0.0f) | orogBits;
                    kept[k].TerraneVolc = PackTerraneVolc(lipTerraneId, k_VolcSourceLip, k_MetaGradeNone);
                    kept[k].VolcHalfs = PackVolcHalfs(timeMidMy, lipIntensity);
                    kept[k].CoverHalfs &= k_LandTimeBits;
                    kept[k].F = float4(1.0f, 0.0f, 0.0f, 1.0f);
                }
            }
        }

        // Pulsed hotspot tracks stamp mafic_volcanic (0) on ocean/thin crust (Hawaii/Iceland) and
        // felsic_volcanic (1) on thick continental crust (Yellowstone / Snake River Plain), updating
        // terraneId per volcanic bead.
        const float2 hsDep = HotspotDepositIn[cell];
        const float hsAdded = hsDep.x;

        if (hsAdded >= 0.02f)
        {
            const uint hsTag = uint(hsDep.y + 0.5f);
            const uint hsFamily = (tSelf < 24.0f) ? 0u : 1u;
            const uint hsTerraneId = EventTerrane((hsTag * 2654435761u) ^ 0x3C6EF372u);
            const float hsIntensity = saturate(hsAdded / 0.12f);

            for (uint k = 0u; k < keptCount; ++k)
            {
                kept[k].Meta &= ~k_MetaExhumedBit;
                kept[k].TerraneVolc = ReplaceVolcSource(kept[k].TerraneVolc, k_VolcSourceHotspot);
                kept[k].VolcHalfs = ReplaceEruption(kept[k].VolcHalfs, timeMidMy, hsIntensity);
                kept[k].Meta = ReplaceHotTime(kept[k].Meta, stampNow);

                if (hsAdded >= 0.08f || tSelf < 18.0f)
                {
                    const uint orogBits = kept[k].Meta & (k_MetaInOrogenyBit | k_HotTimeBits);
                    kept[k].Meta = PackMarkerMetaFull(hsFamily, true, tSelf, 0.0f) | orogBits;
                    kept[k].TerraneVolc = PackTerraneVolc(hsTerraneId, k_VolcSourceHotspot, k_MetaGradeNone);
                    kept[k].VolcHalfs = PackVolcHalfs(timeMidMy, hsIntensity);
                    kept[k].CoverHalfs &= k_LandTimeBits;
                    kept[k].F = float4(1.0f, 0.0f, 0.0f, 1.0f);
                }
            }
        }

        // Basin infill is a thin cover: it stays in the BasinFill field and never sets the marker family, because the
        // family sets the stiffness (Trait) of the whole crustal column.

        // Arcs replace basement provenance + reset F in the
        // core magmatic arc (granitic/felsic split by deterministic OctPos hash, not slot parity).
        const float arcVal = (Uniforms.ArcDepositRate > 0.0f && tSelf > 20.0f && !IsForearc(OceanStateIn[cell].y))
            ? ArcStrengthAt(cell)
            : 0.0f;
        const float arcCapFactor = saturate((78.0f - tSelf) / 42.0f);

        if (arcVal > 0.05f && arcCapFactor > 0.01f)
        {
            const uint arcTerraneId = EventTerrane((province << 6u) ^ uint(timeMidMy * k_InvTerraneBirthMy) ^ 0x77EE1122u);
            const float arcIntensity = saturate((arcVal * arcCapFactor) / 0.40f);

            for (uint k = 0u; k < keptCount; ++k)
            {
                kept[k].Meta &= ~k_MetaExhumedBit;
                kept[k].TerraneVolc = ReplaceVolcSource(kept[k].TerraneVolc, k_VolcSourceArc);
                kept[k].VolcHalfs = ReplaceEruption(kept[k].VolcHalfs, timeMidMy, arcIntensity);
                kept[k].Meta = ReplaceHotTime(kept[k].Meta, stampNow);

                if (arcVal > 0.20f)
                {
                    uint h1, h2;
                    HashOctPos(kept[k].OctPos, h1, h2);
                    const uint arcFamily = ((h1 & 1u) == 0u) ? 2u : 1u;
                    const uint orogBits = kept[k].Meta & (k_MetaInOrogenyBit | k_HotTimeBits);
                    kept[k].Meta = PackMarkerMetaFull(arcFamily, true, tSelf, 0.0f) | orogBits;
                    kept[k].TerraneVolc = PackTerraneVolc(arcTerraneId, k_VolcSourceArc, k_MetaGradeNone);
                    kept[k].VolcHalfs = PackVolcHalfs(timeMidMy, arcIntensity);
                    kept[k].CoverHalfs &= k_LandTimeBits;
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

    // Step 8: Deterministic zero-atomic P2G rasterization (q_k, fold fields, Lip, raw Trait)
    if (keptCount == 0u)
    {
        for (uint f = 0u; f < k_MarkerFamilyCount; ++f)
        {
            RockFamilyOut[cell * k_MarkerFamilyCount + f] = 0.0f;
        }

        FoldFieldOut[cell] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        MarkerHistoryOut[cell] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        VolcHistoryOut[cell] = float4(0.0f, -1.0f, 0.0f, 0.0f);
        TectHistoryOut[cell] = float4(0.0f, 0.0f, 0.0f, -1.0f);
        RockTimesOut[cell] = float4(0.0f, -1.0f, 0.0f, 0.0f);
        MarkerTraitRawOut[cell] = k_FamilyStiffness[4];
        LipRW[cell] = 0.0f;
        return;
    }

    float colFamCounts[k_MarkerFamilyCount];
    float surfFamCounts[k_MarkerFamilyCount];

    [unroll]
    for (uint f = 0u; f < k_MarkerFamilyCount; ++f)
    {
        colFamCounts[f] = 0.0f;
        surfFamCounts[f] = 0.0f;
    }

    float3 b1, b2;
    BuildTangentBasis(cellPos, b1, b2);

    float sumLip = 0.0f;
    float sumPeakDmg = 0.0f;
    float sumWarmCov = 0.0f;
    float sumCoolCov = 0.0f;
    float sumPeakExt = 0.0f;
    float sumLowGround = 0.0f;
    float sumWornKm = 0.0f;
    float sumUplift = 0.0f;
    float sumLandMy = 0.0f;
    float landCount = 0.0f;
    float sumHotMy = 0.0f;
    float sumColdStrain = 0.0f;
    float c00 = 0.0f;
    float c01 = 0.0f;
    float c11 = 0.0f;

    uint bestTerrane = UnpackTerraneId(kept[0].TerraneVolc);
    uint bestTerraneCount = 0u;
    uint dominantVolcSource = k_VolcSourceNone;
    float mostRecentEruptionMy = -1.0f;
    float dominantVolcIntensity = 0.0f;
    uint maxMetaGrade = k_MetaGradeNone;
    float mostRecentOrogenyMy = -1.0f;

    for (uint k = 0u; k < keptCount; ++k)
    {
        const uint metaK = kept[k].Meta;
        const uint colFam = min(metaK & k_MarkerFamilyMask, k_MarkerFamilyCount - 1u);
        const uint surfFam = ((metaK & k_MetaExhumedBit) != 0u) ? 6u : colFam;
        colFamCounts[colFam] += 1.0f;
        surfFamCounts[surfFam] += 1.0f;
        sumLip += UnpackLipKm(kept[k].LipHalf);
        sumPeakDmg += DecodePeakDamage(metaK);
        sumWarmCov += UnpackWarmCarbonateKm(kept[k].CoverHalfs);
        sumCoolCov += UnpackCoolClasticKm(kept[k].CoverHalfs);
        sumPeakExt += UnpackPeakExtension(kept[k].TectHalfs);
        sumLowGround += float(kept[k].TectHalfs >> 31u);
        sumWornKm += UnpackWornKm(kept[k].TerraneVolc);
        sumUplift += UnpackUplift(kept[k].LipHalf);
        const uint landTimeK = UnpackLandTime(kept[k].CoverHalfs);
        sumLandMy += (landTimeK == k_LandTimeSea) ? 0.0f : max(timeMidMy - float(landTimeK), 0.0f);
        landCount += (landTimeK == k_LandTimeSea) ? 0.0f : 1.0f;
        sumHotMy += max(timeMidMy - float(UnpackHotTime(metaK)), 0.0f);
        sumColdStrain += UnpackColdStrain(kept[k].VolcHalfs);
        maxMetaGrade = max(maxMetaGrade, UnpackMetaGrade(kept[k].TerraneVolc));
        mostRecentOrogenyMy = max(mostRecentOrogenyMy, UnpackLastOrogenyTimeMy(kept[k].TectHalfs));

        const uint idK = UnpackTerraneId(kept[k].TerraneVolc);
        uint idCount = 0u;

        for (uint j = 0u; j < keptCount; ++j)
        {
            if (UnpackTerraneId(kept[j].TerraneVolc) == idK)
            {
                idCount += 1u;
            }
        }

        if (idCount > bestTerraneCount)
        {
            bestTerraneCount = idCount;
            bestTerrane = idK;
        }

        const uint volcSrcK = UnpackVolcSource(kept[k].TerraneVolc);

        if (volcSrcK != k_VolcSourceNone)
        {
            const float eruptTimeK = UnpackLastEruptionTimeMy(kept[k].VolcHalfs);
            const float eruptIntK = UnpackVolcIntensity(kept[k].VolcHalfs);

            if (dominantVolcSource == k_VolcSourceNone
                || eruptTimeK > mostRecentEruptionMy
                || (eruptTimeK == mostRecentEruptionMy && eruptIntK > dominantVolcIntensity))
            {
                dominantVolcSource = volcSrcK;
                mostRecentEruptionMy = eruptTimeK;
                dominantVolcIntensity = eruptIntK;
            }
        }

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
        RockFamilyOut[cell * k_MarkerFamilyCount + f] = surfFamCounts[f] * invCount;
        rawTrait += (colFamCounts[f] * invCount) * k_FamilyStiffness[f];
    }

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
    MarkerHistoryOut[cell] = float4(
        float(bestTerrane),
        sumPeakDmg * invCount,
        sumColdStrain * invCount,
        float(maxMetaGrade));
    VolcHistoryOut[cell] = float4(
        float(dominantVolcSource),
        (dominantVolcSource != k_VolcSourceNone) ? mostRecentEruptionMy : -1.0f,
        (dominantVolcSource != k_VolcSourceNone) ? dominantVolcIntensity : 0.0f,
        sumWornKm * invCount);
    TectHistoryOut[cell] = float4(
        sumWarmCov * invCount,
        sumCoolCov * invCount,
        sumPeakExt * invCount,
        mostRecentOrogenyMy);
    RockTimesOut[cell] = float4(
        sumUplift * invCount,
        (landCount > 0.0f) ? (sumLandMy / landCount) : -1.0f,
        sumHotMy * invCount,
        sumLowGround * invCount);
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
