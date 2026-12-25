implementing ContinuumSphere;
__include Sphere.Markers.Common;

// =============================================================================
// Sparse 8x8 Tile Pool Allocator: Init, Seed, Frame Clear, Alloc, and Release
// =============================================================================

internal uint TryAllocPoolTile()
{
    int curTop = MarkerAllocatorRW[k_AllocSlotFreeTop];

    while (curTop > 0)
    {
        int orig = 0;
        InterlockedCompareExchange(MarkerAllocatorRW[k_AllocSlotFreeTop], curTop, curTop - 1, orig);

        if (orig == curTop)
        {
            return uint(MarkerAllocatorRW[k_AllocFreeBase + uint(curTop - 1)]);
        }

        curTop = orig;
    }

    InterlockedAdd(MarkerAllocatorRW[k_AllocSlotOverflow], 1);
    return k_MarkerNoTile;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MarkerInitPoolCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;
    const uint tileCount = Uniforms.CellCount >> k_MarkerTileShift;
    const uint poolTiles = Uniforms.MarkerPoolTiles;

    if (idx == 0u)
    {
        MarkerAllocatorRW[k_AllocSlotFreeTop] = int(poolTiles);
        MarkerAllocatorRW[k_AllocSlotOverflow] = 0;
        MarkerAllocatorRW[k_AllocSlotMigrateCount] = 0;
        MarkerAllocatorRW[k_AllocSlotLostCount] = 0;
    }

    if (idx < poolTiles)
    {
        MarkerAllocatorRW[k_AllocFreeBase + idx] = int(poolTiles - 1u - idx);
    }

    if (idx < tileCount)
    {
        MarkerPageTableRW[idx] = k_MarkerNoTile;
        MarkerTileCountRW[idx] = 0u;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void MarkerSeedTilesCS(uint3 groupId : SV_GroupID, uint3 laneId : SV_GroupThreadID)
{
    const uint tile = groupId.x;
    const uint lane = laneId.x;
    const uint tileCount = Uniforms.CellCount >> k_MarkerTileShift;

    if (tile >= tileCount)
    {
        return;
    }

    const uint cell = (tile << k_MarkerTileShift) | lane;
    const float tSelf = ThicknessIn[cell];
    const bool hasCrust = (tSelf > k_MarkerSeedThickKm);

    gs_TilePrefix[lane] = hasCrust ? k_MarkerSeedPerCell : 0u;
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
        uint poolTile = k_MarkerNoTile;

        if (running > 0u)
        {
            poolTile = TryAllocPoolTile();

            if (poolTile != k_MarkerNoTile)
            {
                MarkerPageTableRW[tile] = poolTile;
                MarkerTileCountRW[tile] = running;
            }
        }

        gs_TileScratch[1] = poolTile;
    }

    GroupMemoryBarrierWithGroupSync();

    const uint totalInTile = gs_TileScratch[0];
    const uint poolTile = gs_TileScratch[1];
    const uint outStart = gs_TilePrefix[lane];

    if (poolTile == k_MarkerNoTile)
    {
        for (uint f = 0u; f < k_MarkerFamilyCount; ++f)
        {
            RockFamilyOut[cell * k_MarkerFamilyCount + f] = 0.0f;
        }

        ResurfaceAgeOut[cell] = 0.0f;
        FoldFieldOut[cell] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        MarkerHistoryOut[cell] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        VolcHistoryOut[cell] = float4(0.0f, -1.0f, 0.0f, 0.0f);
        TectHistoryOut[cell] = float4(0.0f, 0.0f, 0.0f, -1.0f);
        MarkerTraitRawOut[cell] = k_FamilyStiffness[4];
        return;
    }

    const uint tileBase = poolTile * k_MarkerTileCapacity;

    if (hasCrust)
    {
        const float3 r = CellPosIn[cell].xyz;
        const float traitNorm = clamp(TraitIn[cell] / max(tSelf, k_TracerFloor), -1.0f, 1.0f);
        const float lipVal = LipIn[cell];
        const bool isOceanicPlateau = (lipVal >= 0.5f * tSelf);
        const uint family = isOceanicPlateau ? 0u : InitialFamilyFromTrait(traitNorm);
        const uint province = CoarseProvinceOfCell(cell);
        float initResurfaceTimeMy = InitialResurfaceTimeMy(province, family);

        if (isOceanicPlateau)
        {
            const uint h = HashUint((province << 4u) ^ 0x511E721Au);
            const float u = float(h & 0xFFFFu) / 65535.0f;
            initResurfaceTimeMy = -(20.0f + 70.0f * u);
        }

        const uint packedHalfs = PackMarkerHalfs(initResurfaceTimeMy, lipVal);
        const uint terraneId = isOceanicPlateau
            ? (1u + (HashUint((province << 4u) ^ 0x511E721Au) % k_MetaTerraneMask))
            : (1u + (HashUint((province << 4u) | family) % k_MetaTerraneMask));
        const uint meta = PackMarkerMetaFull(family, true, tSelf, r.z, 0.0f);
        const uint terraneVolc = PackTerraneVolc(terraneId, k_VolcSourceNone, k_MetaGradeNone);
        const uint volcHalfs = PackVolcHalfs(k_NoEruptionTimeMy, 0.0f);
        const uint tectHalfs = PackTectHalfs(k_NoEruptionTimeMy, 0.0f, 0u);

        [unroll]
        for (uint k = 0u; k < k_MarkerSeedPerCell; ++k)
        {
            MarkerRecord rec;
            rec.F = float4(1.0f, 0.0f, 0.0f, 1.0f);
            rec.OctPos = OctEncode(JitterCellPosition(cell, k, r));
            rec.PackedHalfs = packedHalfs;
            rec.Meta = meta;
            rec.TerraneVolc = terraneVolc;
            rec.VolcHalfs = volcHalfs;
            rec.CoverHalfs = 0u;
            rec.TectHalfs = tectHalfs;
            MarkerPoolRW[tileBase + outStart + k] = rec;
        }

        for (uint f = 0u; f < k_MarkerFamilyCount; ++f)
        {
            RockFamilyOut[cell * k_MarkerFamilyCount + f] = (f == family) ? 1.0f : 0.0f;
        }

        ResurfaceAgeOut[cell] = max(-initResurfaceTimeMy, 0.0f);
        FoldFieldOut[cell] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        MarkerHistoryOut[cell] = float4(float(terraneId), DecodePeakThick(meta), DecodePaleoSinLat(meta), 0.0f);
        VolcHistoryOut[cell] = float4(0.0f, -1.0f, 0.0f, 0.0f);
        TectHistoryOut[cell] = float4(0.0f, 0.0f, 0.0f, -1.0f);
        MarkerTraitRawOut[cell] = k_FamilyStiffness[family];
    }
    else
    {
        for (uint f = 0u; f < k_MarkerFamilyCount; ++f)
        {
            RockFamilyOut[cell * k_MarkerFamilyCount + f] = 0.0f;
        }

        ResurfaceAgeOut[cell] = 0.0f;
        FoldFieldOut[cell] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        MarkerHistoryOut[cell] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        VolcHistoryOut[cell] = float4(0.0f, -1.0f, 0.0f, 0.0f);
        TectHistoryOut[cell] = float4(0.0f, 0.0f, 0.0f, -1.0f);
        MarkerTraitRawOut[cell] = k_FamilyStiffness[4];
    }

    for (uint s = totalInTile + lane; s < k_MarkerTileCapacity; s += k_MarkerTileCells)
    {
        MarkerPoolRW[tileBase + s].Meta = 0u;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MarkerClearFrameCS(uint3 tid : SV_DispatchThreadID)
{
    const uint tile = tid.x;
    const uint tileCount = Uniforms.CellCount >> k_MarkerTileShift;

    if (tile == 0u)
    {
        MarkerAllocatorRW[k_AllocSlotMigrateCount] = 0;
    }

    if (tile >= tileCount)
    {
        return;
    }

    uint need = 0u;

    if (MarkerPageTableIn[tile] == k_MarkerNoTile)
    {
        const uint baseCell = tile << k_MarkerTileShift;

        for (uint k = 0u; k < k_MarkerTileCells; ++k)
        {
            if (ThicknessIn[baseCell + k] > k_MarkerSeedThickKm)
            {
                need = 1u;
                break;
            }
        }
    }

    MarkerTileNeedRW[tile] = need;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MarkerAllocTilesCS(uint3 tid : SV_DispatchThreadID)
{
    const uint tile = tid.x;
    const uint tileCount = Uniforms.CellCount >> k_MarkerTileShift;

    if (tile >= tileCount)
    {
        return;
    }

    if (MarkerTileNeedIn[tile] == 0u || MarkerPageTableRW[tile] != k_MarkerNoTile)
    {
        return;
    }

    const uint poolTile = TryAllocPoolTile();

    if (poolTile != k_MarkerNoTile)
    {
        MarkerPageTableRW[tile] = poolTile;
        MarkerTileCountRW[tile] = 0u;

        const uint tileBase = poolTile * k_MarkerTileCapacity;

        for (uint s = 0u; s < k_MarkerTileCapacity; ++s)
        {
            MarkerPoolRW[tileBase + s].Meta = 0u;
        }
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MarkerReleaseEmptyTilesCS(uint3 tid : SV_DispatchThreadID)
{
    const uint tile = tid.x;
    const uint tileCount = Uniforms.CellCount >> k_MarkerTileShift;

    if (tile >= tileCount)
    {
        return;
    }

    const uint poolTile = MarkerPageTableRW[tile];

    if (poolTile == k_MarkerNoTile || MarkerTileCountIn[tile] != 0u)
    {
        return;
    }

    MarkerPageTableRW[tile] = k_MarkerNoTile;
    int slot = 0;
    InterlockedAdd(MarkerAllocatorRW[k_AllocSlotFreeTop], 1, slot);
    MarkerAllocatorRW[k_AllocFreeBase + uint(slot)] = int(poolTile);
}
