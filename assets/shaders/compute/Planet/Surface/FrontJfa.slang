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

// one jump-flood step at stride `jumpStep`, host schedules this as [sideLength/2 ... 1] plus a trailing
// 1 for JFA+1 (jumpStep will be a push constant on desktop, can't yet be an immediate on WebGPU bc of slang)
[shader("compute")][numthreads(JfaGroupSize, 1, 1)]
void JfaStepCS(uint3 threadID : SV_DispatchThreadID, uniform uint jumpStep)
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

    uint baseFace;
    int faceX;
    int faceY;
    HealpixDecode(pixel, StepParams.HealpixOrder, baseFace, faceX, faceY);
    const int stepSigned = int(jumpStep);

    // Precompute candidates per direction for each thread
    uint candidates[8];
    uint candidateCount = 0u;

    for (uint dirIndex = 0u; dirIndex < 8u; ++dirIndex)
    {
        const int nbDx = k_NeighborDeltaX[dirIndex];
        const int nbDy = k_NeighborDeltaY[dirIndex];
        const int neighbor = HealpixJumpNeighbor(baseFace,
                                                 int2(faceX, faceY),
                                                 int2(nbDx, nbDy) * stepSigned.xx,
                                                 StepParams.HealpixOrder);

        if (neighbor < 0)
        {
            continue;
        }

        const uint neighborPacked = FrontJfaIn.Load(uint(neighbor));
        const uint2 neighborWord = UnpackJfaWord(neighborPacked);
        const uint neighborPlate = neighborWord.x;
        const uint neighborSeed = neighborWord.y;
        
        if (neighborPlate == selfPlate && neighborSeed != JfaNoSeed && neighborSeed != bestSeed)
        {
            candidates[candidateCount++] = neighborSeed;
        }
    }

    // early out if no candidates
    if (candidateCount == 0u)
    {
        FrontJfaOut.Store(pixel, selfPacked);
        return;
    }

    // hoist at least two calls to HealpixPixToVec since it's a really ALU intensive computation
    const float3 worldPos = HealpixPixToVec(pixel, StepParams.HealpixOrder);
    float bestCosine = (bestSeed != JfaNoSeed) ? dot(worldPos, HealpixPixToVec(bestSeed, StepParams.HealpixOrder)) : -2.0f;

    for (uint i = 0u; i < candidateCount; ++i)
    {
        const uint candidateSeed = candidates[i];
        const float candidateCosine = dot(worldPos, HealpixPixToVec(candidateSeed, StepParams.HealpixOrder));
        if (candidateCosine > bestCosine || (candidateCosine == bestCosine && candidateSeed < bestSeed))
        {
            bestCosine = candidateCosine;
            bestSeed = candidateSeed;
        }
    }

    FrontJfaOut.Store(pixel, PackJfaWord(selfPlate, bestSeed));
}
