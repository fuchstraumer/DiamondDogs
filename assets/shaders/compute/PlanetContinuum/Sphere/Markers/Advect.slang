implementing ContinuumSphere;
__include Sphere.Markers.Common;

// =============================================================================
// Marker Advection (RK2 + Deformation Gradient F) and Inter-Tile Migration
// =============================================================================

[shader("compute")]
[numthreads(64, 1, 1)]
void MarkerAdvectCS(uint3 groupId : SV_GroupID, uint3 laneId : SV_GroupThreadID)
{
    const uint tile = groupId.x;
    const uint lane = laneId.x;
    const uint tileCount = Uniforms.CellCount >> k_MarkerTileShift;

    if (tile >= tileCount)
    {
        return;
    }

    const uint poolTile = MarkerPageTableIn[tile];

    if (poolTile == k_MarkerNoTile)
    {
        return;
    }

    const uint tileBase = poolTile * k_MarkerTileCapacity;
    const float invR = 1.0f / max(Uniforms.PlanetRadiusKm, 1.0f);
    const float halfDtOverR = 0.5f * Uniforms.DtMy * invR;
    const float dtOverR = Uniforms.DtMy * invR;

    for (uint s = lane; s < k_MarkerTileCapacity; s += k_MarkerTileCells)
    {
        MarkerRecord rec = MarkerPoolRW[tileBase + s];

        if ((rec.Meta & k_MarkerAliveBit) == 0u)
        {
            continue;
        }

        const float3 p0 = OctDecode(rec.OctPos);
        const uint cell0 = HealpixVecToPix(p0, Uniforms.Order);
        const float3 v0 = VelIn[cell0].xyz;

        // RK2 midpoint advection on the unit sphere
        const float3 pMid = normalize(p0 + halfDtOverR * v0);
        const uint cellMid = HealpixVecToPix(pMid, Uniforms.Order);
        const float3 vMid = VelIn[cellMid].xyz;
        const float3 p1 = normalize(p0 + dtOverR * vMid);

        // LD1: integrate deformation gradient F <- (I + dt * grad v) F and parallel-transport to p1
        float3 t1Old, t2Old;
        CubeTangentBasis(p0, t1Old, t2Old);
        float3 e1 = rec.F.x * t1Old + rec.F.z * t2Old;
        float3 e2 = rec.F.y * t1Old + rec.F.w * t2Old;

        e1 += Uniforms.DtMy * EvalCellGradAlong(cellMid, e1);
        e2 += Uniforms.DtMy * EvalCellGradAlong(cellMid, e2);

        e1 = ParallelTransport(e1, p0, p1);
        e2 = ParallelTransport(e2, p0, p1);

        // Guard against extreme singular-value overflow over 1000+ My while preserving strike direction
        const float len1 = length(e1);
        const float len2 = length(e2);

        if (len1 > 50.0f)
        {
            e1 *= (50.0f / len1);
        }
        else if (len1 < 0.02f && len1 > k_SmallEps)
        {
            e1 *= (0.02f / len1);
        }

        if (len2 > 50.0f)
        {
            e2 *= (50.0f / len2);
        }
        else if (len2 < 0.02f && len2 > k_SmallEps)
        {
            e2 *= (0.02f / len2);
        }

        float3 t1New, t2New;
        CubeTangentBasis(p1, t1New, t2New);
        rec.F = float4(dot(e1, t1New), dot(e2, t1New), dot(e1, t2New), dot(e2, t2New));
        rec.OctPos = OctEncode(p1);

        const uint cell1 = HealpixVecToPix(p1, Uniforms.Order);
        const uint tile1 = cell1 >> k_MarkerTileShift;

        if (ThicknessIn[cell1] <= 0.1f)
        {
            rec.Meta = 0u;
            MarkerPoolRW[tileBase + s] = rec;
        }
        else if (tile1 == tile)
        {
            MarkerPoolRW[tileBase + s] = rec;
        }
        else
        {
            MarkerPoolRW[tileBase + s].Meta = 0u;
            MarkerTileNeedRW[tile1] = 1u;

            int dst = 0;
            InterlockedAdd(MarkerAllocatorRW[k_AllocSlotMigrateCount], 1, dst);

            if (uint(dst) < Uniforms.MarkerMigrateCap)
            {
                MarkerMigrateBufRW[uint(dst)] = rec;
                MarkerMigrateCellRW[uint(dst)] = cell1;
            }
        }
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MarkerMigrateCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;
    const uint count = min(uint(max(MarkerAllocatorIn[k_AllocSlotMigrateCount], 0)), Uniforms.MarkerMigrateCap);

    if (idx >= count)
    {
        return;
    }

    const uint cell1 = MarkerMigrateCellIn[idx];
    const uint tile1 = cell1 >> k_MarkerTileShift;
    const uint poolTile = MarkerPageTableIn[tile1];

    if (poolTile == k_MarkerNoTile)
    {
        return;
    }

    uint slot = 0u;
    InterlockedAdd(MarkerTileCountRW[tile1], 1u, slot);

    if (slot < k_MarkerTileCapacity)
    {
        MarkerPoolRW[poolTile * k_MarkerTileCapacity + slot] = MarkerMigrateBufIn[idx];
    }
}
