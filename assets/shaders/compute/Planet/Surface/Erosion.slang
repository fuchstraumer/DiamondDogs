implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;

// The landscape budget of one step: the first, cheap stand-in for erosion. It has two terms, both on land only (the
// part of the crust above sea level):
//
//   Diffusion: h' = h + kappa * sum over the 4 edge neighbours (h_n - h), where h = max(elevation, 0) and
//     kappa = D dt / dx^2. Mountains widen into foothills and lose height; land next to the sea wears down toward sea
//     level, and the sediment leaves the model (no shelf deposit yet). Neighbours on another plate give no flux.
//   Orogenic collapse: elevation above CollapseElevationKm relaxes toward it with time constant CollapseTimeMy. Thick
//     crust flows sideways under its own weight; this is why real plateaus stall near 5 km (Tibet, the Altiplano).
//
// Two dispatches, so that every cell reads the relief of the step before: ErodeReliefCS writes the new relief of each
// live cell to ErodedRelief (by live-list slot), and ApplyErosionCS copies it into CrustState. Volcanic cells
// (OrogenyVolcanic) keep the erosion of Plumes.slang and are not changed here, but they still act as neighbours.
//
// Sub-steps: kappa grows as 1 / dx^2, so a finer grid needs more explicit steps for the same D. The graph records
// `substepSlots` pairs of the two dispatches. Each step uses n = ceil(kappa / ErosionKappaLimit) of them (at most
// substepSlots), each with dt / n; the other pairs change nothing. When n = 1, the result is the same as one step.
// The stream power law, sediment and isostasy are the next step (see the README).

static const uint ShapingFlagErosionEnabled = 1u << 4u;
static const float ErosionKappaLimit = 0.24f;      // explicit 4-neighbour diffusion is stable below 0.25
static const float ErosionUnchanged = -3.402823466e+38f;

// the new relief of each live cell, by its slot in LiveCell, or ErosionUnchanged
[ls_resource_tags("Access:WriteOnly")]
Floats ErodedRelief;
[ls_resource_tags("SameAs:ErodedRelief")]
FloatsIn ErodedReliefIn;

internal float CellElevationKm(in CrustFlagBits flags, in CrustStateData state, in float timeMy)
{
    return TectonicCellElevationKm(flags, state, timeMy);
}

// the diffusion number of a whole step, before any sub-steps
internal float ErosionStepKappa(in uint point_count)
{
    // the cell spacing of the HEALPix grid
    const float spacingKm = PlanetRadiusKm * sqrt(4.0f * 3.14159265f / float(point_count));

    return ShapingConstants.ErosionDiffusivity * StepParams.TimeStepMy / (spacingKm * spacingKm);
}

internal uint ErosionSubstepCount(in float step_kappa, in uint substep_slots)
{
    const uint wanted = uint(ceil(step_kappa / ErosionKappaLimit));

    return clamp(wanted, 1u, max(substep_slots, 1u));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void ErodeReliefCS(uint3 threadId : SV_DispatchThreadID, uniform uint substep, uniform uint substepSlots)
{
    const uint slot = threadId.x;
    const uint maxPoints = LoadPlateLiveOffset(StepParams.PlateCount);

    if (slot >= maxPoints)
    {
        return;
    }

    if ((ShapingConstants.Flags & ShapingFlagErosionEnabled) == 0u)
    {
        return;
    }

    const uint pointCount = StepParams.PointCount;
    const float stepKappa = ErosionStepKappa(pointCount);
    const uint substepCount = ErosionSubstepCount(stepKappa, substepSlots);

    if (substep >= substepCount)
    {
        return;
    }

    ErodedRelief.Store(slot, ErosionUnchanged);

    const uint flattened = LiveCell.Load(slot);
    const uint plate = PlateOfFlatCell(flattened, pointCount);
    const uint cell = flattened - plate * pointCount;
    const uint cellAddress = PlateCellReadAddress(plate, cell, pointCount);
    const CrustFlagBits flags = LoadCrustFlagsIn(cellAddress);
    const CrustStateData state = LoadCrustStateIn(cellAddress);
    const float timeMy = UpliftConstants.Time;
    const float elevation = CellElevationKm(flags, state, timeMy);

    if (elevation <= 0.0f || state.GetOrogenyType() == OrogenyVolcanic)
    {
        return;
    }

    // the time and the diffusion number of this sub-step
    const float dt = StepParams.TimeStepMy / float(substepCount);
    const float kappa = min(stepKappa / float(substepCount), ErosionKappaLimit);

    uint baseFace;
    int faceX;
    int faceY;
    HealpixDecode(cell, StepParams.HealpixOrder, baseFace, faceX, faceY);

    float flux = 0.0f;

    [unroll]
    for (uint cardinal = 0u; cardinal < 4u; ++cardinal)
    {
        const uint direction = cardinal * 2u;
        const int neighbour = HealpixNeighbor(baseFace, faceX, faceY,
                                              k_NeighborDeltaX[direction], k_NeighborDeltaY[direction],
                                              StepParams.HealpixOrder);

        if (neighbour < 0)
        {
            continue;
        }

        const uint neighbourFlat = PlateCellReadAddress(plate, uint(neighbour), pointCount);
        const CrustFlagBits neighbourFlags = LoadCrustFlagsIn(neighbourFlat);

        // the edge of the plate: the crust on the far side belongs to another plate, so no flux
        if (!neighbourFlags.IsAlive())
        {
            continue;
        }

        const float neighbourHeight = max(CellElevationKm(neighbourFlags, LoadCrustStateIn(neighbourFlat), timeMy), 0.0f);
        flux += neighbourHeight - elevation;
    }

    float changeZ = kappa * flux;

    // orogenic collapse of the part above the collapse elevation
    const float excess = elevation + changeZ - ShapingConstants.CollapseElevationKm;
    if (excess > 0.0f && ShapingConstants.CollapseTimeMy > 0.0f)
    {
        changeZ -= excess * (1.0f - exp(-dt / ShapingConstants.CollapseTimeMy));
    }

    // erosion goes to sea level at most: it cannot dig below the ocean surface
    changeZ = max(changeZ, -elevation);

    // current conversion for thickness changes: convert changeZ to crustal thickness so things 
    // stay the same
    const float landFactor = flags.IsContinental() ?
                             AiryLandFactor(ShapingConstants.ContinentalDensity) :
                             AiryLandFactor(ShapingConstants.OceanicDensity);
    const float floorThickness = flags.IsContinental() ?
                                 ShapingConstants.ContinentalSeaLevelThicknessKm :
                                 ShapingConstants.OceanicRefThicknessKm;
    const float newThickness = max(state.GetThickness() + (changeZ / landFactor), floorThickness);
    ErodedRelief.Store(slot, newThickness);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void ApplyErosionCS(uint3 threadId : SV_DispatchThreadID, uniform uint substep, uniform uint substepSlots)
{
    const uint slot = threadId.x;
    const uint maxPoints = LoadPlateLiveOffset(StepParams.PlateCount);

    if (slot >= maxPoints)
    {
        return;
    }

    if ((ShapingConstants.Flags & ShapingFlagErosionEnabled) == 0u)
    {
        return;
    }

    const float stepKappa = ErosionStepKappa(StepParams.PointCount);
    const uint substepCount = ErosionSubstepCount(stepKappa, substepSlots);

    if (substep >= substepCount)
    {
        return;
    }

    const float thickness = ErodedReliefIn.Load(slot);

    if (thickness == ErosionUnchanged)
    {
        return;
    }

    const uint flattened = LiveCell.Load(slot);
    const uint pointCount = StepParams.PointCount;
    const uint plate = PlateOfFlatCell(flattened, pointCount);
    const uint cell = flattened - plate * pointCount;
    const uint cellAddress = PlateCellReadAddress(plate, cell, pointCount);
    CrustStateData state = LoadCrustState(cellAddress);
    state.SetThickness(thickness);
    StoreCrustState(cellAddress, state);
}
