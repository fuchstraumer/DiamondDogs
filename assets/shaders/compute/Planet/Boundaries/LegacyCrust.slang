implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Boundaries.Classify;
__include Boundaries.Subduction;

// Frozen --verify reference crust passes (FillGapsCS, RemoveSubductedCS).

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
        WriteNewOceanCrust(PlateCellWriteAddress(uint(plate), uint(cell), StepParams.PointCount));
        StoreOwners(point, int2(plate, cell), owners.Data.zw);
    }

    PreviousPlate.Store(point, plate);
}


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
