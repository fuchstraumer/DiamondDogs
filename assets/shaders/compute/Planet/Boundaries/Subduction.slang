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

    return Globals.PlanetConfig.ConvergentBoundarySpeedThreshold;
}

// The reference port: each world point kills the lattice cell of its second plate, then writes the front values.
// The verify runs use it, because the frozen reference does the same. Lattices are rotated, so it misses the cells
// that no world point samples, and it can kill a cell that is the top cell at a nearby point.

[shader("compute")]
[numthreads(64, 1, 1)]
void SubductionFrontsCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;
    if (point >= Globals.StepFrame.PointCount)
    {
        return;
    }

    RunSubductionFronts(point, false, Globals.PlanetConfig.SubductionInitAgeMy);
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
    HealpixDecode(worldPoint, Globals.StepFrame.HealpixOrder, baseFace, faceX, faceY);

    for (uint direction = 0u; direction < 8u; ++direction)
    {
        const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, k_NeighborDeltaX[direction],
                                             k_NeighborDeltaY[direction], Globals.StepFrame.HealpixOrder);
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
void AddSlabFlux(uint plate, float3 localPos, float cellAgeMy);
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
    HealpixDecode(worldPoint, Globals.StepFrame.HealpixOrder, baseFace, faceX, faceY);

    float3 towardTarget = float3(0.0f, 0.0f, 0.0f);
    uint targetNeighbors = 0u;

    for (uint direction = 0u; direction < 8u; ++direction)
    {
        const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, k_NeighborDeltaX[direction],
                                             k_NeighborDeltaY[direction], Globals.StepFrame.HealpixOrder);
        if (neighbor < 0)
        {
            continue;
        }

        const int neighborPlate = LoadOwnersIn(uint(neighbor)).GetBestPlate();
        if (neighborPlate != int(targetPlate))
        {
            continue;
        }

        const float3 offset = HealpixPixToVec(uint(neighbor), Globals.StepFrame.HealpixOrder) - worldPos;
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
    const float3 velocityTop = cross(poleTop.xyz * poleTop.w, worldPos) * Globals.PlanetConfig.PlanetRadiusKm;
    const float3 velocityUnder = cross(poleUnder.xyz * poleUnder.w, worldPos) * Globals.PlanetConfig.PlanetRadiusKm;
    const float closingSpeed = dot(velocityTop - velocityUnder, boundaryNormal);
    return closingSpeed > minClosingSpeed;
}

// Removes subducted ocean crust by gather over the lattice cells of every plate, in the live-group layout of
// CountLiveCellsCS: a group holds one 32 x 32 tile (16 sparse 8 x 8 tiles) of one plate, and skips the group
// immediately when none of those 16 tiles are mapped in TilePageTableIn.
[shader("compute")]
[numthreads(256, 1, 1)]
void KillSubductedCS(uint3 groupID : SV_GroupID, uint3 laneInGroup : SV_GroupThreadID)
{
    const LiveGroup liveGroup = FindLiveGroup(groupID.x);
    if (IsLiveGroupUnmapped(liveGroup, laneInGroup.x))
    {
        return;
    }

    [unroll(CellsPerThread)]
    for (uint step = 0u; step < CellsPerThread; ++step)
    {
        const uint cell = liveGroup.FirstCell + step * LiveGroupSize + laneInGroup.x;
        if (cell >= Globals.StepFrame.PointCount)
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
    const uint flat = PlateCellReadAddress(plate, cell, Globals.StepFrame.PointCount);
    const CrustFlagBits flags = LoadCrustFlags(flat);
    if (!flags.IsAlive() || flags.IsContinental())
    {
        return;
    }

    const float3 localPos = HealpixPixToVec(cell, Globals.StepFrame.HealpixOrder);
    const float3 worldPos = PlateToWorld(localPos, LoadRotation(plate));
    const uint worldPoint = HealpixVecToPix(worldPos, Globals.StepFrame.HealpixOrder);
    const OwnersData topOwners = LoadOwnersIn(worldPoint);
    const int topPlate = topOwners.GetBestPlate();
    if (topPlate < 0 || topPlate == int(plate))
    {
        return;
    }

    // Kill covered ocean crust where plates converge faster than the age-dependent threshold (+5 km/My for young
    // ocean, relaxing to 0 km/My above SubductionInitAgeMy so old dense lithosphere initiates subduction at sliding
    // boundaries), or where the cell is buried >= 2 cells deep with no exposed underPlate neighbor in the 8-ring.
    const float cellAgeMy = max(Globals.StepFrame.Time - LoadCrustStateIn(flat).GetBirth(), 0.0f);
    const float minClosingSpeed = ConvergenceThresholdForAge(cellAgeMy, Globals.PlanetConfig.SubductionInitAgeMy);

    // Track E3: check persistent edge-chain kind and polarity at worldPoint.
    // On a confirmed Ridge/Transform or the overriding side of a confirmed Trench:
    //   - keep 1-cell edge overlaps alive (stops young-under-young hinge and transform kills),
    //   - cleanly trim buried (>= 2 cells deep) overlaps without crediting slab flux (D2: no pinned tiles).
    const uint chainWord = uint(EdgeChainSlotIn.Load(worldPoint));
    const bool hasChain = ChainWordSlot(chainWord) != 0u;
    const uint chainKind = ChainWordKind(chainWord);
    const bool confirmedNonTrench = hasChain && (chainKind == ChainKindRidge || chainKind == ChainKindTransform);
    bool wrongTrenchSide = false;

    if (hasChain && chainKind == ChainKindTrench)
    {
        const uint polarity = ChainWordPolarity(chainWord);
        const uint lowPlate = ChainWordLowPlate(chainWord);
        const uint highPlate = ChainWordHighPlate(chainWord);
        const bool pairMatch = (plate == lowPlate && uint(topPlate) == highPlate) ||
                               (plate == highPlate && uint(topPlate) == lowPlate);

        if (pairMatch)
        {
            if (polarity == ChainPolarityLowDown && plate != lowPlate)
            {
                wrongTrenchSide = true;
            }
            else if (polarity == ChainPolarityHighDown && plate != highPlate)
            {
                wrongTrenchSide = true;
            }
        }
    }

    const bool nonTrenchOverlap = (Globals.PlanetConfig.QpSolverEnabled == 0u) && (confirmedNonTrench || wrongTrenchSide);
    const float3 killWorldPos = HealpixPixToVec(worldPoint, Globals.StepFrame.HealpixOrder);
    float3 exposedNormal;
    const bool hasExposedSelf = EstimateBoundaryNormalTowardPlate(killWorldPos, worldPoint, plate, exposedNormal);

    // Decision D2: non-trench overlaps are trimmed cleanly without slab-flux credit (preventing pinned tiles and
    // 1-cell pinhole fragments), while young-crust edge overlaps (< DiagYoungKillMy) on non-trench chains are
    // protected from rift-hinge self-subduction.
    if (nonTrenchOverlap && hasExposedSelf && cellAgeMy < DiagYoungKillMy)
    {
        return;
    }

    // probe only (0 in every preset): keep young ocean that still touches its own plate's exposed crust; buried cells
    // still die. It tests how much of the young-under-young kill comes from the rift hinge.
    if (Globals.PlanetConfig.SubductionGuardAgeMy > 0.0f && cellAgeMy < Globals.PlanetConfig.SubductionGuardAgeMy &&
        hasExposedSelf)
    {
        return;
    }

    if (!IsTopCellAtNeighbor(worldPoint, int(plate), int(cell)) &&
        IsOverlapClosingFasterThan(killWorldPos,
                                   worldPoint,
                                   uint(topPlate),
                                   plate,
                                   minClosingSpeed))
    {
        StoreCrustFlags(flat, PackCrustFlags(false, false));

        if (!nonTrenchOverlap && Globals.PlanetConfig.SlabSinkTimeMy > 0.0f)
        {
            AddSlabFlux(plate, localPos, cellAgeMy);
        }

        const uint ageBin = min(uint(cellAgeMy / DiagKillAgeBinMy), DiagKillAgeBins - 1u);
        const uint diagBase = plate * DiagCellLossWords;
        DiagKillStats.Add(diagBase + ageBin, 1u);

        // diagnostics only: map chain kind to legacy class bins (0 none, 1 trench, 2 ridge, 3 transform)
        uint boundaryClass = 0u;

        if (hasChain)
        {
            if (chainKind == ChainKindTrench)
            {
                boundaryClass = 1u;
            }
            else if (chainKind == ChainKindRidge)
            {
                boundaryClass = 2u;
            }
            else if (chainKind == ChainKindTransform)
            {
                boundaryClass = 3u;
            }
        }

        const uint youngOffset = (cellAgeMy < DiagYoungKillMy) ? 0u : 4u;
        DiagKillStats.Add(diagBase + DiagKillBoundaryClassBase + youngOffset + boundaryClass, 1u);

        const uint topFlat = PlateCellReadAddress(uint(topPlate), uint(topOwners.GetBestCell()), Globals.StepFrame.PointCount);
        float3 unusedNormal;

        if (LoadCrustFlags(topFlat).IsContinental())
        {
            DiagKillStats.Add(diagBase + DiagKillUnderContinentBase + ageBin, 1u);
        }
        else if (cellAgeMy < DiagYoungKillMy)
        {
            // a young cell under ocean: bin the age of the ocean on top
            const float topAgeMy = max(Globals.StepFrame.Time - LoadCrustStateIn(topFlat).GetBirth(), 0.0f);
            const uint topBin = min(uint(topAgeMy / DiagKillAgeBinMy), DiagKillAgeBins - 1u);
            DiagKillStats.Add(diagBase + DiagYoungKillTopAgeBase + topBin, 1u);

            if (topAgeMy < DiagYoungKillMy)
            {
                DiagKillStats.Add(Globals.StepFrame.PlateCount * DiagCellLossWords + worldPoint, 1u);
            }
        }

        // the closing speed that the kill test saw, binned; the young-under-young kills apart from the rest
        {
            const float3 killWorldPos = HealpixPixToVec(worldPoint, Globals.StepFrame.HealpixOrder);
            float3 killNormal;
            uint speedBin = DiagClosingBins - 1u;

            if (EstimateBoundaryNormalTowardPlate(killWorldPos, worldPoint, plate, killNormal))
            {
                const float4 poleTop = LoadPoleRates(uint(topPlate));
                const float4 poleUnder = LoadPoleRates(plate);
                const float3 velocityTop = cross(poleTop.xyz * poleTop.w, killWorldPos) * Globals.PlanetConfig.PlanetRadiusKm;
                const float3 velocityUnder = cross(poleUnder.xyz * poleUnder.w, killWorldPos) * Globals.PlanetConfig.PlanetRadiusKm;
                const float closing = dot(velocityTop - velocityUnder, killNormal);
                speedBin = min(uint(max(closing, 0.0f) / DiagClosingBinKmMy), DiagClosingBins - 2u);
            }

            const float topAgeForClass = LoadCrustFlags(topFlat).IsContinental()
                ? DiagYoungKillMy
                : max(Globals.StepFrame.Time - LoadCrustStateIn(topFlat).GetBirth(), 0.0f);
            const bool youngUnderYoung = (cellAgeMy < DiagYoungKillMy) && (topAgeForClass < DiagYoungKillMy);
            const uint classBase = youngUnderYoung ? DiagClosingYoungBase : DiagClosingOtherBase;
            DiagKillStats.Add(diagBase + classBase + speedBin, 1u);
        }

        if (!EstimateBoundaryNormalTowardPlate(HealpixPixToVec(worldPoint, Globals.StepFrame.HealpixOrder), worldPoint, plate, unusedNormal))
        {
            DiagKillStats.Add(diagBase + DiagKillBuriedBase + ageBin, 1u);
        }
    }
}

// The slab that one trench kill sends down. Its mass is the cell area times the lithosphere thickness, which grows as
// sqrt(age) until the plate model stops thickening (PlateThickeningAgeMy). One unit is a full-length slab
// (SlabFullLengthKm) under one km of trench, the PlatePull unit. It pulls the plate toward the kill point: the axis
// cross(centre, point) that SumPullCS uses, here in the plate frame, so the memory moves with the plate.
void AddSlabFlux(uint plate, float3 localPos, float cellAgeMy)
{
    const float4 cap = LoadPlateCapCenter(plate);

    if (cap.w != PlateCapValid)
    {
        return;
    }

    const float3 axis = cross(cap.xyz, localPos);
    const float axisLength = length(axis);

    if (axisLength < 1.0e-6f)
    {
        return;
    }

    const float cellArea = 4.0f * 3.14159265f * Globals.PlanetConfig.PlanetRadiusKm * (Globals.PlanetConfig.PlanetRadiusKm / float(Globals.StepFrame.PointCount));
    const float thickness = sqrt(clamp(cellAgeMy / max(Globals.PlanetConfig.PlateThickeningAgeMy, 1.0f), 0.0f, 1.0f));
    const float weight = cellArea * thickness / max(Globals.PlanetConfig.SlabFullLengthKm, 1.0f);
    const int3 flux = int3(round(axis * (weight * SlabFluxScale / axisLength)));
    const uint base = plate * PlateStatStepStride;
    PlateStats.Add(base + PlateStatSlabFluxX, flux.x);
    PlateStats.Add(base + PlateStatSlabFluxY, flux.y);
    PlateStats.Add(base + PlateStatSlabFluxZ, flux.z);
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
        const float3 worldPoint = HealpixPixToVec(point, Globals.StepFrame.HealpixOrder);
        const uint topFlat = PlateCellReadAddress(uint(topPlate), uint(owners.GetBestCell()), Globals.StepFrame.PointCount);
        const uint underFlat = PlateCellReadAddress(uint(underPlate), uint(owners.GetSecondCell()), Globals.StepFrame.PointCount);
        const CrustFlagBits crustFlagsTop = LoadCrustFlags(topFlat);
        const CrustFlagBits crustFlagsUnder = LoadCrustFlags(underFlat);
        const float underAgeMy = max(Globals.StepFrame.Time - LoadCrustStateIn(underFlat).GetBirth(), 0.0f);
        const bool bothCont = crustFlagsTop.IsContinental() && crustFlagsUnder.IsContinental();
        const float minClosingSpeed = (bothCont && Globals.PlanetConfig.QpSolverEnabled != 0u)
            ? 0.0f
            : (crustFlagsUnder.IsContinental()
                ? Globals.PlanetConfig.ConvergentBoundarySpeedThreshold
                : ConvergenceThresholdForAge(underAgeMy, subductionInitAgeMy));
        const bool convergent = killUnderCell ||
            IsOverlapClosingFasterThan(worldPoint,
                                       point,
                                       uint(topPlate),
                                       uint(underPlate),
                                       minClosingSpeed);

        if (convergent)
        {
            const bool collision = crustFlagsTop.IsContinental() && crustFlagsUnder.IsContinental();
            const uint chainWord = uint(EdgeChainSlotIn.Load(point));
            const uint chainKind = ChainWordKind(chainWord);
            const bool blockSubduction = (Globals.PlanetConfig.QpSolverEnabled == 0u) && !killUnderCell && !collision &&
                                         ChainWordSlot(chainWord) != 0u &&
                                         (chainKind == ChainKindRidge || chainKind == ChainKindTransform);

            if (!blockSubduction)
            {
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
    }

    if (!wroteFront && topPlate >= 0)
    {
        // Continuous convergent-boundary detection via edge-sharing HEALPix neighbors so sub-cell
        // timesteps (v * dt < cellSpacing) maintain unbroken subduction trenches and colliding faults.
        uint baseFace;
        uint faceX;
        uint faceY;
        HealpixDecode(point, Globals.StepFrame.HealpixOrder, baseFace, faceX, faceY);

        int bestNeighborPlate = -1;
        uint bestNeighborFlat = 0u;
        CrustFlagBits bestNeighborFlags = { 0u };
        uint bestFrontType = FrontTypeNone;
        float bestClosingSpeed = -1.0e9f;

        const uint topFlat = PlateCellReadAddress(uint(topPlate), uint(owners.GetBestCell()), Globals.StepFrame.PointCount);
        const float3 worldPoint = HealpixPixToVec(point, Globals.StepFrame.HealpixOrder);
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
                                                      Globals.StepFrame.HealpixOrder);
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
                topVelocity = cross(poleRatesTop.xyz * poleRatesTop.w, worldPoint) * Globals.PlanetConfig.PlanetRadiusKm;
                loadedTopState = true;
            }

            const float4 poleRatesNeighbor = LoadPoleRates(uint(neighborPlate));
            const float3 neighborVelocity = cross(poleRatesNeighbor.xyz * poleRatesNeighbor.w, worldPoint) * Globals.PlanetConfig.PlanetRadiusKm;
            const float3 neighborPos = HealpixPixToVec(uint(neighborPoint), Globals.StepFrame.HealpixOrder);
            float3 towardNeighbor;

            if (killUnderCell || !EstimateBoundaryNormalTowardPlate(worldPoint, point, uint(neighborPlate), towardNeighbor))
            {
                towardNeighbor = normalize(neighborPos - worldPoint);
            }

            const float closingSpeed = dot(topVelocity - neighborVelocity, towardNeighbor);
            const uint neighborFlat = PlateCellReadAddress(uint(neighborPlate), uint(neighborOwners.GetBestCell()), Globals.StepFrame.PointCount);
            const CrustFlagBits neighborFlags = LoadCrustFlags(neighborFlat);
            const float neighborBirth = LoadCrustStateIn(neighborFlat).GetBirth();
            const float neighborAgeMy = max(Globals.StepFrame.Time - neighborBirth, 0.0f);
            const bool borderBothCont = topFlags.IsContinental() && neighborFlags.IsContinental();
            const float minClosingSpeed = (borderBothCont && Globals.PlanetConfig.QpSolverEnabled != 0u)
                ? 0.0f
                : ((killUnderCell || neighborFlags.IsContinental())
                    ? Globals.PlanetConfig.ConvergentBoundarySpeedThreshold
                    : ConvergenceThresholdForAge(neighborAgeMy, subductionInitAgeMy));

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
            const uint chainWord = uint(EdgeChainSlotIn.Load(point));
            const uint chainKind = ChainWordKind(chainWord);
            const bool blockSubduction = (Globals.PlanetConfig.QpSolverEnabled == 0u) && !killUnderCell &&
                                         bestFrontType != FrontTypeCollision &&
                                         ChainWordSlot(chainWord) != 0u &&
                                         (chainKind == ChainKindRidge || chainKind == ChainKindTransform);

            if (!blockSubduction)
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
    const float age = max(Globals.StepFrame.Time - crustState.GetBirth(), 0.0f);
    const float elevationKm = TectonicCellElevationKm(crustFlagsUnder, crustState, Globals.StepFrame.Time);
    const float height = (elevationKm - Globals.PlanetConfig.TrenchElevation) / (Globals.PlanetConfig.PeakElevation - Globals.PlanetConfig.TrenchElevation);
    const float transferBase = clamp(height, 0.0f, 1.0f);
    const float transfer = transferBase * transferBase;
    const float4 poleRatesTop = LoadPoleRates(uint(topPlate));
    const float4 poleRatesUnder = LoadPoleRates(uint(underPlate));
    const float3 spin = (poleRatesTop.xyz * poleRatesTop.w) - (poleRatesUnder.xyz * poleRatesUnder.w);
    const float speed = length(cross(spin, worldPoint)) * Globals.PlanetConfig.PlanetRadiusKm;
    const float strength = clamp(speed / Globals.PlanetConfig.MaximumPlateSpeed, 0.0f, Globals.PlanetConfig.MantleVigor) * transfer;
    return { float4(strength, speed, age, asfloat(subduction)) };
}
