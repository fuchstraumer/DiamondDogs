implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;
__include Boundaries.Classify;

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
    const uint flat = PlateCellReadAddress(plate, cell, StepParams.PointCount);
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
        const uint topFlat = PlateCellReadAddress(uint(topPlate), uint(owners.GetBestCell()), StepParams.PointCount);
        const uint underFlat = PlateCellReadAddress(uint(underPlate), uint(owners.GetSecondCell()), StepParams.PointCount);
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

        const uint topFlat = PlateCellReadAddress(uint(topPlate), uint(owners.GetBestCell()), StepParams.PointCount);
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
            const uint neighborFlat = PlateCellReadAddress(uint(neighborPlate), uint(neighborOwners.GetBestCell()), StepParams.PointCount);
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
