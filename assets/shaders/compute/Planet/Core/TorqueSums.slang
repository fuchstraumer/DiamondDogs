implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;
__include Boundaries.Classify;

/*
    TorqueSums treats each plate as a rigid body and computes the torque balance needs to be to move the
    plates during the sim. This math is run as fixed point arithmetic, because atomic operations on 
    floats change with ordering. The position sums are 64-bit (PlatePositionHigh holds the high words).
*/

static const float PositionSumScale = 16384.0f;
static const float PositionSumScaleInv = 1.0f / PositionSumScale;
static const float PullScale = 4096.0f;
static const uint RowGroupSize = 64u;
static const uint PlateBrakeIntStride = 12u;
static const float BrakeSpinScale = 4096.0f;
static const float BrakeWeightScale = 16384.0f;

// declaring these here in this scope to avoid cluttering Types.slang: TorqueSums.slang
// treats the PlateBrakes int4x3 data as scalars for using atomic adds. MovePlates.slang
// loads it using singular 16b loads and then stores 0s at the end to clear! (non-atomic)
static const uint PlateBrakeSpinXOffset = 0u;
static const uint PlateBrakeSpinYOffset = 1u;
static const uint PlateBrakeSpinZOffset = 2u;
static const uint PlateBrakeWeightOffset = 3u;
static const uint PlateBrakeP0XOffset = 4u;
static const uint PlateBrakeP0YOffset = 5u;
static const uint PlateBrakeP0ZOffset = 6u;
// 8! because PlateBrakes is in int4x3 layout, the offsets for the second row start at 8 instead of 7
static const uint PlateBrakeP1XOffset = 8u;
static const uint PlateBrakeP1YOffset = 9u;
static const uint PlateBrakeP1ZOffset = 10u;

internal void WaveAddPlatePull(in uint targetPlate, in int3 intPull)
{
    if (SUBGROUP_CAP >= 1u)
    {
        while (true)
        {
            const uint leaderPlate = WaveReadLaneFirst(targetPlate);
            const bool plateMatch = (leaderPlate == targetPlate);
            const int3 waveSum = WaveActiveSum(plateMatch ? intPull : 0.xxx);

            // waveprefixcountbits on plateMatch means only the first lane matching
            // the target plate will add
            // (isn't wave-divergent control flow fun?)
            if (plateMatch && (WavePrefixCountBits(plateMatch) == 0))
            {
                AddPlatePull(targetPlate, waveSum);
            }

            if (plateMatch)
            {
                break;
            }
        }

        return;
    }

    AddPlatePull(targetPlate, intPull);
}

internal void WaveAddPlateBrake(in uint targetPlate, in int3 intCoupledSpin, in int intWeight, in int3 intPxxPxyPxz, in int3 PyyPyzPzz)
{
    if (SUBGROUP_CAP >= 1u)
    {
        while (true)
        {
            const uint leaderPlate = WaveReadLaneFirst(targetPlate);
            const bool plateMatch = (leaderPlate == targetPlate);
            const int3 waveSpin = WaveActiveSum(plateMatch ? intCoupledSpin : 0.xxx);
            const int waveWeight = WaveActiveSum(plateMatch ? intWeight : 0);
            const int3 waveP0 = WaveActiveSum(plateMatch ? intPxxPxyPxz : 0.xxx);
            const int3 waveP1 = WaveActiveSum(plateMatch ? PyyPyzPzz : 0.xxx);

            if (plateMatch && (WavePrefixCountBits(plateMatch) == 0))
            {
                const uint base = targetPlate * PlateStatStepStride;
                PlateStats.Add(base + PlateStatBrakeSpinX, waveSpin.x);
                PlateStats.Add(base + PlateStatBrakeSpinY, waveSpin.y);
                PlateStats.Add(base + PlateStatBrakeSpinZ, waveSpin.z);
                PlateStats.Add(base + PlateStatBrakeWeight, waveWeight);
                PlateStats.Add(base + PlateStatBrakeP0X, waveP0.x);
                PlateStats.Add(base + PlateStatBrakeP0Y, waveP0.y);
                PlateStats.Add(base + PlateStatBrakeP0Z, waveP0.z);
                PlateStats.Add(base + PlateStatBrakeP1X, waveP1.x);
                PlateStats.Add(base + PlateStatBrakeP1Y, waveP1.y);
                PlateStats.Add(base + PlateStatBrakeP1Z, waveP1.z);
            }

            if (plateMatch)
            {
                break;
            }
        }

        return;
    }

    const uint base = targetPlate * PlateStatStepStride;
    PlateStats.Add(base + PlateStatBrakeSpinX, intCoupledSpin.x);
    PlateStats.Add(base + PlateStatBrakeSpinY, intCoupledSpin.y);
    PlateStats.Add(base + PlateStatBrakeSpinZ, intCoupledSpin.z);
    PlateStats.Add(base + PlateStatBrakeWeight, intWeight);
    PlateStats.Add(base + PlateStatBrakeP0X, intPxxPxyPxz.x);
    PlateStats.Add(base + PlateStatBrakeP0Y, intPxxPxyPxz.y);
    PlateStats.Add(base + PlateStatBrakeP0Z, intPxxPxyPxz.z);
    PlateStats.Add(base + PlateStatBrakeP1X, PyyPyzPzz.x);
    PlateStats.Add(base + PlateStatBrakeP1Y, PyyPyzPzz.y);
    PlateStats.Add(base + PlateStatBrakeP1Z, PyyPyzPzz.z);
}

// Trench anchor: a slab anchored in the mantle stops the overriding plate from moving across the trench faster than
// the trench itself moves (Scholz and Campos 1995). Without it the top plate feels nothing at a trench and plows over
// the ocean in front of it. The term couples the top plate to the mantle frame (spin 0), for the trench-normal
// velocity only, in the same 3x3 system as the collision brake. It is one-sided: a trench rolls back freely and the
// top plate may follow it, so the term acts only where the top plate advanced toward the under plate last step. Velocity along n at p is spin . (p x n), so the term
// is w a a^T with a = p x n, which is w (I - p p^T - n n^T): add w to the weight and w (p p^T + n n^T) to the sum.
internal int OtherPlateFromChainWord(uint chainWord, int ownPlate)
{
    const uint lowPlate = ChainWordLowPlate(chainWord);
    const uint highPlate = ChainWordHighPlate(chainWord);

    if (lowPlate == highPlate)
    {
        return -1;
    }

    if (ownPlate == int(lowPlate))
    {
        return int(highPlate);
    }

    if (ownPlate == int(highPlate))
    {
        return int(lowPlate);
    }

    return -1;
}

internal void AddTrenchAnchor(in uint pointID, in uint frontType)
{
    const OwnersData owners = LoadOwnersIn(pointID);
    const int topPlate = owners.GetBestPlate();
    const uint chainWord = uint(EdgeChainSlotIn.Load(pointID));
    int underPlate = -1;

    if (frontType == 1u)
    {
        underPlate = owners.GetSecondPlate();
    }
    else
    {
        underPlate = OtherPlateFromChainWord(chainWord, topPlate);
    }

    if (topPlate < 0 || underPlate < 0 || topPlate == underPlate ||
        (uint(topPlate) >= Globals.StepFrame.PlateCount) || (uint(underPlate) >= Globals.StepFrame.PlateCount))
    {
        return;
    }

    // the normal points from the top plate toward the exposed under plate; a point buried in the overlap has none
    const float3 cellPos = HealpixPixToVec(pointID, Globals.StepFrame.HealpixOrder);
    float3 normal;

    if (!EstimateBoundaryNormalTowardPlate(cellPos, pointID, uint(underPlate), normal))
    {
        return;
    }

    // one-sided: only where the top plate moved toward the under plate last step (PoleRatesIn has MantleVigor)
    const float4 poleTop = LoadPoleRates(uint(topPlate));
    const float3 velocityTop = cross(poleTop.xyz * poleTop.w, cellPos);

    if (dot(velocityTop, normal) <= 0.0f)
    {
        return;
    }

    // Track E4: weight trench anchor by the chain's capped SlabLengthKm when on a confirmed trench chain.
    const FrontState front = LoadFrontStateIn(pointID);
    const float ageSlabFactor = sqrt(clamp(front.GetSlabAge() / Globals.PlanetConfig.SlabFullAgeMy, 0.0f, 1.0f));
    const bool onTrenchChain = ChainWordSlot(chainWord) != 0u && ChainWordKind(chainWord) == ChainKindTrench;
    const float slabFactor = onTrenchChain ? ChainWordSlabFactor(chainWord) : ageSlabFactor;
    const float cellArea = 4.0f * 3.14159265f * Globals.PlanetConfig.PlanetRadiusKm * (Globals.PlanetConfig.PlanetRadiusKm / float(Globals.StepFrame.PointCount));
    const float contactLengthKm = sqrt(cellArea);
    const float anchorWeight =
        Globals.PlanetConfig.TrenchAnchorStrength * slabFactor * (contactLengthKm / Globals.PlanetConfig.PlanetRadiusKm);

    if (anchorWeight <= 0.0f)
    {
        return;
    }

    const float anchorWeightScaled = anchorWeight * BrakeWeightScale;
    const int intWeight = int(round(anchorWeightScaled));

    const float3 sumP0 = float3(cellPos.x * cellPos.x + normal.x * normal.x,
                                cellPos.x * cellPos.y + normal.x * normal.y,
                                cellPos.x * cellPos.z + normal.x * normal.z);
    const float3 sumP1 = float3(cellPos.y * cellPos.y + normal.y * normal.y,
                                cellPos.y * cellPos.z + normal.y * normal.z,
                                cellPos.z * cellPos.z + normal.z * normal.z);
    const int3 intP0 = int3(round(sumP0 * anchorWeightScaled));
    const int3 intP1 = int3(round(sumP1 * anchorWeightScaled));

    WaveAddPlateBrake(uint(topPlate), 0.xxx, intWeight, intP0, intP1);
}

// Ridge push: oceanic lithosphere thickens and subsides as it ages, so it slides away from the ridge under its own
// weight (Turcotte & Schubert, Geodynamics, section 6-20). The force per km of ridge grows linearly with the age at
// the far end, up to the age where the plate model stops thickening (PlateThickeningAgeMy). As a body force that is
// uniform per area along the age gradient: f = RidgePushRatio * |grad age| / saturation age. The unit is the slab pull
// unit (a full slab pulls 1 per km of trench), so RidgePushRatio is ridge push at saturation over full slab pull.
// Each visible ocean cell adds the rotation axis p x f, which moves p along f.
internal void AddRidgePush(in uint pointID)
{
    const OwnersData owners = LoadOwnersIn(pointID);
    const int plate = owners.GetBestPlate();

    if (plate < 0 || uint(plate) >= Globals.StepFrame.PlateCount)
    {
        return;
    }

    const uint flat = PlateCellReadAddress(uint(plate), uint(owners.GetBestCell()), Globals.StepFrame.PointCount);

    if (LoadCrustFlagsIn(flat).IsContinental())
    {
        return;
    }

    const float birth = LoadCrustStateIn(flat).GetBirth();
    const float saturationAgeMy = max(Globals.PlanetConfig.PlateThickeningAgeMy, 1.0f);

    if (Globals.StepFrame.Time - birth >= saturationAgeMy)
    {
        return;
    }

    uint baseFace;
    int faceX;
    int faceY;
    HealpixDecode(pointID, Globals.StepFrame.HealpixOrder, baseFace, faceX, faceY);
    const float3 worldPoint = HealpixPixToVec(pointID, Globals.StepFrame.HealpixOrder);

    // least squares age gradient on the tangent plane, from the neighbours on the same plate (other plates and
    // continents are left out, so the gradient does not jump across a boundary)
    float3 gradientSum = 0.0f.xxx;
    float offsetSquaredSum = 0.0f;
    uint used = 0u;

    for (uint direction = 0u; direction < 8u; ++direction)
    {
        const int neighbor = HealpixNeighbor(baseFace, faceX, faceY, k_NeighborDeltaX[direction],
                                             k_NeighborDeltaY[direction], Globals.StepFrame.HealpixOrder);

        if (neighbor < 0)
        {
            continue;
        }

        const OwnersData neighborOwners = LoadOwnersIn(uint(neighbor));

        if (neighborOwners.GetBestPlate() != plate)
        {
            continue;
        }

        const uint neighborFlat = PlateCellReadAddress(uint(plate), uint(neighborOwners.GetBestCell()), Globals.StepFrame.PointCount);

        if (LoadCrustFlagsIn(neighborFlat).IsContinental())
        {
            continue;
        }

        const float3 rawOffset = HealpixPixToVec(uint(neighbor), Globals.StepFrame.HealpixOrder) - worldPoint;
        const float3 offsetKm = (rawOffset - worldPoint * dot(rawOffset, worldPoint)) * Globals.PlanetConfig.PlanetRadiusKm;
        // age grows where birth falls
        const float ageStep = birth - LoadCrustStateIn(neighborFlat).GetBirth();
        gradientSum += offsetKm * ageStep;
        offsetSquaredSum += dot(offsetKm, offsetKm);
        used += 1u;
    }

    if (used < 4u || offsetSquaredSum <= 0.0f)
    {
        return;
    }

    // on a plane, sum(d d^T) is close to (sum |d|^2 / 2) I for a symmetric stencil
    const float3 ageGradient = gradientSum * (2.0f / offsetSquaredSum);
    const float gradientLength = length(ageGradient);

    if (gradientLength <= 1.0e-6f)
    {
        return;
    }

    const float cellArea = 4.0f * 3.14159265f * Globals.PlanetConfig.PlanetRadiusKm * (Globals.PlanetConfig.PlanetRadiusKm / float(Globals.StepFrame.PointCount));
    const float pushWeight = Globals.PlanetConfig.RidgePushRatio * gradientLength / saturationAgeMy * cellArea;
    const float3 axis = cross(worldPoint, ageGradient / gradientLength);
    const int3 intPush = int3(round(axis * (pushWeight * PullScale)));

    WaveAddPlatePull(uint(plate), intPush);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void SumPullCS(uint3 threadID : SV_DispatchThreadID)
{
    // this only has to run once per front points, so those are what make the "pull" forces
    // for each plates torque balance
    const uint pointID = threadID.x;
    if (pointID >= Globals.StepFrame.PointCount)
    {
        return;
    }

    if (Globals.PlanetConfig.RidgePushRatio > 0.0f)
    {
        AddRidgePush(pointID);
    }

    // FrontData.w holds frontType (reads FrontDataIn directly so SumPullCS avoids binding FrontTypesIn too).
    const uint frontType = asuint(FrontDataIn.Load(pointID).w);
    if (frontType > 0u && frontType < 3u)
    {
        if (Globals.PlanetConfig.QpSolverEnabled == 0u && Globals.PlanetConfig.TrenchAnchorStrength > 0.0f)
        {
            AddTrenchAnchor(pointID, frontType);
        }

        // with slab memory, the trench kills feed the slab pull (KillSubductedCS, MovePlatesCS)
        if (Globals.PlanetConfig.SlabSinkTimeMy > 0.0f)
        {
            return;
        }

        // handle subduction points (frontType 1 or 2)
        const OwnersData owners = LoadOwnersIn(pointID);
        const uint chainWord = uint(EdgeChainSlotIn.Load(pointID));

        // Track E4: confirmed trench chains apply persistent per-chain slab pull in MovePlatesCS; skip here to avoid double-counting.
        if (ChainWordSlot(chainWord) != 0u && ChainWordKind(chainWord) == ChainKindTrench &&
            ChainWordPolarity(chainWord) != ChainPolarityUnknown)
        {
            return;
        }

        int underPlateInt = -1;

        if (frontType == 1u)
        {
            underPlateInt = owners.GetSecondPlate();
        }
        else if (Globals.PlanetConfig.SubductionBorderPullWeight > 0.0f)
        {
            underPlateInt = OtherPlateFromChainWord(chainWord, owners.GetBestPlate());
        }

        if (underPlateInt < 0 || (uint(underPlateInt) >= Globals.StepFrame.PlateCount))
        {
            return;
        }

        const uint underPlate = uint(underPlateInt);
        const uint statBase = underPlate * PlateStatStepStride;
        const int cellCountInt = PlateStats.Load(statBase + PlateStatCellCount);
        const uint cellCount = uint(max(cellCountInt, 0));
        if (cellCount == 0u)
        {
            return;
        }

        const FrontState front = LoadFrontStateIn(pointID);
        const float3 positionSum = float3(
            WideSumToFloat(PlateStats.Load(statBase + PlateStatPosLowX), PlateStats.Load(statBase + PlateStatPosHighX)),
            WideSumToFloat(PlateStats.Load(statBase + PlateStatPosLowY), PlateStats.Load(statBase + PlateStatPosHighY)),
            WideSumToFloat(PlateStats.Load(statBase + PlateStatPosLowZ), PlateStats.Load(statBase + PlateStatPosHighZ))
        ) * PositionSumScaleInv;
        const float3 centroidLocal = positionSum / float(cellCount);
        const float3x4 plateFrame = LoadRotation(underPlate);
        const float3 centroidWorld = PlateToWorld(centroidLocal, plateFrame);

        const float cellArea = 4.0f * 3.14159265f * Globals.PlanetConfig.PlanetRadiusKm * (Globals.PlanetConfig.PlanetRadiusKm / float(Globals.StepFrame.PointCount));
        float trenchAmount = 0.0f;

        if (frontType == 1u)
        {
            const float effectiveTravel = max(front.GetSpeed(), Globals.PlanetConfig.MinTrenchSpeedKmPerMy) * Globals.StepFrame.TimeStepMy;
            trenchAmount = cellArea / max(effectiveTravel, 1.0f);
        }
        else
        {
            trenchAmount = sqrt(cellArea) * Globals.PlanetConfig.SubductionBorderPullWeight;
        }

        const float slabWeight = trenchAmount * sqrt(clamp(front.GetSlabAge() / Globals.PlanetConfig.SlabFullAgeMy, 0.0f, 1.0f));
        const float3 worldPoint = HealpixPixToVec(pointID, Globals.StepFrame.HealpixOrder);
        const float3 axis = cross(centroidWorld, worldPoint);
        const float3 pullForce = (axis / max(length(axis), 1.0e-6f)) * slabWeight;
        const int3 intPull = int3(round(pullForce * PullScale));

        WaveAddPlatePull(underPlate, intPull);
    }
    else if (frontType == 3u)
    {
        if (Globals.PlanetConfig.QpSolverEnabled != 0u || Globals.PlanetConfig.CollisionBrakingStrength <= 0.0f)
        {
            return;
        }

        const OwnersData owners = LoadOwnersIn(pointID);
        const int plateA = owners.GetBestPlate();
        int plateB = owners.GetSecondPlate();
        const int cellB = owners.GetSecondCell();

        if (plateB < 0)
        {
            plateB = OtherPlateFromChainWord(uint(EdgeChainSlotIn.Load(pointID)), plateA);
        }

        if (plateA < 0 || plateB < 0 || plateA == plateB ||
            (uint(plateA) >= Globals.StepFrame.PlateCount) || (uint(plateB) >= Globals.StepFrame.PlateCount))
        {
            return;
        }

        const uint addressA = PlateCellReadAddress(uint(plateA), uint(owners.GetBestCell()), Globals.StepFrame.PointCount);
        float limitingThickness = LoadCrustStateIn(addressA).GetThickness();

        if (cellB >= 0)
        {
            const uint addressB = PlateCellReadAddress(uint(plateB), uint(cellB), Globals.StepFrame.PointCount);
            limitingThickness = min(limitingThickness, LoadCrustStateIn(addressB).GetThickness());
        }

        const float thicknessDenominator =
            max(Globals.PlanetConfig.CratonThicknessKm - Globals.PlanetConfig.OceanicRefThicknessKm, 1.0f);
        const float thicknessWeight =
            clamp((limitingThickness - Globals.PlanetConfig.OceanicRefThicknessKm) / thicknessDenominator, 0.0f, 3.0f);

        if (thicknessWeight <= 0.0f)
        {
            return;
        }

        const float cellArea =
            4.0f * 3.14159265f * Globals.PlanetConfig.PlanetRadiusKm * (Globals.PlanetConfig.PlanetRadiusKm / float(Globals.StepFrame.PointCount));
        const float contactLengthKm = sqrt(cellArea);
        const float brakeWeight =
            Globals.PlanetConfig.CollisionBrakingStrength * thicknessWeight * (contactLengthKm / Globals.PlanetConfig.PlanetRadiusKm);
        
        const float3 cellPos = HealpixPixToVec(pointID, Globals.StepFrame.HealpixOrder);
        const float4 poleA = LoadPoleRates(uint(plateA));
        const float4 poleB = LoadPoleRates(uint(plateB));

        // tangential spin vectors in km/My (mantlevigor already included in polerates)
        const float3 spinA = poleA.xyz * (poleA.w * Globals.PlanetConfig.PlanetRadiusKm);
        const float3 spinB = poleB.xyz * (poleB.w * Globals.PlanetConfig.PlanetRadiusKm);
        const float3 spinA_perp = spinA - (cellPos * dot(spinA, cellPos));
        const float3 spinB_perp = spinB - (cellPos * dot(spinB, cellPos));
        
        const float brakeWeightSpinscaled = brakeWeight * BrakeSpinScale;
        const int3 coupleForA = int3(round(spinB_perp * brakeWeightSpinscaled));
        const int3 coupleForB = int3(round(spinA_perp * brakeWeightSpinscaled));
        const float brakeWeightScaled = brakeWeight * BrakeWeightScale;
        const int intWeight = int(round(brakeWeightScaled));

        const float3 cellP0 = float3(cellPos.x * cellPos.x, cellPos.x * cellPos.y, cellPos.x * cellPos.z);
        const int3 intP0 = int3(round(cellP0 * brakeWeightScaled));
        const float3 cellP1 = float3(cellPos.y * cellPos.y, cellPos.y * cellPos.z, cellPos.z * cellPos.z);
        const int3 intP1 = int3(round(cellP1 * brakeWeightScaled));

        WaveAddPlateBrake(uint(plateA), coupleForA, intWeight, intP0, intP1);
        WaveAddPlateBrake(uint(plateB), coupleForB, intWeight, intP0, intP1);
    }
}