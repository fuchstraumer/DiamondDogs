implementing PlanetLab;

// Pass 3 of the plate port: new ocean crust at ridges, removal of crust that subducts, and the four front values
// that passes 4 to 6 read. Reference: tectonics.Step, first half. Two dispatches: the removal and the front values
// read the crust flags after the gap writes of the first dispatch. The crust flags and CrustBirth are the arrays
// that passes 1 and 2 read (Buffers.slang).

struct Pass3Params
{
    float Time;
};

ConstantBuffer<Pass3Params> Pass3Constants;

static const float PlanetRadiusKm = 6370.0f;
static const float MaximumPlateSpeed = 100.0f;
static const float MantleVigor = 1.0f;
static const float TrenchElevation = -10.0f;
static const float PeakElevation = 10.0f;
static const float ConvergentBoundarySpeedThreshold = 5.0f;
static const float DivergentBoundarySpeedThreshold = 5.0f;
// ClassifyGap's marker for "no copy source found". It is never written to GapSource
static const int k_NoCopySource = -1;
// Bit set in GapSource when a cell fills an interior lattice hole (6+ live neighbors), which does not set
// CrustFlagCopied; non-spreading boundary copies leave this bit clear so they cannot chain across steps.
static const int GapHoleCopyBit = 0x40000000;
// Encoded spreading-gap new crust in GapSource: bit 31 set, bit 30 clear.
// The low 5 bits store chosenPlate (0..31). The new crust is born at Time.
static const uint GapEncodedTagMask = 0xC0000000u;
static const uint GapEncodedNewCrustTag = 0x80000000u;
// Encoded keep-existing in GapSource: bits 31 and 30 set, and chosenPlate in the low 5 bits. The target cell is
// already alive, so the fill only points Owners at it.
static const uint GapEncodedKeepTag = 0xC0000000u;
// a gap cell with this many live neighbours of its own plate (of 8) is a hole in the lattice, not a plate edge
static const uint HoleLiveNeighbors = 6u;
static const uint k_MaxBoundaryOtherPlates = 3u;

static const uint FrontTypeNone = 0u;
static const uint FrontTypeSubductionOverlap = 1u;
static const uint FrontTypeSubductionBorder = 2u;
static const uint FrontTypeCollision = 3u;

static const uint k_CardinalNeighborIndices[4] = { 0u, 2u, 4u, 6u };

float4 LoadPoleRates(uint plate);
void WriteNewOceanCrust(uint flat);
FrontState ComputeFrontValues(in CrustFlagBits crustFlagsUnder,
                              in uint point,
                              in float3 worldPoint,
                              in int topPlate,
                              in int underPlate,
                              in uint underFlat,
                              in uint subduction);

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

    return uint(source & ~GapHoleCopyBit) / StepParams.PointCount;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void FillGapsCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;
    if (point >= StepParams.PointCount)
    {
        return;
    }

    const OwnersData owners = LoadOwners(point);
    int plate = owners.GetBestPlate();
    int cell = owners.GetBestCell();

    if (plate == -1)
    {
        float3 worldPoint = HealpixPixToVec(point, StepParams.HealpixOrder);
        plate = PreviousPlate.Load(point);
        float3x4 rotation = LoadRotation(uint(plate));
        worldPoint = WorldToPlate(worldPoint, rotation);
        cell = int(HealpixVecToPix(worldPoint, StepParams.HealpixOrder));
        WriteNewOceanCrust(PlateCellIndex(uint(plate), uint(cell), StepParams.PointCount));
        StoreOwners(point, int2(plate, cell), owners.Data.zw);
    }

    PreviousPlate.Store(point, plate);
}

uint GapTargetCell(uint point, uint plate);
uint PickSymmetricRidgePlate(uint point, uint prevPlate);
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
    if (point >= StepParams.PointCount)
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
void FillSpreadingGapsCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;
    if (point >= StepParams.PointCount)
    {
        return;
    }

    const OwnersData owners = LoadOwners(point);
    int plate = owners.GetBestPlate();

    if (plate == -1)
    {
        // every outcome fills the cell of the plate that ClassifyGapsCS chose. (fixed: copies and keeps used
        // PreviousPlate, so a gap that switched plates wrote another plate's crust into a cell of its previous plate)
        const int source = GapSourceIn.Load(point);
        plate = int(GapSourcePlate(source));
        const uint cell = GapTargetCell(point, uint(plate));
        const uint targetFlat = PlateCellIndex(uint(plate), cell, StepParams.PointCount);

        if (IsEncodedNewOceanGap(source))
        {
            WriteNewOceanCrust(targetFlat);
        }
        else if (!IsEncodedKeepExistingGap(source))
        {
            const bool isHoleCopy = (source & GapHoleCopyBit) != 0;
            const uint sourceFlat = uint(source & ~GapHoleCopyBit);
            CopyCrust(sourceFlat, targetFlat, !isHoleCopy);
        }

        StoreOwners(point, int2(plate, int(cell)), owners.Data.zw);
    }

    PreviousPlate.Store(point, plate);
}

// The lattice cell of the plate that a gap point fills: the cell nearest to the point in the plate frame.
uint GapTargetCell(uint point, uint plate)
{
    const float3 worldPoint = HealpixPixToVec(point, StepParams.HealpixOrder);
    const float3 localPoint = WorldToPlate(worldPoint, LoadRotation(plate));
    return HealpixVecToPix(localPoint, StepParams.HealpixOrder);
}

// For a spreading world gap, assigns the gap to whichever diverging plate has its nearest live crust cell
// closer to the world point (breaking PreviousPlate's one-sided ridge bias). Non-spreading gaps stay with prevPlate.
uint PickSymmetricRidgePlate(uint point, uint prevPlate)
{
    const uint prevCell = GapTargetCell(point, prevPlate);

    if (LoadCrustFlagsIn(PlateCellIndex(prevPlate, prevCell, StepParams.PointCount)).IsAlive())
    {
        return prevPlate;
    }

    const uint order = StepParams.HealpixOrder;
    const float3 worldPos = HealpixPixToVec(point, order);
    const float3x4 rotPrev = LoadRotation(prevPlate);
    uint baseFace;
    int faceX;
    int faceY;
    HealpixDecode(point, order, baseFace, faceX, faceY);

    float bestDotPrev = -2.0f;
    int otherPlates[k_MaxBoundaryOtherPlates] = { -1, -1, -1 };
    float3 towardOthers[k_MaxBoundaryOtherPlates] =
    {
        float3(0.0f, 0.0f, 0.0f),
        float3(0.0f, 0.0f, 0.0f),
        float3(0.0f, 0.0f, 0.0f),
    };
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

        const float3 offset = HealpixPixToVec(uint(neighbor), order) - worldPos;
        const float offsetLength = length(offset);

        if (offsetLength > 1.0e-6f)
        {
            towardOthers[slot] += offset / offsetLength;
        }
    }

    if (otherPlateCount == 0u)
    {
        return prevPlate;
    }

    const float4 polePrev = LoadPoleRates(prevPlate);
    const float3 velocityPrev = cross(polePrev.xyz * polePrev.w, worldPos) * PlanetRadiusKm;
    uint bestPlate = prevPlate;
    float bestDot = bestDotPrev;

    for (uint k = 0u; k < otherPlateCount; ++k)
    {
        if (bestDotOther[k] <= bestDot)
        {
            continue;
        }

        const float3 tangent = towardOthers[k] - dot(towardOthers[k], worldPos) * worldPos;
        const float tangentLength = length(tangent);

        if (tangentLength < 1.0e-6f)
        {
            continue;
        }

        const uint candidatePlate = uint(otherPlates[k]);
        const float4 poleOther = LoadPoleRates(candidatePlate);
        const float3 velocityOther = cross(poleOther.xyz * poleOther.w, worldPos) * PlanetRadiusKm;
        const float openingSpeed = dot(velocityOther - velocityPrev, tangent / tangentLength);

        if (openingSpeed <= DivergentBoundarySpeedThreshold)
        {
            continue;
        }

        const uint candidateCell = GapTargetCell(point, candidatePlate);

        if (LoadCrustFlagsIn(PlateCellIndex(candidatePlate, candidateCell, StepParams.PointCount)).IsAlive())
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
    if (LoadCrustFlagsIn(PlateCellIndex(plate, cell, StepParams.PointCount)).IsAlive())
    {
        return EncodeKeepExistingGap(plate);
    }

    uint baseFace;
    int faceX;
    int faceY;
    int uncopiedOceanSource = k_NoCopySource;

    HealpixDecode(cell, StepParams.HealpixOrder, baseFace, faceX, faceY);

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
                                             k_NeighborDeltaY[direction], StepParams.HealpixOrder);
        if (neighbor < 0)
        {
            continue;
        }

        const uint neighborFlat = PlateCellIndex(plate, uint(neighbor), StepParams.PointCount);
        const CrustFlagBits neighborFlags = LoadCrustFlagsIn(neighborFlat);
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

    const float3 cellWorld = PlateToWorld(HealpixPixToVec(cell, StepParams.HealpixOrder), LoadRotation(plate));
    const uint worldPoint = HealpixVecToPix(cellWorld, StepParams.HealpixOrder);
    const float3 position = HealpixPixToVec(worldPoint, StepParams.HealpixOrder);
    HealpixDecode(worldPoint, StepParams.HealpixOrder, baseFace, faceX, faceY);

    int otherPlates[k_MaxBoundaryOtherPlates] = { -1, -1, -1 };
    float3 towardOthers[k_MaxBoundaryOtherPlates] =
    {
        float3(0.0f, 0.0f, 0.0f),
        float3(0.0f, 0.0f, 0.0f),
        float3(0.0f, 0.0f, 0.0f),
    };
    uint otherPlateCount = 0u;

    for (uint direction = 0u; direction < 8u; ++direction)
    {
        const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, k_NeighborDeltaX[direction],
                                             k_NeighborDeltaY[direction], StepParams.HealpixOrder);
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

        const float3 offset = HealpixPixToVec(uint(neighbor), StepParams.HealpixOrder) - position;
        const float offsetLength = length(offset);

        if (offsetLength > 1.0e-6f)
        {
            towardOthers[slot] += offset / offsetLength;
        }
    }

    bool isSpreading = otherPlateCount == 0u;

    if (otherPlateCount > 0u)
    {
        const float4 polePlate = LoadPoleRates(plate);
        const float3 velocityPlate = cross(polePlate.xyz * polePlate.w, position) * PlanetRadiusKm;

        for (uint k = 0u; k < otherPlateCount; ++k)
        {
            const float3 tangent = towardOthers[k] - dot(towardOthers[k], position) * position;
            const float tangentLength = length(tangent);

            if (tangentLength < 1.0e-6f)
            {
                isSpreading = true;
                continue;
            }

            const float4 poleOther = LoadPoleRates(uint(otherPlates[k]));
            const float3 velocityOther = cross(poleOther.xyz * poleOther.w, position) * PlanetRadiusKm;
            const float openingSpeed = dot(velocityOther - velocityPlate, tangent / tangentLength);

            if (openingSpeed > DivergentBoundarySpeedThreshold)
            {
                isSpreading = true;
            }
        }
    }

    // Refuse to chain boundary copies from already-copied cells: if an ultraslow or oblique boundary opens
    // beyond a 1-cell lattice buffer, birth fresh oceanic crust instead of extruding a frozen timestamp.
    if (isSpreading || uncopiedOceanSource == k_NoCopySource)
    {
        return EncodeNewOceanGap(plate);
    }

    return uncopiedOceanSource;
}

void CopyCrust(uint sourceFlat, uint targetFlat, bool markCopied)
{
    const CrustFlagBits sourceFlags = LoadCrustFlags(sourceFlat);
    const uint copiedBit = (markCopied && !sourceFlags.IsContinental()) ? CrustFlagCopied : 0u;
    StoreCrustFlags(targetFlat, PackCrustFlags(true, sourceFlags.IsContinental()) | copiedBit);
    StoreCrustState(targetFlat, LoadCrustState(sourceFlat));
}

void RunSubductionFronts(uint point, bool killUnderCell, float subductionInitAgeMy);

float ConvergenceThresholdForAge(float underAgeMy, float subductionInitAgeMy)
{
    if (subductionInitAgeMy > 0.0f && underAgeMy >= subductionInitAgeMy)
    {
        return 0.0f;
    }

    return ConvergentBoundarySpeedThreshold;
}

// The reference port: each world point kills the lattice cell of its second plate, then writes the front values.
// The verify runs use it, because the frozen reference does the same. Lattices are rotated, so it misses the cells
// that no world point samples, and it can kill a cell that is the top cell at a nearby point.
[shader("compute")]
[numthreads(64, 1, 1)]
void RemoveSubductedCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;
    if (point >= StepParams.PointCount)
    {
        return;
    }

    RunSubductionFronts(point, true, 0.0f);
}

// The same front values with no kill. KillSubductedCS does the kill after it, so no thread here reads a flag that
// another thread writes.
[shader("compute")]
[numthreads(64, 1, 1)]
void SubductionFrontsCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;
    if (point >= StepParams.PointCount)
    {
        return;
    }

    RunSubductionFronts(point, false, ShapingConstants.SubductionInitAgeMy);
}

// True when Owners shows this cell on top at one of the 8 neighbours of worldPoint. Callers check worldPoint first.
// Owners maps a world point to a cell by rounding in the plate frame, and the kill maps a cell to a world point by
// rounding in the world frame. The two roundings differ near pixel edges, so a cell that is on top somewhere can map
// to a point where another plate is on top; any world point that maps to this cell lies within one pixel of worldPoint.
bool IsTopCellAtNeighbor(uint worldPoint, int plate, int cell)
{
    uint baseFace;
    int faceX;
    int faceY;
    HealpixDecode(worldPoint, StepParams.HealpixOrder, baseFace, faceX, faceY);

    for (uint direction = 0u; direction < 8u; ++direction)
    {
        const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, k_NeighborDeltaX[direction],
                                             k_NeighborDeltaY[direction], StepParams.HealpixOrder);
        if (neighbor < 0)
        {
            continue;
        }

        if (all(LoadOwnersIn(uint(neighbor)).Data.xy == int2(plate, cell)))
        {
            return true;
        }
    }

    return false;
}

void KillIfSubducted(uint plate, uint cell);
bool EstimateBoundaryNormalTowardPlate(in float3 worldPos, uint worldPoint, uint targetPlate, out float3 outNormal);
bool IsOverlapClosingFasterThan(in float3 worldPos, uint worldPoint, uint topPlate, uint underPlate, float minClosingSpeed);

// Estimates the tangent unit normal at worldPos pointing from worldPoint toward exposed 8-ring
// neighbors owned by targetPlate. Returns false when targetPlate has no exposed neighbor in the
// 8-ring or the summed directions cancel.
bool EstimateBoundaryNormalTowardPlate(in float3 worldPos, uint worldPoint, uint targetPlate, out float3 outNormal)
{
    uint baseFace;
    int faceX;
    int faceY;
    HealpixDecode(worldPoint, StepParams.HealpixOrder, baseFace, faceX, faceY);

    float3 towardTarget = float3(0.0f, 0.0f, 0.0f);
    uint targetNeighbors = 0u;

    for (uint direction = 0u; direction < 8u; ++direction)
    {
        const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, k_NeighborDeltaX[direction],
                                             k_NeighborDeltaY[direction], StepParams.HealpixOrder);
        if (neighbor < 0)
        {
            continue;
        }

        const int neighborPlate = LoadOwnersIn(uint(neighbor)).GetBestPlate();
        if (neighborPlate != int(targetPlate))
        {
            continue;
        }

        const float3 offset = HealpixPixToVec(uint(neighbor), StepParams.HealpixOrder) - worldPos;
        const float offsetLength = length(offset);

        if (offsetLength > 1.0e-6f)
        {
            towardTarget += offset / offsetLength;
            targetNeighbors += 1u;
        }
    }

    if (targetNeighbors == 0u)
    {
        outNormal = float3(0.0f, 0.0f, 0.0f);
        return false;
    }

    const float3 tangent = towardTarget - dot(towardTarget, worldPos) * worldPos;
    const float tangentLength = length(tangent);

    if (tangentLength < 1.0e-6f)
    {
        outNormal = float3(0.0f, 0.0f, 0.0f);
        return false;
    }

    outNormal = tangent / tangentLength;
    return true;
}

// True when topPlate and underPlate are closing faster than minClosingSpeed along the estimated boundary
// normal at worldPoint (from topPlate toward exposed neighbors of underPlate). When underPlate has no
// exposed neighbor in the 8-ring of worldPoint (buried >= 2 cells deep inside topPlate) or the tangent
// normal cancels, return true so buried ocean crust is still subducted and never accumulates under the
// overriding plate.
bool IsOverlapClosingFasterThan(in float3 worldPos, uint worldPoint, uint topPlate, uint underPlate, float minClosingSpeed)
{
    float3 boundaryNormal;

    if (!EstimateBoundaryNormalTowardPlate(worldPos, worldPoint, underPlate, boundaryNormal))
    {
        return true;
    }

    const float4 poleTop = LoadPoleRates(topPlate);
    const float4 poleUnder = LoadPoleRates(underPlate);
    const float3 velocityTop = cross(poleTop.xyz * poleTop.w, worldPos) * PlanetRadiusKm;
    const float3 velocityUnder = cross(poleUnder.xyz * poleUnder.w, worldPos) * PlanetRadiusKm;
    const float closingSpeed = dot(velocityTop - velocityUnder, boundaryNormal);
    return closingSpeed > minClosingSpeed;
}

// Removes subducted ocean crust by gather over the lattice cells of every plate, in the live-group layout of
// CountLiveCellsCS: a group holds one 32 x 32 tile of one plate, and skips the tile when it is outside the plate's
// cap. The only cells outside the cap are this step's FillGaps crust, which is on top and so never killed.
[shader("compute")]
[numthreads(256, 1, 1)]
void KillSubductedCS(uint3 groupID : SV_GroupID, uint3 laneInGroup : SV_GroupThreadID)
{
    const LiveGroup liveGroup = FindLiveGroup(groupID.x);
    if (laneInGroup.x == 0u)
    {
        GroupCulled = IsLiveGroupOutsideCap(liveGroup) ? 1u : 0u;
    }

    GroupMemoryBarrierWithGroupSync();

    if (GroupCulled != 0u)
    {
        return;
    }

    [unroll(CellsPerThread)]
    for (uint step = 0u; step < CellsPerThread; ++step)
    {
        const uint cell = liveGroup.FirstCell + step * LiveGroupSize + laneInGroup.x;
        if (cell >= StepParams.PointCount)
        {
            break;
        }

        KillIfSubducted(liveGroup.Plate, cell);
    }
}

// A live ocean cell that is not on top at any world point near it, and that lies under another plate, dies. Each
// thread reads only Owners and writes only its own cells, so the result does not depend on thread order. Continental
// cells do not subduct: collision handles them.
void KillIfSubducted(uint plate, uint cell)
{
    const uint flat = PlateCellIndex(plate, cell, StepParams.PointCount);
    const CrustFlagBits flags = LoadCrustFlags(flat);
    if (!flags.IsAlive() || flags.IsContinental())
    {
        return;
    }

    const float3 localPos = HealpixPixToVec(cell, StepParams.HealpixOrder);
    const float3 worldPos = PlateToWorld(localPos, LoadRotation(plate));
    const uint worldPoint = HealpixVecToPix(worldPos, StepParams.HealpixOrder);
    const int topPlate = LoadOwnersIn(worldPoint).GetBestPlate();
    if (topPlate < 0 || topPlate == int(plate))
    {
        return;
    }

    // Kill covered ocean crust where plates converge faster than the age-dependent threshold (+5 km/My for young
    // ocean, relaxing to 0 km/My above SubductionInitAgeMy so old dense lithosphere initiates subduction at sliding
    // boundaries), or where the cell is buried >= 2 cells deep with no exposed underPlate neighbor in the 8-ring.
    const float cellAgeMy = max(Pass3Constants.Time - LoadCrustStateIn(flat).GetBirth(), 0.0f);
    const float minClosingSpeed = ConvergenceThresholdForAge(cellAgeMy, ShapingConstants.SubductionInitAgeMy);

    if (!IsTopCellAtNeighbor(worldPoint, int(plate), int(cell)) &&
        IsOverlapClosingFasterThan(HealpixPixToVec(worldPoint, StepParams.HealpixOrder),
                                   worldPoint,
                                   uint(topPlate),
                                   plate,
                                   minClosingSpeed))
    {
        StoreCrustFlags(flat, PackCrustFlags(false, false));
    }
}

void RunSubductionFronts(uint point, bool killUnderCell, float subductionInitAgeMy)
{
    FrontState frontState = ZeroFrontState();
    bool wroteFront = false;

    const OwnersData owners = LoadOwnersIn(point);
    const int topPlate = owners.GetBestPlate();
    const int underPlate = owners.GetSecondPlate();
    if (underPlate >= 0)
    {
        const float3 worldPoint = HealpixPixToVec(point, StepParams.HealpixOrder);
        const uint topFlat = PlateCellIndex(uint(topPlate), uint(owners.GetBestCell()), StepParams.PointCount);
        const uint underFlat = PlateCellIndex(uint(underPlate), uint(owners.GetSecondCell()), StepParams.PointCount);
        const CrustFlagBits crustFlagsTop = LoadCrustFlags(topFlat);
        const CrustFlagBits crustFlagsUnder = LoadCrustFlags(underFlat);
        const float underAgeMy = max(Pass3Constants.Time - LoadCrustStateIn(underFlat).GetBirth(), 0.0f);
        const float minClosingSpeed = crustFlagsUnder.IsContinental()
            ? ConvergentBoundarySpeedThreshold
            : ConvergenceThresholdForAge(underAgeMy, subductionInitAgeMy);
        const bool convergent = killUnderCell ||
            IsOverlapClosingFasterThan(worldPoint,
                                       point,
                                       uint(topPlate),
                                       uint(underPlate),
                                       minClosingSpeed);

        if (convergent)
        {
            const bool collision = crustFlagsTop.IsContinental() && crustFlagsUnder.IsContinental();
            const uint frontType = collision ? FrontTypeCollision : FrontTypeSubductionOverlap;
            frontState = ComputeFrontValues(crustFlagsUnder,
                                            point,
                                            worldPoint,
                                            topPlate,
                                            underPlate,
                                            underFlat,
                                            frontType);
            wroteFront = true;

            if (killUnderCell && !collision)
            {
                StoreCrustFlags(underFlat, PackCrustFlags(false, crustFlagsUnder.IsContinental()));
            }
        }
    }

    if (!wroteFront && topPlate >= 0)
    {
        // Continuous convergent-boundary detection via edge-sharing HEALPix neighbors so sub-cell
        // timesteps (v * dt < cellSpacing) maintain unbroken subduction trenches and colliding faults.
        uint baseFace;
        uint faceX;
        uint faceY;
        HealpixDecode(point, StepParams.HealpixOrder, baseFace, faceX, faceY);

        int bestNeighborPlate = -1;
        uint bestNeighborFlat = 0u;
        CrustFlagBits bestNeighborFlags = { 0u };
        uint bestFrontType = FrontTypeNone;
        float bestClosingSpeed = -1.0e9f;

        const uint topFlat = PlateCellIndex(uint(topPlate), uint(owners.GetBestCell()), StepParams.PointCount);
        const float3 worldPoint = HealpixPixToVec(point, StepParams.HealpixOrder);
        bool loadedTopState = false;
        CrustFlagBits topFlags = { 0u };
        float topBirth = 0.0f;
        float3 topVelocity = float3(0.0f, 0.0f, 0.0f);

        [unroll]
        for (uint cardinal = 0u; cardinal < 4u; ++cardinal)
        {
            const uint dirIndex = k_CardinalNeighborIndices[cardinal];
            const int neighborPoint = HealpixNeighbor(baseFace, int(faceX), int(faceY),
                                                      k_NeighborDeltaX[dirIndex], k_NeighborDeltaY[dirIndex],
                                                      StepParams.HealpixOrder);
            if (neighborPoint < 0)
            {
                continue;
            }

            const OwnersData neighborOwners = LoadOwnersIn(uint(neighborPoint));
            const int neighborPlate = neighborOwners.GetBestPlate();
            if (neighborPlate < 0 || neighborPlate == topPlate)
            {
                continue;
            }

            if (!loadedTopState)
            {
                topFlags = LoadCrustFlags(topFlat);
                topBirth = LoadCrustStateIn(topFlat).GetBirth();
                const float4 poleRatesTop = LoadPoleRates(uint(topPlate));
                topVelocity = cross(poleRatesTop.xyz * poleRatesTop.w, worldPoint) * PlanetRadiusKm;
                loadedTopState = true;
            }

            const float4 poleRatesNeighbor = LoadPoleRates(uint(neighborPlate));
            const float3 neighborVelocity = cross(poleRatesNeighbor.xyz * poleRatesNeighbor.w, worldPoint) * PlanetRadiusKm;
            const float3 neighborPos = HealpixPixToVec(uint(neighborPoint), StepParams.HealpixOrder);
            float3 towardNeighbor;

            if (killUnderCell || !EstimateBoundaryNormalTowardPlate(worldPoint, point, uint(neighborPlate), towardNeighbor))
            {
                towardNeighbor = normalize(neighborPos - worldPoint);
            }

            const float closingSpeed = dot(topVelocity - neighborVelocity, towardNeighbor);
            const uint neighborFlat = PlateCellIndex(uint(neighborPlate), uint(neighborOwners.GetBestCell()), StepParams.PointCount);
            const CrustFlagBits neighborFlags = LoadCrustFlags(neighborFlat);
            const float neighborBirth = LoadCrustStateIn(neighborFlat).GetBirth();
            const float neighborAgeMy = max(Pass3Constants.Time - neighborBirth, 0.0f);
            const float minClosingSpeed = (killUnderCell || neighborFlags.IsContinental())
                ? ConvergentBoundarySpeedThreshold
                : ConvergenceThresholdForAge(neighborAgeMy, subductionInitAgeMy);

            if (closingSpeed <= minClosingSpeed || closingSpeed <= bestClosingSpeed)
            {
                continue;
            }

            uint candidateType = FrontTypeNone;
            if (topFlags.IsContinental() && neighborFlags.IsContinental())
            {
                candidateType = FrontTypeCollision;
            }
            else if (topFlags.IsContinental() && !neighborFlags.IsContinental())
            {
                candidateType = FrontTypeSubductionBorder;
            }
            else if (!topFlags.IsContinental() && !neighborFlags.IsContinental())
            {
                if (topBirth > neighborBirth || (topBirth == neighborBirth && topPlate < neighborPlate))
                {
                    candidateType = FrontTypeSubductionBorder;
                }
            }

            if (candidateType != FrontTypeNone)
            {
                bestClosingSpeed = closingSpeed;
                bestNeighborPlate = neighborPlate;
                bestNeighborFlat = neighborFlat;
                bestNeighborFlags = neighborFlags;
                bestFrontType = candidateType;
            }
        }

        if (bestFrontType != FrontTypeNone)
        {
            frontState = ComputeFrontValues(bestNeighborFlags,
                                            point,
                                            worldPoint,
                                            topPlate,
                                            bestNeighborPlate,
                                            bestNeighborFlat,
                                            bestFrontType);
        }
    }

    StoreFrontState(point, frontState);
}

float4 LoadPoleRates(uint plate)
{
    return PoleRatesIn.Load(plate);
}

void WriteNewOceanCrust(uint flat)
{
    const uint newFlagBits = PackCrustFlags(true, false);
    StoreCrustFlags(flat, newFlagBits);
    StoreCrustState(flat, 0.0f, Pass3Constants.Time, Pass3Constants.Time, 0);
}

FrontState ComputeFrontValues(in CrustFlagBits crustFlagsUnder,
                              in uint point,
                              in float3 worldPoint,
                              in int topPlate,
                              in int underPlate,
                              in uint underFlat,
                              in uint subduction)
{
    const CrustStateData crustState = LoadCrustStateIn(underFlat);
    const float age = Pass3Constants.Time - crustState.GetBirth();
    float base = 0.5f;
    if (!crustFlagsUnder.IsContinental())
    {
        // the reference curve, not OceanFloorElevationKm: this only scales the front strength, and the verify run
        // compares it against the frozen reference
        base = max(-(2.6f + 0.345f * sqrt(age)), -6.0f);
    }

    const float height = (base + crustState.GetRelief() - TrenchElevation) / (PeakElevation - TrenchElevation);
    const float transferBase = clamp(height, 0.0f, 1.0f);
    const float transfer = transferBase * transferBase;
    const float4 poleRatesTop = LoadPoleRates(uint(topPlate));
    const float4 poleRatesUnder = LoadPoleRates(uint(underPlate));
    const float3 spin = (poleRatesTop.xyz * poleRatesTop.w) - (poleRatesUnder.xyz * poleRatesUnder.w);
    const float speed = length(cross(spin, worldPoint)) * PlanetRadiusKm;
    const float strength = clamp(speed / MaximumPlateSpeed, 0.0f, MantleVigor) * transfer;
    return { float4(strength, speed, age, asfloat(subduction)) };
}
