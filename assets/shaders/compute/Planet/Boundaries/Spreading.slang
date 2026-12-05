implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;
__include Boundaries.Classify;

int EncodeNewOceanGap(uint plate)
{
    return int(GapEncodedNewCrustTag | (plate & 31u));
}

bool IsEncodedNewOceanGap(int source)
{
    return (uint(source) & GapEncodedTagMask) == GapEncodedNewCrustTag;
}

int EncodeKeepExistingGap(uint plate)
{
    return int(GapEncodedKeepTag | (plate & 31u));
}

bool IsEncodedKeepExistingGap(int source)
{
    return (uint(source) & GapEncodedTagMask) == GapEncodedKeepTag;
}

// The plate that ClassifyGapsCS chose for a gap: the encoded plate, or the plate of the copy source, which is a cell
// of the chosen plate's lattice
uint GapSourcePlate(int source)
{
    if (IsEncodedNewOceanGap(source) || IsEncodedKeepExistingGap(source))
    {
        return uint(source) & 31u;
    }

    return PlateOfFlatCell(uint(source & ~GapHoleCopyBit), Globals.StepFrame.PointCount);
}

uint GapTargetCell(uint point, uint plate);
uint PickSymmetricRidgePlate(uint point, uint prevPlate);
uint ClassifyBoundaryMotion(uint worldPoint, uint plate, uint otherPlate, float deadBandSin);
uint LoadBoundaryMotion(uint worldPoint);
int ClassifyGap(uint plate, uint cell);
void CopyCrust(uint sourceFlat, uint targetFlat, bool markCopied);

// The first half of the spreading rule: for each gap point, decide new crust (with symmetric ridge plate
// ownership, born at Time) or a copy, before any gap is filled. The decision reads only (chosenPlate, targetCell)
// and pre-fill state, so two gap points that map to one cell agree. (fixed: the decision
// once also read whether this gap point switched plates, so two such points could write different crust to one cell)
[shader("compute")]
[numthreads(64, 1, 1)]
void ClassifyGapsCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;
    if (point >= Globals.StepFrame.PointCount)
    {
        return;
    }

    if (LoadOwnersIn(point).GetBestPlate() != -1)
    {
        return;
    }

    const uint prevPlate = uint(PreviousPlateIn.Load(point));
    const uint chosenPlate = PickSymmetricRidgePlate(point, prevPlate);
    GapSource.Store(point, ClassifyGap(chosenPlate, GapTargetCell(point, chosenPlate)));
}

// FillGapsCS with the spreading rule: a gap gets new crust only where ClassifyGapsCS found spreading. Elsewhere (a
// hole in the lattice, or a boundary that slides or closes) it copies the crust of a live neighbour cell.
[shader("compute")]
[numthreads(64, 1, 1)]
void FillSpreadingGapsCS(uint3 threadId : SV_DispatchThreadID, uint3 laneInGroup : SV_GroupThreadID)
{
    const uint point = threadId.x;
    if (point >= Globals.StepFrame.PointCount)
    {
        return;
    }

    const OwnersData owners = LoadOwners(point);
    int plate = owners.GetBestPlate();
    const bool isGap = (plate == -1);
    int source = 0;
    uint cell = 0u;
    bool isNewOcean = false;
    bool isCopy = false;

    if (isGap)
    {
        // every outcome fills the cell of the plate that ClassifyGapsCS chose. (fixed: copies and keeps used
        // PreviousPlate, so a gap that switched plates wrote another plate's crust into a cell of its previous plate)
        source = GapSourceIn.Load(point);
        plate = int(GapSourcePlate(source));
        cell = GapTargetCell(point, uint(plate));
        isNewOcean = IsEncodedNewOceanGap(source);
        isCopy = !isNewOcean && !IsEncodedKeepExistingGap(source);
    }

    const uint targetAddr = PlateCellWriteAddressGroup64(
        laneInGroup.x, isNewOcean || isCopy, uint(max(plate, 0)), cell, Globals.StepFrame.PointCount);

    if (isGap)
    {
        if (isNewOcean)
        {
            WriteNewOceanCrust(targetAddr);
        }
        else if (isCopy)
        {
            const bool isHoleCopy = (source & GapHoleCopyBit) != 0;
            const uint sourceFlat = uint(source & ~GapHoleCopyBit);
            const uint sourcePlate = PlateOfFlatCell(sourceFlat, Globals.StepFrame.PointCount);
            const uint sourceCell = sourceFlat - sourcePlate * Globals.StepFrame.PointCount;
            const uint sourceAddr = PlateCellReadWriteAddress(sourcePlate, sourceCell, Globals.StepFrame.PointCount);
            CopyCrust(sourceAddr, targetAddr, !isHoleCopy);
        }

        StoreOwners(point, int2(plate, int(cell)), owners.Data.zw);
    }

    PreviousPlate.Store(point, plate);
}

// The lattice cell of the plate that a gap point fills: the cell nearest to the point in the plate frame.
uint GapTargetCell(uint point, uint plate)
{
    const float3 worldPoint = HealpixPixToVec(point, Globals.StepFrame.HealpixOrder);
    const float3 localPoint = WorldToPlate(worldPoint, LoadRotation(plate));
    return HealpixVecToPix(localPoint, Globals.StepFrame.HealpixOrder);
}

// For a spreading world gap, assigns the gap to whichever diverging plate has its nearest live crust cell
// closer to the world point (breaking PreviousPlate's one-sided ridge bias). Non-spreading gaps stay with prevPlate.
uint PickSymmetricRidgePlate(uint point, uint prevPlate)
{
    const uint prevCell = GapTargetCell(point, prevPlate);

    if (LoadCrustFlagsIn(PlateCellReadAddress(prevPlate, prevCell, Globals.StepFrame.PointCount)).IsAlive())
    {
        return prevPlate;
    }

    const uint order = Globals.StepFrame.HealpixOrder;
    const float3 worldPos = HealpixPixToVec(point, order);
    const float3x4 rotPrev = LoadRotation(prevPlate);
    uint baseFace;
    int faceX;
    int faceY;
    HealpixDecode(point, order, baseFace, faceX, faceY);

    float bestDotPrev = -2.0f;
    int otherPlates[k_MaxBoundaryOtherPlates] = { -1, -1, -1 };
    float bestDotOther[k_MaxBoundaryOtherPlates] = { -2.0f, -2.0f, -2.0f };
    uint otherPlateCount = 0u;

    for (uint direction = 0u; direction < 8u; ++direction)
    {
        const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, k_NeighborDeltaX[direction],
                                             k_NeighborDeltaY[direction], order);
        if (neighbor < 0)
        {
            continue;
        }

        const OwnersData nbOwners = LoadOwnersIn(uint(neighbor));
        const int neighborPlate = nbOwners.GetBestPlate();
        if (neighborPlate < 0)
        {
            continue;
        }

        const uint nbCell = uint(nbOwners.GetBestCell());

        if (neighborPlate == int(prevPlate))
        {
            const float3 nbCellWorld = PlateToWorld(HealpixPixToVec(nbCell, order), rotPrev);
            bestDotPrev = max(bestDotPrev, dot(worldPos, nbCellWorld));
            continue;
        }

        uint slot = otherPlateCount;

        [unroll]
        for (uint k = 0u; k < k_MaxBoundaryOtherPlates; ++k)
        {
            if (k < otherPlateCount && otherPlates[k] == neighborPlate)
            {
                slot = k;
                break;
            }
        }

        if (slot == otherPlateCount)
        {
            if (otherPlateCount >= k_MaxBoundaryOtherPlates)
            {
                continue;
            }

            otherPlates[otherPlateCount] = neighborPlate;
            otherPlateCount += 1u;
        }

        const float3 nbCellWorld = PlateToWorld(HealpixPixToVec(nbCell, order), LoadRotation(uint(neighborPlate)));
        bestDotOther[slot] = max(bestDotOther[slot], dot(worldPos, nbCellWorld));
    }

    if (otherPlateCount == 0u)
    {
        return prevPlate;
    }

    uint bestPlate = prevPlate;
    float bestDot = bestDotPrev;

    for (uint k = 0u; k < otherPlateCount; ++k)
    {
        if (bestDotOther[k] <= bestDot)
        {
            continue;
        }

        const uint candidatePlate = uint(otherPlates[k]);

        if (LoadBoundaryMotion(point) != k_BoundarySpreading)
        {
            continue;
        }

        const uint candidateCell = GapTargetCell(point, candidatePlate);

        if (LoadCrustFlagsIn(PlateCellReadAddress(candidatePlate, candidateCell, Globals.StepFrame.PointCount)).IsAlive())
        {
            continue;
        }

        bestDot = bestDotOther[k];
        bestPlate = candidatePlate;
    }

    return bestPlate;
}

// Encoded new crust or encoded keep-existing (both with chosenPlate), or the flat index of the
// cell to copy (with GapHoleCopyBit for interior lattice holes). If the target cell is already alive, keep it
// untouched so no live cell is overwritten or concurrently read by CopyCrust.
int ClassifyGap(uint plate, uint cell)
{
    if (LoadCrustFlagsIn(PlateCellReadAddress(plate, cell, Globals.StepFrame.PointCount)).IsAlive())
    {
        return EncodeKeepExistingGap(plate);
    }

    uint baseFace;
    int faceX;
    int faceY;
    int uncopiedOceanSource = k_NoCopySource;

    HealpixDecode(cell, Globals.StepFrame.HealpixOrder, baseFace, faceX, faceY);

    uint liveNeighbors = 0u;
    uint continentalNeighbors = 0u;
    int oceanSource = k_NoCopySource;
    int continentalSource = k_NoCopySource;
    bool oceanSourceIsCardinal = false;
    bool uncopiedOceanIsCardinal = false;
    bool continentalSourceIsCardinal = false;

    for (uint direction = 0u; direction < 8u; ++direction)
    {
        const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, k_NeighborDeltaX[direction],
                                             k_NeighborDeltaY[direction], Globals.StepFrame.HealpixOrder);
        if (neighbor < 0)
        {
            continue;
        }

        const uint neighborFlat = PlateCellIndex(plate, uint(neighbor), Globals.StepFrame.PointCount);
        const CrustFlagBits neighborFlags = LoadCrustFlagsIn(PlateCellReadAddress(plate, uint(neighbor), Globals.StepFrame.PointCount));
        if (!neighborFlags.IsAlive())
        {
            continue;
        }

        // of each crust type, the first live cardinal neighbour, else the first live diagonal one
        const bool cardinal = (direction & 1u) == 0u;
        liveNeighbors += 1u;

        if (neighborFlags.IsContinental())
        {
            continentalNeighbors += 1u;

            if (continentalSource == k_NoCopySource || (cardinal && !continentalSourceIsCardinal))
            {
                continentalSource = int(neighborFlat);
                continentalSourceIsCardinal = cardinal;
            }
        }
        else
        {
            if (oceanSource == k_NoCopySource || (cardinal && !oceanSourceIsCardinal))
            {
                oceanSource = int(neighborFlat);
                oceanSourceIsCardinal = cardinal;
            }

            if (!neighborFlags.IsCopied() &&
                (uncopiedOceanSource == k_NoCopySource || (cardinal && !uncopiedOceanIsCardinal)))
            {
                uncopiedOceanSource = int(neighborFlat);
                uncopiedOceanIsCardinal = cardinal;
            }
        }
    }

    if (liveNeighbors >= HoleLiveNeighbors)
    {
        const int holeSource = (2u * continentalNeighbors > liveNeighbors)
            ? continentalSource
            : ((uncopiedOceanSource != k_NoCopySource) ? uncopiedOceanSource : oceanSource);
        return (holeSource >= 0) ? (holeSource | GapHoleCopyBit) : EncodeNewOceanGap(plate);
    }

    const float3 cellWorld = PlateToWorld(HealpixPixToVec(cell, Globals.StepFrame.HealpixOrder), LoadRotation(plate));
    const uint worldPoint = HealpixVecToPix(cellWorld, Globals.StepFrame.HealpixOrder);
    HealpixDecode(worldPoint, Globals.StepFrame.HealpixOrder, baseFace, faceX, faceY);

    int otherPlates[k_MaxBoundaryOtherPlates] = { -1, -1, -1 };
    uint otherPlateCount = 0u;

    for (uint direction = 0u; direction < 8u; ++direction)
    {
        const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, k_NeighborDeltaX[direction],
                                             k_NeighborDeltaY[direction], Globals.StepFrame.HealpixOrder);
        if (neighbor < 0)
        {
            continue;
        }

        const int neighborPlate = LoadOwnersIn(uint(neighbor)).GetBestPlate();
        if (neighborPlate < 0 || neighborPlate == int(plate))
        {
            continue;
        }

        uint slot = otherPlateCount;

        [unroll]
        for (uint k = 0u; k < k_MaxBoundaryOtherPlates; ++k)
        {
            if (k < otherPlateCount && otherPlates[k] == neighborPlate)
            {
                slot = k;
                break;
            }
        }

        if (slot == otherPlateCount)
        {
            if (otherPlateCount >= k_MaxBoundaryOtherPlates)
            {
                continue;
            }

            otherPlates[otherPlateCount] = neighborPlate;
            otherPlateCount += 1u;
        }
    }

    // the smoothed class of the gap point; a gap with no classified point near it spreads, as the old rule did
    const uint motion = LoadBoundaryMotion(worldPoint);
    const bool isSpreading = otherPlateCount == 0u || motion == k_BoundarySpreading || motion == k_BoundaryNone;
    const bool isTransform = motion == k_BoundaryTransform;

    if (isSpreading)
    {
        return EncodeNewOceanGap(plate);
    }

    // A transform continues the crust beside it, from a copied cell too: the plates slide past each other, so the
    // crust there is old crust and not 0 My crust.
    if (isTransform)
    {
        const int continueSource = (uncopiedOceanSource != k_NoCopySource) ? uncopiedOceanSource : oceanSource;
        return (continueSource != k_NoCopySource) ? continueSource : EncodeNewOceanGap(plate);
    }

    // Refuse to chain boundary copies from already-copied cells: if an ultraslow or oblique boundary opens
    // beyond a 1-cell lattice buffer, birth fresh oceanic crust instead of extruding a frozen timestamp.
    if (uncopiedOceanSource == k_NoCopySource)
    {
        return EncodeNewOceanGap(plate);
    }

    return uncopiedOceanSource;
}

// Classifies the motion between plate and otherPlate at worldPoint. The boundary normal points from the centroid
// of plate's world points to the centroid of otherPlate's, over the 5 x 5 square around worldPoint, so one ragged
// lattice cell does not turn it. Spreading: the plates open faster than DivergentBoundarySpeedThreshold, and more
// than deadBandSin of the relative speed is opening. Transform: the relative velocity is within asin(deadBandSin) of
// the boundary tangent. Closing: the rest (it also holds slow oblique opening, which copies as before).

void CopyCrust(uint sourceFlat, uint targetFlat, bool markCopied)
{
    const CrustFlagBits sourceFlags = LoadCrustFlags(sourceFlat);
    const uint copiedBit = (markCopied && !sourceFlags.IsContinental()) ? CrustFlagCopied : 0u;
    StoreCrustFlags(targetFlat, PackCrustFlags(true, sourceFlags.IsContinental()) | copiedBit);
    StoreCrustState(targetFlat, LoadCrustState(sourceFlat));
}

