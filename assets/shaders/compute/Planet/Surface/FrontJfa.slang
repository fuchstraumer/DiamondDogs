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

// Seeds world-grid JFA buffer from OwnersIn + FrontDatain. Stamps every owned pixels plateId into
// top 6 bits so JfaStepCS won't need to read OnwersIn again.
[shader("compute")][numthreads(JfaGroupSize, 1, 1)]
void JfaSeedFrontsCS(uint3 threadID : SV_DispatchThreadID)
{
    const uint pixel = threadID.x;
    if (pixel >= StepParams.PointCount)
    {
        return;
    }

    const int bestPlate = LoadOwnersIn(pixel).GetBestPlate();
    if (bestPlate < 0)
    {
        FrontJfaOut.Store(pixel, JfaEmptyWord);
        return;
    }

    const uint frontType = LoadFrontStateIn(pixel).GetSubduction();
    const uint seed = (frontType != FrontTypeNone) ? pixel : JfaNoSeed;
    FrontJfaOut.Store(pixel, PackJfaWord(uint(bestPlate), seed));
}

internal void TestJfaCandidate(in uint neighborPacked,
                               in uint selfPlate,
                               in uint pixel,
                               in uint order,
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
        worldPos = HealpixPixToVec(pixel, order);
        bestCosine = (bestSeed != JfaNoSeed) ? dot(worldPos, HealpixPixToVec(bestSeed, order)) : -2.0f;
        haveWorldPos = true;
    }

    const float candidateCosine = dot(worldPos, HealpixPixToVec(neighborSeed, order));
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
    if (pixel >= StepParams.PointCount)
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

    const uint order = StepParams.HealpixOrder;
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
            TestJfaCandidate(FrontJfaIn.Load(baseFaceBits | nx | ny), selfPlate, pixel, order, haveWorldPos, worldPos, bestCosine, bestSeed);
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

            TestJfaCandidate(FrontJfaIn.Load(uint(neighbor)), selfPlate, pixel, order, haveWorldPos, worldPos, bestCosine, bestSeed);
        }
    }

    FrontJfaOut.Store(pixel, PackJfaWord(selfPlate, bestSeed));
}
