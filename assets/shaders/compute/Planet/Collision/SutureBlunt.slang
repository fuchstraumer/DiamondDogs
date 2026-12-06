implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;
__include Core.LiveCells;
__include Boundaries.Subduction;
__include Collision.Detect;

// Track M1a yielding continental sutures and volume-conserving nose blunting.
//
// When the global QP solver caps a continental suture at F_max(T, stabilityAge), the residual closing speed v_s
// rotates the weaker continent's leading cells underneath the stronger continent (OwnersCS puts higher-strength
// continental crust on top). BluntSuturesCS removes only those buried leading cells (which are already covered
// by the stronger plate, so no holes open) and banks their exact crustal thickness in integer meters into the
// order-3 HEALPix SutureVolumeBank. After FrontUpliftFromJfaCS computes exact curved JFA distances to the suture,
// SumSutureBeltWeightCS and ApplySutureThickeningCS deposit 100% of the banked volume across the curved belt behind
// the suture, weighted by headroom below PlateauTargetKm so thick plateaus (~68-70 km) grow wider instead of taller.

internal float ComputeSutureBeltWeight(float distanceKm, float thicknessKm, float stabilityAgeMy)
{
    const float reachKm = max(Globals.PlanetConfig.CollisionReachKm, 1.0f);

    if (distanceKm >= reachKm)
    {
        return 0.0f;
    }

    const float u = clamp(distanceKm / reachKm, 0.0f, 1.0f);
    const float beltProfile = (1.0f - u * u) * (1.0f - u * u);
    const float cratonT = Globals.PlanetConfig.CratonThicknessKm;
    const float plateauT = max(Globals.PlanetConfig.PlateauTargetKm, cratonT + 5.0f);
    const float headroom = saturate((plateauT - thicknessKm) / (plateauT - cratonT));
    const float strength = max(ContinentalStrength(stabilityAgeMy, thicknessKm), 0.25f);
    return beltProfile * (0.05f + 0.95f * headroom) / strength;
}

internal uint SutureBankCellForPixel(uint worldPixel)
{
    const uint order = Globals.StepFrame.HealpixOrder;
    const uint shift = (order > SutureBankOrder) ? (2u * (order - SutureBankOrder)) : 0u;
    return (worldPixel >> shift) & (SutureBankCells - 1u);
}

internal void BluntIfBuriedContinent(uint plate, uint cell)
{
    const uint pointCount = Globals.StepFrame.PointCount;
    const uint flat = PlateCellReadAddress(plate, cell, pointCount);
    const CrustFlagBits flags = LoadCrustFlags(flat);

    if (!flags.IsAlive() || !flags.IsContinental())
    {
        return;
    }

    const uint order = Globals.StepFrame.HealpixOrder;
    const float3 localPos = HealpixPixToVec(cell, order);
    const float3 worldPos = PlateToWorld(localPos, LoadRotation(plate));
    const uint worldPoint = HealpixVecToPix(worldPos, order);
    const OwnersData topOwners = LoadOwnersIn(worldPoint);
    const int topPlate = topOwners.GetBestPlate();

    if (topPlate < 0 || topPlate == int(plate))
    {
        return;
    }

    const uint topCell = uint(topOwners.GetBestCell());
    const uint topFlat = PlateCellReadAddress(uint(topPlate), topCell, pointCount);

    if (!LoadCrustFlags(topFlat).IsContinental())
    {
        return;
    }

    if (LoadFrontStateIn(worldPoint).GetSubduction() != FrontTypeCollision)
    {
        return;
    }

    if (IsTopCellAtNeighbor(worldPoint, int(plate), int(cell)))
    {
        return;
    }

    if (Globals.PlanetConfig.QpSolverEnabled != 0u &&
        !IsSutureYielding(min(plate, uint(topPlate)), max(plate, uint(topPlate)), worldPoint))
    {
        return;
    }

    // Consume this buried leading continental cell and bank 100% of its crustal thickness into the suture bank.
    const float thicknessKm = LoadCrustStateIn(flat).GetThickness();
    const uint meters = uint(round(max(thicknessKm, 0.0f) * 1000.0f));
    StoreCrustFlags(flat, PackCrustFlags(false, false));

    if (meters > 0u)
    {
        // Bank against topCell's own world pixel so topCell is guaranteed to land in the same JFA belt bucket.
        const float3 topWorld = PlateToWorld(HealpixPixToVec(topCell, order), LoadRotation(uint(topPlate)));
        const uint topWorldPix = HealpixVecToPix(topWorld, order);
        const uint bankCell = SutureBankCellForPixel(topWorldPix);
        SutureVolumeBank.Add(bankCell * 2u + 0u, meters);
    }
}

// Consumes buried leading continental cells along yielding sutures and banks their volume.
[shader("compute")]
[numthreads(256, 1, 1)]
void BluntSuturesCS(uint3 groupID : SV_GroupID, uint3 laneInGroup : SV_GroupThreadID)
{
    if (Globals.PlanetConfig.QpSolverEnabled == 0u)
    {
        return;
    }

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

        BluntIfBuriedContinent(liveGroup.Plate, cell);
    }
}

// Pass 1 of JFA-belt volume deposit: sums belt weights per order-3 suture bucket over live continental cells.
[shader("compute")]
[numthreads(64, 1, 1)]
void SumSutureBeltWeightCS(uint3 threadId : SV_DispatchThreadID)
{
    if (Globals.PlanetConfig.QpSolverEnabled == 0u)
    {
        return;
    }

    const uint liveLimit = LoadPlateLiveOffset(Globals.StepFrame.PlateCount);

    if (threadId.x >= liveLimit)
    {
        return;
    }

    const uint flattened = LoadLiveCell(threadId.x);
    const uint crustAddress = PlateCellReadAddressFromFlat(flattened, Globals.StepFrame.PointCount);
    const CrustFlagBits flags = LoadCrustFlagsIn(crustAddress);

    if (!flags.IsAlive() || !flags.IsContinental())
    {
        return;
    }

    const CellState cellState = LoadCellState(crustAddress);
    const int bestFront = cellState.GetFrontPoint();

    if (bestFront < 0)
    {
        return;
    }

    const float distanceKm = cellState.GetDistance();

    if (distanceKm >= Globals.PlanetConfig.CollisionReachKm)
    {
        return;
    }

    if (LoadFrontStateIn(uint(bestFront)).GetSubduction() != FrontTypeCollision)
    {
        return;
    }

    const uint bankCell = SutureBankCellForPixel(uint(bestFront));

    if (SutureVolumeBank.Load(bankCell * 2u + 0u) == 0u)
    {
        return;
    }

    const CrustStateData state = LoadCrustStateIn(crustAddress);
    const float stabilityAgeMy = max(Globals.StepFrame.Time - state.GetOrogenyTime(), 0.0f);
    const float weight = ComputeSutureBeltWeight(distanceKm, state.GetThickness(), stabilityAgeMy);
    const uint intWeight = uint(round(max(weight, 0.0f) * 4096.0f));

    if (intWeight > 0u)
    {
        SutureVolumeBank.Add(bankCell * 2u + 1u, intWeight);
    }
}

// Pass 2 of JFA-belt volume deposit: distributes 100% of each bucket's blunted continental volume into T.
[shader("compute")]
[numthreads(64, 1, 1)]
void ApplySutureThickeningCS(uint3 threadId : SV_DispatchThreadID)
{
    if (Globals.PlanetConfig.QpSolverEnabled == 0u)
    {
        return;
    }

    const uint liveLimit = LoadPlateLiveOffset(Globals.StepFrame.PlateCount);

    if (threadId.x >= liveLimit)
    {
        return;
    }

    const uint flattened = LoadLiveCell(threadId.x);
    const uint crustAddress = PlateCellReadAddressFromFlat(flattened, Globals.StepFrame.PointCount);
    const CrustFlagBits flags = LoadCrustFlagsIn(crustAddress);

    if (!flags.IsAlive() || !flags.IsContinental())
    {
        return;
    }

    const CellState cellState = LoadCellState(crustAddress);
    const int bestFront = cellState.GetFrontPoint();

    if (bestFront < 0)
    {
        return;
    }

    const float distanceKm = cellState.GetDistance();

    if (distanceKm >= Globals.PlanetConfig.CollisionReachKm)
    {
        return;
    }

    if (LoadFrontStateIn(uint(bestFront)).GetSubduction() != FrontTypeCollision)
    {
        return;
    }

    const uint bankCell = SutureBankCellForPixel(uint(bestFront));
    const uint bankedMeters = SutureVolumeBankIn.Load(bankCell * 2u + 0u);
    const uint weightSum = SutureVolumeBankIn.Load(bankCell * 2u + 1u);

    if (bankedMeters == 0u || weightSum == 0u)
    {
        return;
    }

    CrustStateData state = LoadCrustState(crustAddress);
    const float thicknessKm = state.GetThickness();
    const float stabilityAgeMy = max(Globals.StepFrame.Time - state.GetOrogenyTime(), 0.0f);
    const float weight = ComputeSutureBeltWeight(distanceKm, thicknessKm, stabilityAgeMy);
    const uint intWeight = uint(round(max(weight, 0.0f) * 4096.0f));

    if (intWeight == 0u)
    {
        return;
    }

    const float deltaKm = (float(bankedMeters) * 0.001f) * (float(intWeight) / float(weightSum));
    const float newThicknessKm = clamp(thicknessKm + deltaKm,
                                       Globals.PlanetConfig.MinCrustThicknessKm,
                                       Globals.PlanetConfig.MaxCrustThicknessKm);
    state.SetThickness(newThicknessKm);

    if (deltaKm > 0.01f)
    {
        state.SetOrogenyType(OrogenyHimalayan);
        state.SetOrogenyTime(Globals.StepFrame.Time);
    }

    StoreCrustState(crustAddress, state);
}
