implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;

internal static const uint JfaGroupSize = 256u;
internal static const uint JfaPlateShift = 26u;
// this caps our order at 11, but we already are peaking at order 9
internal static const uint JfaSeedMask = 0x03FFFFFFu;
internal static const uint JfaNoSeed = JfaSeedMask; // noseed value is represented by all bits set within the seed mask
internal static const uint JfaNoPlate = 0x3Fu;
internal static const uint JfaEmptyWord = 0xFFFFFFFFu;

internal uint PackJfaWord(in uint plateID, in uint seedPixel)
{
    return (plateID << JfaPlateShift) | (seedPixel & JfaSeedMask);
}

// .x = PlateID, .y = SeedPixel
internal uint2 UnpackJfaWord(in uint word)
{
    const uint plateID = (word >> JfaPlateShift) & JfaNoPlate;
    const uint seedPixel = word & JfaSeedMask;
    return uint2(plateID, seedPixel);
}

groupshared uint gs_JfaTileContinental;

internal bool IsOwnerCellContinental(in int plate, in int cell)
{
    if (plate < 0 || cell < 0)
    {
        return false;
    }

    return LoadCrustFlagsIn(PlateCellReadAddress(uint(plate), uint(cell), Globals.StepFrame.PointCount)).IsContinental();
}

// Seeds world-grid JFA buffer from OwnersIn + FrontDatain. Stamps every owned pixels plateId into
// top 6 bits so JfaStepCS won't need to read OnwersIn again.
// One group is one 16x16 Morton tile (from order 3 up, PointCount is a multiple of 256), so the group also writes the tile's
// continental flag for the tail's cull test. No early return: every thread must reach the barriers.
[shader("compute")][numthreads(JfaGroupSize, 1, 1)]
void JfaSeedFrontsCS(uint3 threadID : SV_DispatchThreadID, uint3 groupID : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    const uint pixel = threadID.x;

    if (groupIndex == 0u)
    {
        gs_JfaTileContinental = 0u;
    }

    GroupMemoryBarrierWithGroupSync();

    // Below order 3 the grid has fewer than 256 pixels, so part of the one group is out of range.
    if (pixel < Globals.StepFrame.PointCount)
    {
        const OwnersData owners = LoadOwnersIn(pixel);
        const int bestPlate = owners.GetBestPlate();
        uint word = JfaEmptyWord;

        if (bestPlate >= 0)
        {
            const uint frontType = FrontTypesIn.Load(pixel);
            const uint seed = (frontType != FrontTypeNone) ? pixel : JfaNoSeed;
            word = PackJfaWord(uint(bestPlate), seed);
        }

        FrontJfaOut.Store(pixel, word);

        const bool continental = IsOwnerCellContinental(bestPlate, owners.GetBestCell()) ||
                                 IsOwnerCellContinental(owners.GetSecondPlate(), owners.GetSecondCell());
        if (continental)
        {
            InterlockedOr(gs_JfaTileContinental, 1u);
        }
    }

    GroupMemoryBarrierWithGroupSync();

    if (groupIndex == 0u)
    {
        JfaTileFlags.Store(groupID.x, gs_JfaTileContinental);
    }
}

// Writes the octahedral position of each world pixel centre. Runs once at init (positions never change).
[shader("compute")][numthreads(JfaGroupSize, 1, 1)]
void BuildPositionOctCS(uint3 threadID : SV_DispatchThreadID)
{
    const uint pixel = threadID.x;
    if (pixel >= Globals.StepFrame.PointCount)
    {
        return;
    }

    PositionOct.Store(pixel, OctEncodeUnit(HealpixPixToVec(pixel, Globals.StepFrame.HealpixOrder)));
}

internal float3 LoadJfaPosition(in uint pixel)
{
    return OctDecodeUnit(PositionOctIn.Load(pixel));
}

internal void TestJfaCandidate(in uint neighborPacked,
                               in uint selfPlate,
                               in uint pixel,
                               inout bool haveWorldPos,
                               inout float3 worldPos,
                               inout float bestCosine,
                               inout uint bestSeed)
{
    const uint2 neighborWord = UnpackJfaWord(neighborPacked);
    const uint neighborPlate = neighborWord.x;
    const uint neighborSeed = neighborWord.y;
    if (neighborPlate != selfPlate || neighborSeed == JfaNoSeed || neighborSeed == bestSeed)
    {
        return;
    }

    if (!haveWorldPos)
    {
        worldPos = LoadJfaPosition(pixel);
        bestCosine = (bestSeed != JfaNoSeed) ? dot(worldPos, LoadJfaPosition(bestSeed)) : -2.0f;
        haveWorldPos = true;
    }

    const float candidateCosine = dot(worldPos, LoadJfaPosition(neighborSeed));
    if (candidateCosine > bestCosine || (candidateCosine == bestCosine && neighborSeed < bestSeed))
    {
        bestCosine = candidateCosine;
        bestSeed = neighborSeed;
    }
}

// one jump-flood step at stride `jumpStep`, host schedules this as [sideLength/2 ... 1] plus a trailing
// 1 for JFA+1 (jumpStep will be a push constant on desktop, can't yet be an immediate on WebGPU bc of slang)
[shader("compute")][numthreads(JfaGroupSize, 1, 1)]
void JfaStepCS(uint3 threadID : SV_DispatchThreadID, uint3 groupID : SV_GroupID, uniform uint jumpStep)
{
    const uint pixel = threadID.x;
    if (pixel >= Globals.StepFrame.PointCount)
    {
        return;
    }

    const uint selfPacked = FrontJfaIn.Load(pixel);
    const uint2 self = UnpackJfaWord(selfPacked);
    const uint selfPlate = self.x;
    uint bestSeed = self.y;

    if (selfPlate == JfaNoPlate || bestSeed == pixel)
    {
        FrontJfaOut.Store(pixel, selfPacked);
        return;
    }

    const uint order = Globals.StepFrame.HealpixOrder;
    const int sideLength = int(1u << order);
    const int stepSigned = int(jumpStep);

    // Every 256-thread workgroup is one contiguous 16x16 Morton tile; check once per group whether
    // all 8 neighbor jumps stay strictly inside the same base face.
    uint tileFace;
    int tileX;
    int tileY;
    HealpixDecode(groupID.x << 8u, order, tileFace, tileX, tileY);
    const bool tileInterior = (tileX >= stepSigned) && (tileX + 15 + stepSigned < sideLength) &&
                              (tileY >= stepSigned) && (tileY + 15 + stepSigned < sideLength);

    bool haveWorldPos = false;
    float3 worldPos = float3(0.0f, 0.0f, 0.0f);
    float bestCosine = -2.0f;

    if (tileInterior)
    {
        // Fast path: dilated Morton arithmetic computes all 8 same-face neighbor addresses in 6 bit ops,
        // avoiding per-thread HealpixDecode, SpreadBits16, and k_AdjacentBaseFace / k_SeamTransformMask lookups.
        const uint faceShift = 2u * order;
        const uint faceMask = (1u << faceShift) - 1u;
        const uint baseFaceBits = pixel & ~faceMask;
        const uint inFaceMorton = pixel & faceMask;
        const uint xBits = inFaceMorton & 0x55555555u;
        const uint yBits = inFaceMorton & 0xAAAAAAAAu;
        const uint stepX = SpreadBits16(jumpStep);
        const uint stepY = stepX << 1u;

        const uint xMinus = (xBits - stepX) & 0x55555555u;
        const uint xPlus = ((xBits | 0xAAAAAAAAu) + stepX) & 0x55555555u;
        const uint yMinus = (yBits - stepY) & 0xAAAAAAAAu;
        const uint yPlus = ((yBits | 0x55555555u) + stepY) & 0xAAAAAAAAu;

        // 8 neighbors: SW, W, NW, N, NE, E, SE, S (rolled to keep I-cache tight and local_mem = 0)
        for (uint dirIndex = 0u; dirIndex < 8u; ++dirIndex)
        {
            const int dx = k_NeighborDeltaX[dirIndex];
            const int dy = k_NeighborDeltaY[dirIndex];
            const uint nx = (dx < 0) ? xMinus : ((dx > 0) ? xPlus : xBits);
            const uint ny = (dy < 0) ? yMinus : ((dy > 0) ? yPlus : yBits);
            TestJfaCandidate(FrontJfaIn.Load(baseFaceBits | nx | ny), selfPlate, pixel, haveWorldPos, worldPos, bestCosine, bestSeed);
        }
    }
    else
    {
        uint baseFace;
        int faceX;
        int faceY;
        HealpixDecode(pixel, order, baseFace, faceX, faceY);

        for (uint dirIndex = 0u; dirIndex < 8u; ++dirIndex)
        {
            const int neighbor = HealpixJumpNeighbor(baseFace,
                                                     int2(faceX, faceY),
                                                     int2(k_NeighborDeltaX[dirIndex], k_NeighborDeltaY[dirIndex]) * stepSigned.xx,
                                                     order);
            if (neighbor < 0)
            {
                continue;
            }

            TestJfaCandidate(FrontJfaIn.Load(uint(neighbor)), selfPlate, pixel, haveWorldPos, worldPos, bestCosine, bestSeed);
        }
    }

    FrontJfaOut.Store(pixel, PackJfaWord(selfPlate, bestSeed));
}

// ---- Coarse JFA at order - 2 (one cell per 4x4 fine parent; children are parent * 16 + 0..15) ----
// Each coarse cell keeps two slots, one each for the two most common plates in its parent: front pixels lie on
// plate edges, so the parents that matter most hold two plates. A parent with three plates loses the third; the
// fine tail repairs that, because such a parent lies next to fronts.
internal static const uint JfaChildShift = 4u;
internal static const uint JfaChildCount = 16u;

internal void LoadCoarseSlots(in uint coarseCell, out uint slot0, out uint slot1)
{
    slot0 = CoarseJfaIn.Load(2u * coarseCell);
    slot1 = CoarseJfaIn.Load(2u * coarseCell + 1u);
}

internal void StoreCoarseSlots(in uint coarseCell, in uint slot0, in uint slot1)
{
    CoarseJfaOut.Store(2u * coarseCell, slot0);
    CoarseJfaOut.Store(2u * coarseCell + 1u, slot1);
}

// The representative seed of one plate in a parent: its front child nearest the parent centre (ties: smaller pixel).
internal uint PickCoarseRepresentative(in uint firstChild, in uint plate, in float3 parentCentre)
{
    uint bestSeed = JfaNoSeed;
    float bestCosine = -2.0f;

    for (uint child = 0u; child < JfaChildCount; ++child)
    {
        const uint pixel = firstChild + child;
        const uint2 word = UnpackJfaWord(FrontJfaIn.Load(pixel));

        if (word.x != plate || word.y != pixel)
        {
            continue;
        }

        const float cosine = dot(parentCentre, LoadJfaPosition(pixel));
        if (cosine > bestCosine)
        {
            bestCosine = cosine;
            bestSeed = pixel;
        }
    }

    return bestSeed;
}

// Reads the fine seed words (JfaSeedFrontsCS output) of the 16 children and writes the two plate slots.
[shader("compute")][numthreads(JfaGroupSize, 1, 1)]
void JfaCoarseSeedCS(uint3 threadID : SV_DispatchThreadID)
{
    const uint coarseCell = threadID.x;
    if (coarseCell >= (Globals.StepFrame.PointCount >> JfaChildShift))
    {
        return;
    }

    const uint firstChild = coarseCell << JfaChildShift;

    // Plate counts over the 16 children; ties go to the smaller plate id (children are scanned in order).
    uint firstPlate = JfaNoPlate;
    uint firstCount = 0u;
    uint secondPlate = JfaNoPlate;
    uint secondCount = 0u;

    for (uint child = 0u; child < JfaChildCount; ++child)
    {
        const uint plate = UnpackJfaWord(FrontJfaIn.Load(firstChild + child)).x;
        if (plate == JfaNoPlate || plate == firstPlate || plate == secondPlate)
        {
            continue;
        }

        uint count = 0u;

        for (uint other = child; other < JfaChildCount; ++other)
        {
            count += (UnpackJfaWord(FrontJfaIn.Load(firstChild + other)).x == plate) ? 1u : 0u;
        }

        const bool beatsFirst = (count > firstCount) || (count == firstCount && plate < firstPlate);
        const bool beatsSecond = (count > secondCount) || (count == secondCount && plate < secondPlate);

        if (beatsFirst)
        {
            secondPlate = firstPlate;
            secondCount = firstCount;
            firstPlate = plate;
            firstCount = count;
        }
        else if (beatsSecond)
        {
            secondPlate = plate;
            secondCount = count;
        }
    }

    const float3 parentCentre = HealpixPixToVec(coarseCell, Globals.StepFrame.HealpixOrder - 2u);
    uint slot0 = JfaEmptyWord;
    uint slot1 = JfaEmptyWord;

    if (firstPlate != JfaNoPlate)
    {
        slot0 = PackJfaWord(firstPlate, PickCoarseRepresentative(firstChild, firstPlate, parentCentre));
    }

    if (secondPlate != JfaNoPlate)
    {
        slot1 = PackJfaWord(secondPlate, PickCoarseRepresentative(firstChild, secondPlate, parentCentre));
    }

    StoreCoarseSlots(coarseCell, slot0, slot1);
}

// Offers one neighbour slot to one of our slots: same plate only; larger cosine wins, ties go to the smaller seed.
internal void TestCoarseCandidate(in uint neighborPacked,
                                  in float3 centre,
                                  inout uint slotPacked,
                                  inout bool haveSlotCosine,
                                  inout float slotCosine)
{
    const uint2 slot = UnpackJfaWord(slotPacked);
    const uint2 neighborWord = UnpackJfaWord(neighborPacked);

    if (slot.x == JfaNoPlate || neighborWord.x != slot.x || neighborWord.y == JfaNoSeed || neighborWord.y == slot.y)
    {
        return;
    }

    if (!haveSlotCosine)
    {
        slotCosine = (slot.y != JfaNoSeed) ? dot(centre, LoadJfaPosition(slot.y)) : -2.0f;
        haveSlotCosine = true;
    }

    const float candidateCosine = dot(centre, LoadJfaPosition(neighborWord.y));
    if (candidateCosine > slotCosine || (candidateCosine == slotCosine && neighborWord.y < slot.y))
    {
        slotCosine = candidateCosine;
        slotPacked = PackJfaWord(slot.x, neighborWord.y);
    }
}

// One coarse jump-flood step at stride `jumpStep` (coarse cells); host schedules [coarseSide/2 ... 1] plus a trailing 1.
[shader("compute")][numthreads(JfaGroupSize, 1, 1)]
void JfaCoarseStepCS(uint3 threadID : SV_DispatchThreadID, uniform uint jumpStep)
{
    const uint coarseCell = threadID.x;
    if (coarseCell >= (Globals.StepFrame.PointCount >> JfaChildShift))
    {
        return;
    }

    uint slot0;
    uint slot1;
    LoadCoarseSlots(coarseCell, slot0, slot1);

    if (slot0 == JfaEmptyWord && slot1 == JfaEmptyWord)
    {
        StoreCoarseSlots(coarseCell, slot0, slot1);
        return;
    }

    const uint coarseOrder = Globals.StepFrame.HealpixOrder - 2u;
    const int stepSigned = int(jumpStep);
    uint baseFace;
    int faceX;
    int faceY;
    HealpixDecode(coarseCell, coarseOrder, baseFace, faceX, faceY);

    const float3 centre = HealpixPixToVec(coarseCell, coarseOrder);
    bool haveCosine0 = false;
    bool haveCosine1 = false;
    float cosine0 = -2.0f;
    float cosine1 = -2.0f;

    for (uint dirIndex = 0u; dirIndex < 8u; ++dirIndex)
    {
        const int neighbor = HealpixJumpNeighbor(baseFace,
                                                 int2(faceX, faceY),
                                                 int2(k_NeighborDeltaX[dirIndex], k_NeighborDeltaY[dirIndex]) * stepSigned.xx,
                                                 coarseOrder);
        if (neighbor < 0)
        {
            continue;
        }

        uint neighbor0;
        uint neighbor1;
        LoadCoarseSlots(uint(neighbor), neighbor0, neighbor1);
        TestCoarseCandidate(neighbor0, centre, slot0, haveCosine0, cosine0);
        TestCoarseCandidate(neighbor1, centre, slot0, haveCosine0, cosine0);
        TestCoarseCandidate(neighbor0, centre, slot1, haveCosine1, cosine1);
        TestCoarseCandidate(neighbor1, centre, slot1, haveCosine1, cosine1);
    }

    StoreCoarseSlots(coarseCell, slot0, slot1);
}

// Upsample for the tail: a fine front keeps itself; any other pixel takes its parent's slot for its own plate,
// or no seed when its plate is not in the parent's two slots.
internal uint UpsampleJfaWord(in uint pixel, in uint fineWord)
{
    const uint2 fine = UnpackJfaWord(fineWord);
    if (fine.x == JfaNoPlate || fine.y == pixel)
    {
        return fineWord;
    }

    uint slot0;
    uint slot1;
    LoadCoarseSlots(pixel >> JfaChildShift, slot0, slot1);
    const uint2 coarse0 = UnpackJfaWord(slot0);
    const uint2 coarse1 = UnpackJfaWord(slot1);
    uint seed = JfaNoSeed;

    if (coarse0.x == fine.x)
    {
        seed = coarse0.y;
    }
    else if (coarse1.x == fine.x)
    {
        seed = coarse1.y;
    }

    return PackJfaWord(fine.x, seed);
}

// ---- Fused JFA tail: steps 4, 2, 1, 1 in one dispatch ----
// One group = one 16x16 Morton tile (256 pixels). The group loads the tile plus an 8-pixel halo (32x32) into
// groupshared memory, then runs the 4 steps there. Each step computes a region that shrinks by its own stride,
// so the last step writes exactly the tile: step 4 on 24x24, step 2 on 20x20, step 1 on 18x18, step 1 on 16x16.
// The halo is a local chart: across a face seam HealpixNeighbor maps it into the next face (the same mapping as
// the flat step); at the 8 degree-3 vertices the missing corner slots stay empty.
internal static const uint JfaTailTileSide = 16u;
internal static const uint JfaTailHalo = 8u;
internal static const uint JfaTailSpan = JfaTailTileSide + 2u * JfaTailHalo;
internal static const uint JfaTailSlots = JfaTailSpan * JfaTailSpan;
internal static const uint JfaTailNoPixel = 0xFFFFFFFFu;

groupshared uint gs_JfaTailWords[2u * JfaTailSlots];
groupshared uint gs_JfaTailPixel[JfaTailSlots];

internal uint ResolveJfaTailSlot(in uint slot, in uint sourceBase, in int jumpStep)
{
    const uint selfPacked = gs_JfaTailWords[sourceBase + slot];
    const uint pixel = gs_JfaTailPixel[slot];
    const uint2 self = UnpackJfaWord(selfPacked);
    const uint selfPlate = self.x;
    uint bestSeed = self.y;

    if (pixel == JfaTailNoPixel || selfPlate == JfaNoPlate || bestSeed == pixel)
    {
        return selfPacked;
    }

    bool haveWorldPos = false;
    float3 worldPos = float3(0.0f, 0.0f, 0.0f);
    float bestCosine = -2.0f;

    for (uint dirIndex = 0u; dirIndex < 8u; ++dirIndex)
    {
        const int slotOffset = (k_NeighborDeltaX[dirIndex] + k_NeighborDeltaY[dirIndex] * int(JfaTailSpan)) * jumpStep;
        const uint neighborSlot = uint(int(slot) + slotOffset);
        TestJfaCandidate(gs_JfaTailWords[sourceBase + neighborSlot], selfPlate, pixel, haveWorldPos, worldPos, bestCosine, bestSeed);
    }

    return PackJfaWord(selfPlate, bestSeed);
}

// One tail step over the region that is `regionMargin` pixels wider than the tile on each side.
internal void RunJfaTailStep(in uint groupIndex, in uint sourceBase, in uint targetBase, in uint jumpStep, in uint regionMargin)
{
    const uint regionSide = JfaTailTileSide + 2u * regionMargin;
    const uint slotOrigin = JfaTailHalo - regionMargin;
    const uint regionSlots = regionSide * regionSide;

    for (uint index = groupIndex; index < regionSlots; index += JfaGroupSize)
    {
        const uint slotX = slotOrigin + (index % regionSide);
        const uint slotY = slotOrigin + (index / regionSide);
        const uint slot = slotY * JfaTailSpan + slotX;
        gs_JfaTailWords[targetBase + slot] = ResolveJfaTailSlot(slot, sourceBase, int(jumpStep));
    }
}

// Seed descent: the coarse level keeps one representative front pixel per parent, so a far pixel can end on a
// front pixel 1-3 cells along the front from its true nearest one (~25 km at order 9). Front lines are connected,
// so walking to the closest same-plate front neighbour of the seed, a few times, reaches the nearest point.
internal static const uint JfaDescentSteps = 4u;

internal uint DescendJfaSeed(in uint pixel, in uint packed, in uint order)
{
    const uint2 word = UnpackJfaWord(packed);
    const uint plate = word.x;
    uint bestSeed = word.y;

    if (plate == JfaNoPlate || bestSeed == JfaNoSeed || bestSeed == pixel)
    {
        return packed;
    }

    const float3 worldPos = LoadJfaPosition(pixel);
    float bestCosine = dot(worldPos, LoadJfaPosition(bestSeed));

    for (uint descent = 0u; descent < JfaDescentSteps; ++descent)
    {
        uint baseFace;
        int faceX;
        int faceY;
        HealpixDecode(bestSeed, order, baseFace, faceX, faceY);
        uint nextSeed = bestSeed;
        float nextCosine = bestCosine;

        for (uint dirIndex = 0u; dirIndex < 8u; ++dirIndex)
        {
            const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, k_NeighborDeltaX[dirIndex], k_NeighborDeltaY[dirIndex], order);
            if (neighbor < 0)
            {
                continue;
            }

            // A front pixel of our plate is its own seed in the fine seed words.
            const uint2 neighborWord = UnpackJfaWord(FrontJfaIn.Load(uint(neighbor)));
            if (neighborWord.x != plate || neighborWord.y != uint(neighbor))
            {
                continue;
            }

            const float cosine = dot(worldPos, LoadJfaPosition(uint(neighbor)));
            if (cosine > nextCosine || (cosine == nextCosine && uint(neighbor) < nextSeed))
            {
                nextCosine = cosine;
                nextSeed = uint(neighbor);
            }
        }

        if (nextSeed == bestSeed)
        {
            break;
        }

        bestSeed = nextSeed;
        bestCosine = nextCosine;
    }

    return PackJfaWord(plate, bestSeed);
}

// ---- Reach cull for the tail ----
// A tile can skip the tail when no coarse seed of its 16 coarse cells lies within the uplift reach of its cells
// plus a margin: the tile radius (~11.3 cells, use 12) plus the error the coarse level and the tail can still
// fix (8 cells, the tail's reach). Cells of a third plate in a parent have no slot and are not tested.
internal static const float JfaCullMarginCells = 24.0f;
internal static const uint JfaTileCentreOffset = 0xC0u; // Morton (8, 8) inside a 16x16 tile
internal static const uint JfaCoarseSlotsPerTile = 32u; // 16 coarse cells x 2 slots
internal static const uint JfaCullFarKey = 0x7F800000u; // +infinity as uint
groupshared uint gs_JfaCullKeys[JfaCoarseSlotsPerTile];

// 1 - cosine is >= 0, so its float bits order like the value: a min on the bits finds the nearest seed.
internal uint JfaCullKey(in float3 centre, in uint seed)
{
    return asuint(max(0.0f, 1.0f - dot(centre, LoadJfaPosition(seed))));
}

// Every wave evaluates the test by itself (WaveActiveMin over the 32 slots) at SUBGROUP_CAP >= 1, so the group
// needs no groupshared memory and no barrier; at SUBGROUP_CAP == 0, lanes 0..31 reduce through gs_JfaCullKeys.
internal bool IsJfaTileOutOfReach(in uint tileIndex, in uint groupIndex)
{
    const uint tileFirstPixel = tileIndex << 8u;
    const float3 centre = LoadJfaPosition(tileFirstPixel + JfaTileCentreOffset);
    uint nearestKey = JfaCullFarKey;

    if (SUBGROUP_CAP >= 1u)
    {
        uint laneKey = JfaCullFarKey;

        for (uint slotIndex = WaveGetLaneIndex(); slotIndex < JfaCoarseSlotsPerTile; slotIndex += WaveGetLaneCount())
        {
            const uint coarseCell = (tileFirstPixel >> JfaChildShift) + (slotIndex >> 1u);
            const uint seed = UnpackJfaWord(CoarseJfaIn.Load(2u * coarseCell + (slotIndex & 1u))).y;

            if (seed != JfaNoSeed)
            {
                laneKey = min(laneKey, JfaCullKey(centre, seed));
            }
        }

        nearestKey = WaveActiveMin(laneKey);
    }
    else
    {
        if (groupIndex < JfaCoarseSlotsPerTile)
        {
            const uint coarseCell = (tileFirstPixel >> JfaChildShift) + (groupIndex >> 1u);
            const uint seed = UnpackJfaWord(CoarseJfaIn.Load(2u * coarseCell + (groupIndex & 1u))).y;
            gs_JfaCullKeys[groupIndex] = (seed != JfaNoSeed) ? JfaCullKey(centre, seed) : JfaCullFarKey;
        }

        GroupMemoryBarrierWithGroupSync();

        [unroll]
        for (uint stride = 16u; stride > 0u; stride >>= 1u)
        {
            if (groupIndex < stride)
            {
                gs_JfaCullKeys[groupIndex] = min(gs_JfaCullKeys[groupIndex], gs_JfaCullKeys[groupIndex + stride]);
            }

            GroupMemoryBarrierWithGroupSync();
        }

        nearestKey = gs_JfaCullKeys[0u];
    }

    if (nearestKey == JfaCullFarKey)
    {
        return true;
    }

    // chord = sqrt(2 (1 - cos)); arc = 2 asin(chord / 2)
    const float chord = sqrt(2.0f * asfloat(nearestKey));
    const float nearestKm = Globals.PlanetConfig.PlanetRadiusKm * 2.0f * asin(clamp(0.5f * chord, 0.0f, 1.0f));
    const float cellKm = Globals.PlanetConfig.PlanetRadiusKm * sqrt(4.0f * 3.14159265f / float(Globals.StepFrame.PointCount));
    const bool continental = JfaTileFlagsIn.Load(tileIndex) != 0u;
    const float reachKm = MaxReachKmForCell(continental) + JfaCullMarginCells * cellKm;
    return nearestKm > reachKm;
}

// ---- Seed list for the tail ----
// The 4 tail steps can only pass on seeds that are in the 32x32 window. So the group collects the distinct seed
// words of the window into a list (a groupshared hash set, then an append), decodes each seed position once, and
// each pixel tests every list entry of its plate. This finds the nearest seed in the whole window, so the result
// is equal to or nearer than the 4 steps. A tile with more than JfaListCapacity seeds uses the 4 steps.
// The list order comes from atomics, but the tie rule (smaller seed) makes the result independent of it.
// Measured, no gain (run 36): sorting the list into per-plate spans plus two running bests in the search.
internal static const uint JfaListCapacity = 128u;
internal static const uint JfaListHashSlots = 512u;

groupshared uint gs_JfaListHash[JfaListHashSlots];
groupshared uint gs_JfaListWord[JfaListCapacity];
groupshared float3 gs_JfaListPosition[JfaListCapacity];
groupshared uint gs_JfaListCount;

internal uint JfaListHashSlot(in uint word)
{
    // Multiplicative hash; the top bits are the best mixed.
    return (word * 0x9E3779B1u) >> 23u;
}

internal void InsertJfaListWord(in uint word)
{
    uint hashSlot = JfaListHashSlot(word);

    for (uint probe = 0u; probe < JfaListHashSlots; ++probe)
    {
        uint previous;
        InterlockedCompareExchange(gs_JfaListHash[hashSlot], JfaEmptyWord, word, previous);

        if (previous == JfaEmptyWord)
        {
            uint listIndex;
            InterlockedAdd(gs_JfaListCount, 1u, listIndex);

            if (listIndex < JfaListCapacity)
            {
                gs_JfaListWord[listIndex] = word;
            }

            return;
        }

        if (previous == word)
        {
            return;
        }

        hashSlot = (hashSlot + 1u) & (JfaListHashSlots - 1u);
    }
}

// Nearest list seed of `plate` to `worldPos`; ties go to the smaller seed. The list reads are the same address
// for all lanes, so they are broadcasts.
internal uint FindNearestListSeed(in uint plate, in float3 worldPos, in uint listCount)
{
    uint bestSeed = JfaNoSeed;
    float bestCosine = -2.0f;

    for (uint listIndex = 0u; listIndex < listCount; ++listIndex)
    {
        const uint2 entry = UnpackJfaWord(gs_JfaListWord[listIndex]);
        if (entry.x != plate)
        {
            continue;
        }

        const float cosine = dot(worldPos, gs_JfaListPosition[listIndex]);
        if (cosine > bestCosine || (cosine == bestCosine && entry.y < bestSeed))
        {
            bestCosine = cosine;
            bestSeed = entry.y;
        }
    }

    return bestSeed;
}

[shader("compute")][numthreads(JfaGroupSize, 1, 1)]
void JfaTailCS(uint3 groupID : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    const uint order = Globals.StepFrame.HealpixOrder;
    const int sideLength = int(1u << order);
    const uint tileFirstPixel = groupID.x << 8u;

    // Group-uniform branch: an out-of-reach tile keeps only its own fronts; every other pixel gets no seed.
    if (IsJfaTileOutOfReach(groupID.x, groupIndex))
    {
        const uint pixel = tileFirstPixel + groupIndex;
        const uint fineWord = FrontJfaIn.Load(pixel);
        const uint2 fine = UnpackJfaWord(fineWord);
        const bool keep = (fine.x == JfaNoPlate) || (fine.y == pixel);
        FrontJfaOut.Store(pixel, keep ? fineWord : PackJfaWord(fine.x, JfaNoSeed));
        return;
    }

    uint tileFace;
    int tileX;
    int tileY;
    HealpixDecode(tileFirstPixel, order, tileFace, tileX, tileY);

    const int halo = int(JfaTailHalo);
    const int tileSide = int(JfaTailTileSide);
    const bool tileInterior = (tileX >= halo) && (tileX + tileSide + halo <= sideLength) &&
                              (tileY >= halo) && (tileY + tileSide + halo <= sideLength);

    for (uint hashSlot = groupIndex; hashSlot < JfaListHashSlots; hashSlot += JfaGroupSize)
    {
        gs_JfaListHash[hashSlot] = JfaEmptyWord;
    }

    if (groupIndex == 0u)
    {
        gs_JfaListCount = 0u;
    }

    GroupMemoryBarrierWithGroupSync();

    // JfaTailSlots is a multiple of the group size, so every lane runs every pass of this loop and the shuffle
    // below sees a full wave.
    for (uint slot = groupIndex; slot < JfaTailSlots; slot += JfaGroupSize)
    {
        const int deltaX = int(slot % JfaTailSpan) - halo;
        const int deltaY = int(slot / JfaTailSpan) - halo;
        int neighbor;

        if (tileInterior)
        {
            neighbor = int(HealpixEncode(tileFace, uint(tileX + deltaX), uint(tileY + deltaY), order));
        }
        else
        {
            neighbor = HealpixNeighbor(tileFace, tileX, tileY, deltaX, deltaY, order);
        }

        const uint word = (neighbor >= 0) ? UpsampleJfaWord(uint(neighbor), FrontJfaIn.Load(uint(neighbor))) : JfaEmptyWord;
        gs_JfaTailPixel[slot] = (neighbor >= 0) ? uint(neighbor) : JfaTailNoPixel;
        gs_JfaTailWords[slot] = word;

        // Lanes hold neighbouring slots of one row, and the upsample gives runs of one coarse seed. A lane that
        // holds the same word as the lane on its left skips the insert: only the first lane of a run does it.
        bool firstOfRun = true;
        if (SUBGROUP_CAP >= 1u)
        {
            const uint lane = WaveGetLaneIndex();
            const uint leftWord = WaveReadLaneAt(word, (lane == 0u) ? 0u : lane - 1u);
            firstOfRun = (lane == 0u) || (leftWord != word);
        }
        const uint2 unpacked = UnpackJfaWord(word);

        if (firstOfRun && unpacked.x != JfaNoPlate && unpacked.y != JfaNoSeed)
        {
            InsertJfaListWord(word);
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const uint listCount = gs_JfaListCount;

    // Morton lane -> tile-local (x, y); the tile's pixels are contiguous, so the store is coalesced.
    const uint localX = CompactBits16(groupIndex);
    const uint localY = CompactBits16(groupIndex >> 1u);
    const uint outputSlot = (localY + JfaTailHalo) * JfaTailSpan + (localX + JfaTailHalo);
    const uint outputPixel = tileFirstPixel + groupIndex;

    // Group-uniform branch: listCount is the same for all threads.
    if (listCount > JfaListCapacity)
    {
        RunJfaTailStep(groupIndex, 0u, JfaTailSlots, 4u, 4u);
        GroupMemoryBarrierWithGroupSync();
        RunJfaTailStep(groupIndex, JfaTailSlots, 0u, 2u, 2u);
        GroupMemoryBarrierWithGroupSync();
        RunJfaTailStep(groupIndex, 0u, JfaTailSlots, 1u, 1u);
        GroupMemoryBarrierWithGroupSync();
        RunJfaTailStep(groupIndex, JfaTailSlots, 0u, 1u, 0u);
        GroupMemoryBarrierWithGroupSync();
        FrontJfaOut.Store(outputPixel, DescendJfaSeed(outputPixel, gs_JfaTailWords[outputSlot], order));
        return;
    }

    if (groupIndex < listCount)
    {
        gs_JfaListPosition[groupIndex] = LoadJfaPosition(UnpackJfaWord(gs_JfaListWord[groupIndex]).y);
    }

    GroupMemoryBarrierWithGroupSync();

    const uint selfPacked = gs_JfaTailWords[outputSlot];
    const uint2 self = UnpackJfaWord(selfPacked);
    uint resolved = selfPacked;

    if (self.x != JfaNoPlate && self.y != outputPixel)
    {
        const float3 worldPos = LoadJfaPosition(outputPixel);
        resolved = PackJfaWord(self.x, FindNearestListSeed(self.x, worldPos, listCount));
    }

    FrontJfaOut.Store(outputPixel, DescendJfaSeed(outputPixel, resolved, order));
}
