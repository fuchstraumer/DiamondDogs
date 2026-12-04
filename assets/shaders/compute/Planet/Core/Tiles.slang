implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;

// Sparse tile allocator passes. Full rules and design are in the readme.

// stage A, runs once at init: every (plate, tile) page entry maps to the pool tile of the same index, so the paged
// address equals the dense address plate * N + cell. The free stack stays empty: no tile is ever popped.
[shader("compute")][numthreads(64,1,1)]
void InitTilePageTableCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint entry = threadId.x;
    const uint entryCount = Globals.StepFrame.PlateCount * (Globals.StepFrame.PointCount >> TileCellShift);

    if (entry >= entryCount)
    {
        return;
    }

    TilePageTable.Store(entry, entry);
}

// runs once at init: pushes the unused pool tiles [InitialUsedTiles .. PoolTiles) onto the free stack
// in reverse order so the first pops are InitialUsedTiles, InitialUsedTiles + 1, ...
[shader("compute")][numthreads(64,1,1)]
void InitTilePoolCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint index = threadId.x;
    const uint poolTiles = Globals.StepFrame.PoolTiles;
    const uint usedTiles = min(Globals.StepFrame.InitialUsedTiles, poolTiles);
    const uint freeTiles = poolTiles - usedTiles;

    if (index == 0u)
    {
        TileAllocator.Store(TileSlotTop, int(freeTiles));
        TileAllocator.Store(TileSlotOverflow, 0);
        TileAllocator.Store(TileSlotReturned, 0);
    }

    if (index >= freeTiles)
    {
        return;
    }

    TileAllocator.Store(TileFreeBase + index, int(poolTiles - 1u - index));
}

/// end of each step, after last crust write. one thread per page entry takes a mapped tile
// with no live cells and clears it, unmaps it, and pushes it back to the free tiles list.
// threads below the returned count also push one returned tile back to the free list.
[shader("compute")][numthreads(64,1,1)]
void ReleaseEmptyTilesCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint entry = threadId.x;
    const uint entryCount = Globals.StepFrame.PlateCount * (Globals.StepFrame.PointCount >> TileCellShift);
    const uint returnedCount = uint(TileAllocator.Load(TileSlotReturned));

    if (entry < returnedCount)
    {
        const int slot = TileAllocator.Add(TileSlotTop, 1);
        const int returnedTile = TileAllocator.Load(TileFreeBase + Globals.StepFrame.PoolTiles + entry);
        TileAllocator.Store(TileFreeBase + uint(slot), returnedTile);
    }

    if (entry >= entryCount)
    {
        return;
    }

    const uint tile = TilePageTable.Load(entry);

    if (tile == NoTile)
    {
        return;
    }

    const uint firstCell = tile << TileCellShift;

    for (uint cellInTile = 0u; cellInTile < TileCells; ++cellInTile)
    {
        if (LoadCrustFlags(firstCell + cellInTile).IsAlive())
        {
            return;
        }
    }

    for (uint cellInTile = 0u; cellInTile < TileCells; ++cellInTile)
    {
        StoreCrustFlags(firstCell + cellInTile, 0u);
    }

    TilePageTable.Store(entry, NoTile);
    const int slot = TileAllocator.Add(TileSlotTop, 1);
    TileAllocator.Store(TileFreeBase + uint(slot), int(tile));
}
