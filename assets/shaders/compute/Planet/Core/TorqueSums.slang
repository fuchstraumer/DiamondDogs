implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;

/*
    TorqueSums treats each plate as a rigid body and computes the torque balance needs to be to move the
    plates during the sim. This math is run as fixed point arithmetic, because atomic operations on 
    floats change with ordering. The position sums are 64-bit (PlatePositionHigh holds the high words).
*/

static const float PositionSumScale = 16384.0f;
static const float PositionSumScaleInv = 1.0f / PositionSumScale;
static const float PullScale = 4096.0f;
static const float SlabFullAgeMy = 80.0f;
static const float TimeStepMy = 2.0f;
static const uint RowGroupSize = 64u;
static const uint PlateBrakeByteStride = 12u;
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
            AddPlatePull(targetPlate * 3u, waveSum);
        }

        if (plateMatch)
        {
            break;
        }
    }
}

internal void WaveAddPlateBrake(in uint targetPlate, in int3 intCoupledSpin, in int intWeight, in int3 intPxxPxyPxz, in int3 PyyPyzPzz)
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
            const uint base = targetPlate * PlateBrakeByteStride;
            PlateBrake.Add(base + PlateBrakeSpinXOffset, waveSpin.x);
            PlateBrake.Add(base + PlateBrakeSpinYOffset, waveSpin.y);
            PlateBrake.Add(base + PlateBrakeSpinZOffset, waveSpin.z);
            PlateBrake.Add(base + PlateBrakeWeightOffset, waveWeight);
            PlateBrake.Add(base + PlateBrakeP0XOffset, waveP0.x);
            PlateBrake.Add(base + PlateBrakeP0YOffset, waveP0.y);
            PlateBrake.Add(base + PlateBrakeP0ZOffset, waveP0.z);
            PlateBrake.Add(base + PlateBrakeP1XOffset, waveP1.x);
            PlateBrake.Add(base + PlateBrakeP1YOffset, waveP1.y);
            PlateBrake.Add(base + PlateBrakeP1ZOffset, waveP1.z);
        }

        if (plateMatch)
        {
            break;
        }
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void SumPullCS(uint3 threadID : SV_DispatchThreadID)
{
    // this only has to run once per front points, so those are what make the "pull" forces
    // for each plates torque balance
    const uint pointID = threadID.x;
    if (pointID >= StepParams.PointCount)
    {
        return;
    }

    // FrontTypes is 4 bytes per point; the 16-byte FrontState loads only for the few subduction points
    const uint frontType = FrontTypesIn.Load(pointID);
    if (frontType > 0u && frontType < 3u)
    {
        // handle subduction points (frontType 1 or 2)
        const OwnersData owners = LoadOwnersIn(pointID);
        int underPlateInt = -1;

        if (frontType == 1u)
        {
            underPlateInt = owners.GetSecondPlate();
        }
        else if (ShapingConstants.SubductionBorderPullWeight > 0.0f)
        {
            const uint boundaryRaw = uint(BoundaryClassIn.Load(pointID));
            if ((boundaryRaw & 3u) != 0u)
            {
                const int otherPlate = int((boundaryRaw >> 8u) & 31u);
                if (otherPlate != owners.GetBestPlate())
                {
                    underPlateInt = otherPlate;
                }
            }
        }

        if (underPlateInt < 0 || (uint(underPlateInt) >= StepParams.PlateCount))
        {
            return;
        }

        const uint underPlate = uint(underPlateInt);
        const int4 plateCounters = LoadPlateCountersIn(underPlate);
        const uint cellCount = uint(plateCounters.w);
        if (cellCount == 0u)
        {
            return;
        }

        const FrontState front = LoadFrontStateIn(pointID);
        const float3 positionSum = LoadPlatePositionSumIn(underPlate) * PositionSumScaleInv;
        const float3 centroidLocal = positionSum / float(cellCount);
        const float3x4 plateFrame = LoadRotation(underPlate);
        const float3 centroidWorld = PlateToWorld(centroidLocal, plateFrame);

        const float cellArea = 4.0f * 3.14159265f * PlanetRadiusKm * (PlanetRadiusKm / float(StepParams.PointCount));
        float trenchAmount = 0.0f;

        if (frontType == 1u)
        {
            const float effectiveTravel = max(front.GetSpeed(), ShapingConstants.MaxPlateSpeedKmPerMy) * StepParams.TimeStepMy;
            trenchAmount = cellArea / max(effectiveTravel, 1.0f);
        }
        else
        {
            trenchAmount = sqrt(cellArea) * ShapingConstants.SubductionBorderPullWeight;
        }

        const float slabWeight = trenchAmount * sqrt(clamp(front.GetSlabAge() / SlabFullAgeMy, 0.0f, 1.0f));
        const float3 worldPoint = HealpixPixToVec(pointID, StepParams.HealpixOrder);
        const float3 axis = cross(centroidWorld, worldPoint);
        const float3 pullForce = (axis / max(length(axis), 1.0e-6f)) * slabWeight;
        const int3 intPull = int3(round(pullForce * PullScale));

        WaveAddPlatePull(underPlate, intPull);
    }
    else if (frontType == 3u)
    {
        if (ShapingConstants.CollisionBrakingStrength <= 0.0f)
        {
            return;
        }

        const OwnersData owners = LoadOwnersIn(pointID);
        const int plateA = owners.GetBestPlate();
        int plateB = owners.GetSecondPlate();
        const int cellB = owners.GetSecondCell();

        if (plateB < 0)
        {
            const uint boundaryRaw = uint(BoundaryClassIn.Load(pointID));
            if ((boundaryRaw & 3u) != 0u)
            {
                plateB = int((boundaryRaw >> 8u) & 31u);
            }
        }

        if (plateA < 0 || plateB < 0 || plateA == plateB ||
            (uint(plateA) >= StepParams.PlateCount) || (uint(plateB) >= StepParams.PlateCount))
        {
            return;
        }

        const uint addressA = PlateCellReadAddress(uint(plateA), uint(owners.GetBestCell()), StepParams.PointCount);
        float limitingThickness = LoadCrustStateIn(addressA).GetThickness();

        if (cellB >= 0)
        {
            const uint addressB = PlateCellReadAddress(uint(plateB), uint(cellB), StepParams.PointCount);
            limitingThickness = min(limitingThickness, LoadCrustStateIn(addressB).GetThickness());
        }

        const float thicknessDenominator =
            max(ShapingConstants.CratonThicknessKm - ShapingConstants.OceanicRefThicknessKm, 1.0f);
        const float thicknessWeight =
            clamp((limitingThickness - ShapingConstants.OceanicRefThicknessKm) / thicknessDenominator, 0.0f, 3.0f);

        if (thicknessWeight <= 0.0f)
        {
            return;
        }

        const float cellArea =
            4.0f * 3.14159265f * PlanetRadiusKm * (PlanetRadiusKm / float(StepParams.PointCount));
        const float contactLengthKm = sqrt(cellArea);
        const float brakeWeight =
            ShapingConstants.CollisionBrakingStrength * thicknessWeight * (contactLengthKm / PlanetRadiusKm);
        
        const float3 cellPos = HealpixPixToVec(pointID, StepParams.HealpixOrder);
        const float4 poleA = PoleRatesIn.Load(uint(plateA));
        const float4 poleB = PoleRatesIn.Load(uint(plateB));

        // tangential spin vectors in km/My (mantlevigor already included in polerates)
        const float3 spinA = poleA.xyz * (poleA.w * PlanetRadiusKm);
        const float3 spinB = poleB.xyz * (poleB.w * PlanetRadiusKm);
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