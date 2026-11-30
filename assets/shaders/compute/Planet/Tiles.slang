implementing PlanetLab;
__include Buffers;

// Sparse tile allocator passes. Full rules and design are in the readme.

// runs once at init, stack order is fixed so that first pops are monotonic
[shader("compute")][numthreads(64,1,1)]
void InitTilePoolCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint index = threadId.x;
    const uint poolTiles = StepParams.PoolTiles;

    if (index == 0u)
    {
        TileAllocator.Store(TileSlotTop, int(poolTiles));
        TileAllocator.Store(TileSlotOverflow, 0);
        TileAllocator.Store(TileSlotReturned, 0);
    }

    if (index >= poolTiles)
    {
        return;
    }

    FreeTiles.Store(index, poolTiles - 1u - index);
}

/// end of each step, after last crust write. one thread per page entry takes a mapped tile
// with no live cells and clears it, unmaps it, and pushes it back to the free tiles list.
// threads below the returned count also push one returned tile back to the free list.
[shader("compute")][numthreads(64,1,1)]
void ReleaseEmptyTilesCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint entry = threadId.x;
    const uint entryCount = StepParams.PlateCount * (StepParams.PointCount >> TileCellShift);
    const uint returnedCount = uint(TileAllocator.Load(TileSlotReturned));

    if (entry < returnedCount)
    {
        const int slot = TileAllocator.Add(TileSlotTop, 1);
        FreeTiles.Store(uint(slot), ReturnedTiles.Load(entry));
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
    FreeTiles.Store(uint(slot), tile);
}