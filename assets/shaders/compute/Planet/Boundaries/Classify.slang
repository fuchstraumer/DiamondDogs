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

internal static const float PlanetRadiusKm = 6370.0f;
internal static const float MaximumPlateSpeed = 100.0f;
internal static const float MantleVigor = 1.0f;
internal static const float TrenchElevation = -10.0f;
internal static const float PeakElevation = 10.0f;
internal static const float ConvergentBoundarySpeedThreshold = 5.0f;
internal static const float DivergentBoundarySpeedThreshold = 5.0f;
// ClassifyGap's marker for "no copy source found". It is never written to GapSource
internal static const int k_NoCopySource = -1;
// Bit set in GapSource when a cell fills an interior lattice hole (6+ live neighbors), which does not set
// CrustFlagCopied; non-spreading boundary copies leave this bit clear so they cannot chain across steps.
internal static const int GapHoleCopyBit = 0x40000000;
// Encoded spreading-gap new crust in GapSource: bit 31 set, bit 30 clear.
// The low 5 bits store chosenPlate (0..31). The new crust is born at Time.
internal static const uint GapEncodedTagMask = 0xC0000000u;
internal static const uint GapEncodedNewCrustTag = 0x80000000u;
// Encoded keep-existing in GapSource: bits 31 and 30 set, and chosenPlate in the low 5 bits. The target cell is
// already alive, so the fill only points Owners at it.
internal static const uint GapEncodedKeepTag = 0xC0000000u;
// a gap cell with this many live neighbours of its own plate (of 8) is a hole in the lattice, not a plate edge
internal static const uint HoleLiveNeighbors = 6u;
internal static const uint k_MaxBoundaryOtherPlates = 3u;

// Boundary motion classes. A boundary is a transform when the relative velocity is within k_TransformDeadBandSin
// (sin 20 deg) of the boundary tangent: there, gaps continue the existing crust instead of making 0 My crust.
internal static const uint k_BoundaryClosing = 1u;
internal static const uint k_BoundarySpreading = 2u;
internal static const uint k_BoundaryTransform = 3u;
internal static const uint k_BoundaryNone = 0u;
internal static const uint k_BoundaryClassMask = 3u;
internal static const uint k_BoundaryOtherPlateShift = 8u;
// sin 20 deg; with hysteresis, a transform stays one up to 25 deg, and a spreading boundary becomes a transform only
// below 15 deg
internal static const float k_TransformDeadBandSin = 0.34202f;
internal static const float k_TransformKeepSin = 0.42262f;
internal static const float k_SpreadingKeepSin = 0.25882f;
// the boundary normal comes from the centroids of the two plates over this square radius of world points (5 x 5)
internal static const int k_BoundaryNormalRadius = 2;

internal static const uint FrontTypeNone = 0u;
internal static const uint FrontTypeSubductionOverlap = 1u;
internal static const uint FrontTypeSubductionBorder = 2u;
internal static const uint FrontTypeCollision = 3u;

internal static const uint k_CardinalNeighborIndices[4] = { 0u, 2u, 4u, 6u };


// Plate id for boundary classification: falls back to PreviousPlate on unowned spreading gaps so wide
// gaps (>= 2 cells at order 9) still expose a 1-ring seam and 5x5 normal between the diverging plates.
int LoadBoundaryPlate(uint worldPoint)
{
    const int ownedPlate = LoadOwnersIn(worldPoint).GetBestPlate();
    return (ownedPlate >= 0) ? ownedPlate : PreviousPlateIn.Load(worldPoint);
}

uint ClassifyBoundaryMotion(uint worldPoint, uint plate, uint otherPlate, float deadBandSin)
{
    const uint order = StepParams.HealpixOrder;
    const float3 position = HealpixPixToVec(worldPoint, order);
    uint baseFace;
    int faceX;
    int faceY;
    HealpixDecode(worldPoint, order, baseFace, faceX, faceY);

    float3 sumPlate = float3(0.0f, 0.0f, 0.0f);
    float3 sumOther = float3(0.0f, 0.0f, 0.0f);
    uint countPlate = 0u;
    uint countOther = 0u;

    for (int deltaY = -k_BoundaryNormalRadius; deltaY <= k_BoundaryNormalRadius; ++deltaY)
    {
        for (int deltaX = -k_BoundaryNormalRadius; deltaX <= k_BoundaryNormalRadius; ++deltaX)
        {
            const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, deltaX, deltaY, order);
            if (neighbor < 0)
            {
                continue;
            }

            const int neighborPlate = LoadBoundaryPlate(uint(neighbor));

            if (neighborPlate == int(plate))
            {
                sumPlate += HealpixPixToVec(uint(neighbor), order);
                countPlate += 1u;
            }
            else if (neighborPlate == int(otherPlate))
            {
                sumOther += HealpixPixToVec(uint(neighbor), order);
                countOther += 1u;
            }
        }
    }

    // with no world point of otherPlate nearby there is no boundary to read: spread, as the old rule did
    if (countOther == 0u)
    {
        return k_BoundarySpreading;
    }

    const float3 centroidPlate = (countPlate > 0u) ? (sumPlate / float(countPlate)) : position;
    const float3 centroidOther = sumOther / float(countOther);
    const float3 across = centroidOther - centroidPlate;
    const float3 tangent = across - dot(across, position) * position;
    const float tangentLength = length(tangent);

    if (tangentLength < 1.0e-6f)
    {
        return k_BoundarySpreading;
    }

    const float3 boundaryNormal = tangent / tangentLength;
    const float4 polePlate = LoadPoleRates(plate);
    const float4 poleOther = LoadPoleRates(otherPlate);
    const float3 velocityPlate = cross(polePlate.xyz * polePlate.w, position) * PlanetRadiusKm;
    const float3 velocityOther = cross(poleOther.xyz * poleOther.w, position) * PlanetRadiusKm;
    const float3 relativeVelocity = velocityOther - velocityPlate;
    const float openingSpeed = dot(relativeVelocity, boundaryNormal);
    const float deadBandSpeed = deadBandSin * length(relativeVelocity);

    if (openingSpeed > DivergentBoundarySpeedThreshold && openingSpeed > deadBandSpeed)
    {
        return k_BoundarySpreading;
    }

    if (abs(openingSpeed) <= deadBandSpeed)
    {
        return k_BoundaryTransform;
    }

    return k_BoundaryClosing;
}

uint LoadBoundaryMotion(uint worldPoint)
{
    return uint(BoundaryClassIn.Load(worldPoint)) & k_BoundaryClassMask;
}

// The other plate that most of the 8 neighbours of point belong to (the lowest id on a tie), or -1
int FindMajorityOtherPlate(uint point, int plate)
{
    uint baseFace;
    int faceX;
    int faceY;
    HealpixDecode(point, StepParams.HealpixOrder, baseFace, faceX, faceY);

    int plates[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };

    for (uint direction = 0u; direction < 8u; ++direction)
    {
        const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, k_NeighborDeltaX[direction],
                                             k_NeighborDeltaY[direction], StepParams.HealpixOrder);
        if (neighbor < 0)
        {
            continue;
        }

        plates[direction] = LoadBoundaryPlate(uint(neighbor));
    }

    int bestPlate = -1;
    uint bestCount = 0u;

    for (uint i = 0u; i < 8u; ++i)
    {
        if (plates[i] < 0 || plates[i] == plate)
        {
            continue;
        }

        uint count = 0u;

        for (uint j = 0u; j < 8u; ++j)
        {
            count += (plates[j] == plates[i]) ? 1u : 0u;
        }

        if (count > bestCount || (count == bestCount && plates[i] < bestPlate))
        {
            bestCount = count;
            bestPlate = plates[i];
        }
    }

    return bestPlate;
}

// Step 1 of the boundary class: each owned world point with another plate in its 8 neighbours gets the motion
// class against the majority other plate. The dead band has hysteresis against the class of the step before, so a
// boundary near 20 deg does not flip each step.
[shader("compute")]
[numthreads(64, 1, 1)]
void ClassifyBoundariesCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;
    if (point >= StepParams.PointCount)
    {
        return;
    }

    const int plate = LoadBoundaryPlate(point);
    const int otherPlate = (plate >= 0) ? FindMajorityOtherPlate(point, plate) : -1;

    if (otherPlate < 0)
    {
        BoundaryClassRaw.Store(point, int(k_BoundaryNone));
        return;
    }

    const uint previous = uint(BoundaryClassIn.Load(point));
    const bool samePair = ((previous >> k_BoundaryOtherPlateShift) & 31u) == uint(otherPlate);
    const uint previousMotion = samePair ? (previous & k_BoundaryClassMask) : k_BoundaryNone;
    float deadBandSin = k_TransformDeadBandSin;

    if (previousMotion == k_BoundaryTransform)
    {
        deadBandSin = k_TransformKeepSin;
    }
    else if (previousMotion == k_BoundarySpreading)
    {
        deadBandSin = k_SpreadingKeepSin;
    }

    const uint motion = ClassifyBoundaryMotion(point, uint(plate), uint(otherPlate), deadBandSin);
    BoundaryClassRaw.Store(point, int(motion | (uint(otherPlate) << k_BoundaryOtherPlateShift)));
}

// Step 2 of the boundary class: the majority class over the 5 x 5 square, along the boundary. A boundary point
// counts only the points of the same plate pair; a gap point (no plate) counts every classified point. A tie keeps
// the point's own class (for a gap point, the order spreading, transform, closing).
[shader("compute")]
[numthreads(64, 1, 1)]
void SmoothBoundaryClassCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;
    if (point >= StepParams.PointCount)
    {
        return;
    }

    const uint order = StepParams.HealpixOrder;
    const int plate = LoadOwnersIn(point).GetBestPlate();
    const uint own = uint(BoundaryClassRawIn.Load(point));
    const uint ownMotion = own & k_BoundaryClassMask;
    const int ownOther = int((own >> k_BoundaryOtherPlateShift) & 31u);

    // an owned point that is not on a boundary stays none
    if (plate >= 0 && ownMotion == k_BoundaryNone)
    {
        BoundaryClass.Store(point, int(k_BoundaryNone));
        return;
    }

    uint baseFace;
    int faceX;
    int faceY;
    HealpixDecode(point, order, baseFace, faceX, faceY);

    uint votes[4] = { 0u, 0u, 0u, 0u };
    int gapOther = -1;

    for (int deltaY = -k_BoundaryNormalRadius; deltaY <= k_BoundaryNormalRadius; ++deltaY)
    {
        for (int deltaX = -k_BoundaryNormalRadius; deltaX <= k_BoundaryNormalRadius; ++deltaX)
        {
            const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, deltaX, deltaY, order);
            if (neighbor < 0)
            {
                continue;
            }

            const uint value = uint(BoundaryClassRawIn.Load(uint(neighbor)));
            const uint motion = value & k_BoundaryClassMask;
            if (motion == k_BoundaryNone)
            {
                continue;
            }

            const int neighborPlate = LoadBoundaryPlate(uint(neighbor));
            const int neighborOther = int((value >> k_BoundaryOtherPlateShift) & 31u);

            if (plate >= 0)
            {
                const bool samePair = (neighborPlate == plate && neighborOther == ownOther) ||
                                      (neighborPlate == ownOther && neighborOther == plate);
                if (!samePair)
                {
                    continue;
                }
            }
            else if (gapOther < 0)
            {
                gapOther = neighborOther;
            }

            votes[motion] += 1u;
        }
    }

    uint best = ownMotion;
    uint bestVotes = (ownMotion != k_BoundaryNone) ? votes[ownMotion] : 0u;
    const uint order3[3] = { k_BoundarySpreading, k_BoundaryTransform, k_BoundaryClosing };

    for (uint i = 0u; i < 3u; ++i)
    {
        const uint motion = order3[i];

        if (votes[motion] > bestVotes)
        {
            bestVotes = votes[motion];
            best = motion;
        }
    }

    const int other = (plate >= 0) ? ownOther : max(gapOther, 0);
    BoundaryClass.Store(point, int(best | (uint(other) << k_BoundaryOtherPlateShift)));
}


float4 LoadPoleRates(uint plate)
{
    return PoleRatesIn.Load(plate);
}

void WriteNewOceanCrust(uint flat)
{
    const uint newFlagBits = PackCrustFlags(true, false);
    StoreCrustFlags(flat, newFlagBits);
    StoreCrustState(flat, ShapingConstants.OceanicRefThicknessKm, Pass3Constants.Time, Pass3Constants.Time, 0);
}

