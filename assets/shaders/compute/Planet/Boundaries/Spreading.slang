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

// The boundary normal from ownPlate toward otherPlate at worldPoint: from the centroid of ownPlate's points to the
// centroid of otherPlate's, over the 5 x 5 square around worldPoint. ClassifyGap and PickSymmetricRidgePlate both
// use it, so the plate choice and the new-crust decision see the same opening speed.
bool CentroidBoundaryNormal(uint worldPoint, uint ownPlate, uint otherPlate, out float3 normal)
{
    const uint order = Globals.StepFrame.HealpixOrder;
    const float3 worldPos = HealpixPixToVec(worldPoint, order);
    uint baseFace;
    int faceX;
    int faceY;
    HealpixDecode(worldPoint, order, baseFace, faceX, faceY);

    float3 sumOwn = float3(0.0f, 0.0f, 0.0f);
    float3 sumOther = float3(0.0f, 0.0f, 0.0f);
    uint countOwn = 0u;
    uint countOther = 0u;

    for (int dy = -k_BoundaryNormalRadius; dy <= k_BoundaryNormalRadius; ++dy)
    {
        for (int dx = -k_BoundaryNormalRadius; dx <= k_BoundaryNormalRadius; ++dx)
        {
            if (dx == 0 && dy == 0)
            {
                continue;
            }

            const int nb = HealpixNeighbor(baseFace, faceX, faceY, dx, dy, order);

            if (nb < 0)
            {
                continue;
            }

            const int nbPlate = LoadOwnersIn(uint(nb)).GetBestPlate();

            if (nbPlate == int(ownPlate))
            {
                sumOwn += HealpixPixToVec(uint(nb), order);
                countOwn += 1u;
            }
            else if (nbPlate == int(otherPlate))
            {
                sumOther += HealpixPixToVec(uint(nb), order);
                countOther += 1u;
            }
        }
    }

    normal = float3(0.0f, 0.0f, 0.0f);

    if (countOther == 0u)
    {
        return false;
    }

    const float3 centroidOwn = (countOwn > 0u) ? (sumOwn / float(countOwn)) : worldPos;
    const float3 across = sumOther / float(countOther) - centroidOwn;
    const float3 tangent = across - dot(across, worldPos) * worldPos;
    const float tangentLen = length(tangent);

    if (tangentLen < 1.0e-6f)
    {
        return false;
    }

    normal = tangent / tangentLen;
    return true;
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
    bool prevHasOceanNb = false;
    int otherPlates[k_MaxBoundaryOtherPlates] = { -1, -1, -1 };
    float bestDotOther[k_MaxBoundaryOtherPlates] = { -2.0f, -2.0f, -2.0f };
    bool otherHasOceanNb[k_MaxBoundaryOtherPlates] = { false, false, false };
    float3 towardOther[k_MaxBoundaryOtherPlates] = {
        float3(0.0f, 0.0f, 0.0f),
        float3(0.0f, 0.0f, 0.0f),
        float3(0.0f, 0.0f, 0.0f)
    };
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
        const bool nbIsOcean = (Globals.PlanetConfig.QpSolverEnabled != 0u) &&
            !LoadCrustFlagsIn(PlateCellReadAddress(uint(neighborPlate), nbCell, Globals.StepFrame.PointCount)).IsContinental();

        if (neighborPlate == int(prevPlate))
        {
            const float3 nbCellWorld = PlateToWorld(HealpixPixToVec(nbCell, order), rotPrev);
            bestDotPrev = max(bestDotPrev, dot(worldPos, nbCellWorld));
            prevHasOceanNb = prevHasOceanNb || nbIsOcean;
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
        otherHasOceanNb[slot] = otherHasOceanNb[slot] || nbIsOcean;
        const float3 nbOffset = HealpixPixToVec(uint(neighbor), order) - worldPos;
        const float nbOffsetLen = length(nbOffset);

        if (nbOffsetLen > 1.0e-6f)
        {
            towardOther[slot] += nbOffset / nbOffsetLen;
        }
    }

    if (otherPlateCount == 0u)
    {
        return prevPlate;
    }

    const bool useKinematicRule = Globals.PlanetConfig.QpSolverEnabled != 0u;
    const float4 polePrev = useKinematicRule ? LoadPoleRates(prevPlate) : float4(0.0f, 0.0f, 0.0f, 0.0f);
    const float3 velPrev = useKinematicRule
        ? (cross(polePrev.xyz * polePrev.w, worldPos) * Globals.PlanetConfig.PlanetRadiusKm)
        : float3(0.0f, 0.0f, 0.0f);

    uint bestPlate = prevPlate;
    float bestDot = bestDotPrev;
    bool anyOpening = false;

    for (uint k = 0u; k < otherPlateCount; ++k)
    {
        const uint candidatePlate = uint(otherPlates[k]);
        bool isOpeningPair = false;

        if (useKinematicRule)
        {
            float3 normal;

            if (CentroidBoundaryNormal(point, prevPlate, candidatePlate, normal))
            {
                const float4 poleCand = LoadPoleRates(candidatePlate);
                const float3 velCand = cross(poleCand.xyz * poleCand.w, worldPos) * Globals.PlanetConfig.PlanetRadiusKm;
                isOpeningPair = dot(velCand - velPrev, normal) > 0.0f;
            }
        }
        else
        {
            isOpeningPair = (LoadBoundaryMotion(point) == k_BoundarySpreading);
        }

        if (isOpeningPair)
        {
            anyOpening = true;
        }

        if (!isOpeningPair || bestDotOther[k] <= bestDot)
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

    // Track M1a race-free non-opening continent skirt handoff: if prevPlate has no ocean neighbor at a non-opening
    // boundary, first hand the gap to the nearest adjacent oceanic plate (so mature neighbor ocean fills the seam),
    // else to an adjacent plate whose target cell is already alive (zero continental cloning).
    if (useKinematicRule && bestPlate == prevPlate && !anyOpening && !prevHasOceanNb)
    {
        float bestOceanDot = -2.0f;
        uint bestOceanPlate = prevPlate;

        for (uint k = 0u; k < otherPlateCount; ++k)
        {
            if (!otherHasOceanNb[k])
            {
                continue;
            }

            const uint candPlate = uint(otherPlates[k]);

            if (bestDotOther[k] > bestOceanDot || (bestDotOther[k] == bestOceanDot && candPlate < bestOceanPlate))
            {
                bestOceanDot = bestDotOther[k];
                bestOceanPlate = candPlate;
            }
        }

        if (bestOceanPlate != prevPlate)
        {
            bestPlate = bestOceanPlate;
        }
        else
        {
            float bestAliveDot = -2.0f;
            uint bestAlivePlate = prevPlate;

            for (uint k = 0u; k < otherPlateCount; ++k)
            {
                const uint candPlate = uint(otherPlates[k]);
                const uint candCell = GapTargetCell(point, candPlate);

                if (!LoadCrustFlagsIn(PlateCellReadAddress(candPlate, candCell, Globals.StepFrame.PointCount)).IsAlive())
                {
                    continue;
                }

                if (bestDotOther[k] > bestAliveDot || (bestDotOther[k] == bestAliveDot && candPlate < bestAlivePlate))
                {
                    bestAliveDot = bestDotOther[k];
                    bestAlivePlate = candPlate;
                }
            }

            bestPlate = bestAlivePlate;
        }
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

    const uint order = Globals.StepFrame.HealpixOrder;
    const uint pointCount = Globals.StepFrame.PointCount;
    const float3 cellWorld = PlateToWorld(HealpixPixToVec(cell, order), LoadRotation(plate));
    const uint worldPoint = HealpixVecToPix(cellWorld, order);
    const float3 worldPointVec = HealpixPixToVec(worldPoint, order);
    HealpixDecode(worldPoint, order, baseFace, faceX, faceY);

    int otherPlates[k_MaxBoundaryOtherPlates] = { -1, -1, -1 };
    uint otherPlateCount = 0u;

    for (uint direction = 0u; direction < 8u; ++direction)
    {
        const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, k_NeighborDeltaX[direction],
                                             k_NeighborDeltaY[direction], order);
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
            if (otherPlateCount < k_MaxBoundaryOtherPlates)
            {
                otherPlates[otherPlateCount] = neighborPlate;
                otherPlateCount += 1u;
            }
        }
    }

    if (Globals.PlanetConfig.QpSolverEnabled != 0u)
    {
        // Track M1a label-free kinematic I1 rule using a smooth 5x5 centroid-to-centroid boundary normal (eliminates
        // 45-degree 1-ring quantization comb teeth while never depending on BoundaryClassIn or EdgeChain labels).
        if (otherPlateCount == 0u)
        {
            if (uncopiedOceanSource != k_NoCopySource)
            {
                return uncopiedOceanSource;
            }

            if (oceanSource != k_NoCopySource)
            {
                return oceanSource;
            }

            if (continentalSource != k_NoCopySource)
            {
                return continentalSource | GapHoleCopyBit;
            }

            return EncodeNewOceanGap(plate);
        }

        float3 sumOwn = float3(0.0f, 0.0f, 0.0f);
        uint countOwn = 0u;
        float3 sumOther[k_MaxBoundaryOtherPlates] = {
            float3(0.0f, 0.0f, 0.0f),
            float3(0.0f, 0.0f, 0.0f),
            float3(0.0f, 0.0f, 0.0f)
        };
        uint countOther[k_MaxBoundaryOtherPlates] = { 0u, 0u, 0u };

        for (int dy = -k_BoundaryNormalRadius; dy <= k_BoundaryNormalRadius; ++dy)
        {
            for (int dx = -k_BoundaryNormalRadius; dx <= k_BoundaryNormalRadius; ++dx)
            {
                if (dx == 0 && dy == 0)
                {
                    continue;
                }

                const int nb = HealpixNeighbor(baseFace, faceX, faceY, dx, dy, order);

                if (nb < 0)
                {
                    continue;
                }

                const int nbPlate = LoadOwnersIn(uint(nb)).GetBestPlate();

                if (nbPlate < 0)
                {
                    continue;
                }

                const float3 nbPos = HealpixPixToVec(uint(nb), order);

                if (nbPlate == int(plate))
                {
                    sumOwn += nbPos;
                    countOwn += 1u;
                    continue;
                }

                [unroll]
                for (uint k = 0u; k < k_MaxBoundaryOtherPlates; ++k)
                {
                    if (k < otherPlateCount && otherPlates[k] == nbPlate)
                    {
                        sumOther[k] += nbPos;
                        countOther[k] += 1u;
                        break;
                    }
                }
            }
        }

        const float3 centroidOwn = (countOwn > 0u) ? (sumOwn / float(countOwn)) : worldPointVec;
        const float4 poleOwn = LoadPoleRates(plate);
        const float3 velOwn = cross(poleOwn.xyz * poleOwn.w, worldPointVec) * Globals.PlanetConfig.PlanetRadiusKm;
        bool hasValidNormal = false;
        float maxOpeningSpeed = -1.0e9f;
        float maxOpeningSin = -1.0f;

        for (uint k = 0u; k < otherPlateCount; ++k)
        {
            if (countOther[k] == 0u)
            {
                continue;
            }

            const float3 centroidOther = sumOther[k] / float(countOther[k]);
            const float3 across = centroidOther - centroidOwn;
            const float3 tangent = across - dot(across, worldPointVec) * worldPointVec;
            const float tangentLen = length(tangent);

            if (tangentLen < 1.0e-6f)
            {
                continue;
            }

            const float3 normal = tangent / tangentLen;
            const float4 poleOther = LoadPoleRates(uint(otherPlates[k]));
            const float3 velOther = cross(poleOther.xyz * poleOther.w, worldPointVec) * Globals.PlanetConfig.PlanetRadiusKm;
            const float3 relVel = velOther - velOwn;
            const float openingSpeed = dot(relVel, normal);
            const float relSpeed = length(relVel);
            const float openingSin = (relSpeed > 1.0e-4f) ? (openingSpeed / relSpeed) : 0.0f;

            if (!hasValidNormal || openingSpeed > maxOpeningSpeed)
            {
                maxOpeningSpeed = openingSpeed;
                maxOpeningSin = openingSin;
                hasValidNormal = true;
            }
        }

        // A 1-cell gap inside a compressive continental suture (lambda > 0, no oceanic neighbor) cannot birth
        // new oceanic crust; close the pocket by copying the adjacent continental cell.
        if (continentalSource != k_NoCopySource && oceanSource == k_NoCopySource)
        {
            bool onCompressiveSuture = false;

            for (uint k = 0u; k < otherPlateCount; ++k)
            {
                const uint otherP = uint(otherPlates[k]);
                if (IsSutureCompressive(min(plate, otherP), max(plate, otherP), worldPoint))
                {
                    onCompressiveSuture = true;
                    break;
                }
            }

            if (onCompressiveSuture)
            {
                return continentalSource | GapHoleCopyBit;
            }
        }

        // True spreading (opening > 0.5 km/My and steeper than TransformDeadBandSin = sin 20 deg) births fresh 0 My
        // oceanic crust cleanly, even on ultraslow ridges (avoids alternating 0 My / old-crust comb teeth across a
        // 5 km/My speed cutoff). Pure/oblique transforms (< 20 deg) continue existing ocean crust; closing boundaries
        // (opening <= 0) never birth 0 My crust.
        if (hasValidNormal &&
            maxOpeningSpeed > 0.5f &&
            maxOpeningSin >= Globals.PlanetConfig.TransformDeadBandSin)
        {
            return EncodeNewOceanGap(plate);
        }

        if (uncopiedOceanSource != k_NoCopySource)
        {
            return uncopiedOceanSource;
        }

        if (oceanSource != k_NoCopySource)
        {
            return oceanSource;
        }

        if (hasValidNormal && maxOpeningSpeed > 0.0f)
        {
            return EncodeNewOceanGap(plate);
        }

        if (continentalSource != k_NoCopySource)
        {
            return continentalSource | GapHoleCopyBit;
        }

        return EncodeNewOceanGap(plate);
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

