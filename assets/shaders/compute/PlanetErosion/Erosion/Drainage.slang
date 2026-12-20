implementing ErosionPatch;

// 1-wave (16x2 = 32 lanes) register-blocked 16x8 tile Planchon-Darboux depression fill.
// Each lane holds 4 vertical cells in registers and exchanges neighbors via WaveReadLaneAt:
// zero LDS, zero bank conflicts, zero workgroup barriers.
// Planchon-Darboux only lowers water, so the start water must be at or above the true fill. Each step starts from the
// last step's water; the first pass of a step (lift_scale 1) raises it by the uplift of this step, so a rising sill
// keeps its lake full. The host seeds the first step with an exact Priority-Flood fill.
internal float FillStartWater(uint idx, float g, float lift_scale)
{
    const float lift = lift_scale * max(UpliftRateIn[idx] * Uniforms.UpliftScale * Uniforms.DtYr, 0.0);
    return max(g, ScalarSrcIn[idx] + lift);
}

internal float LoadFillWater(int gx, int gy, int w, int h, float lift_scale)
{
    if (gx < 0 || gy < 0 || gx >= w || gy >= h)
    {
        return 1.0e30;
    }

    const uint idx = CellIndex(uint(gx), uint(gy), Uniforms.Width);
    const float g = TotalHIn[idx];
    const bool pinned = IsOceanCell(OceanBaseIn[idx]) || IsBorderCell(uint(gx), uint(gy), Uniforms.Width, Uniforms.Height);
    return pinned ? g : FillStartWater(idx, g, lift_scale);
}

internal void FillTile(uint3 group_id, uint3 local_tid, float lift_scale)
{
    const uint lx = local_tid.x;
    const uint halfY = local_tid.y & 1u;
    const uint lane = (halfY * 16u) + lx;
    const uint leftLane = (lx > 0u) ? (lane - 1u) : lane;
    const uint rightLane = (lx < 15u) ? (lane + 1u) : lane;
    const uint otherHalf = lane ^ 16u;

    const int gx = int(group_id.x) * 16 + int(lx);
    const int yBase = (int(group_id.y) * 8 + int(local_tid.y)) * 4;
    const int w = int(Uniforms.Width);
    const int h = int(Uniforms.Height);

    float ground[4];
    float water[4];
    uint pinnedMask = 0u;

    [unroll]
    for (int r = 0; r < 4; ++r)
    {
        const int gy = yBase + r;

        if (gx < 0 || gy < 0 || gx >= w || gy >= h)
        {
            ground[r] = 1.0e30;
            water[r] = 1.0e30;
            pinnedMask |= (1u << uint(r));
        }
        else
        {
            const uint idx = CellIndex(uint(gx), uint(gy), Uniforms.Width);
            const float g = TotalHIn[idx];
            const bool pinned = IsOceanCell(OceanBaseIn[idx]) || IsBorderCell(uint(gx), uint(gy), Uniforms.Width, Uniforms.Height);
            ground[r] = g;
            water[r] = pinned ? g : FillStartWater(idx, g, lift_scale);

            if (pinned)
            {
                pinnedMask |= (1u << uint(r));
            }
        }
    }

    const float haloTop = (halfY == 0u) ? LoadFillWater(gx, yBase - 1, w, h, lift_scale) : 1.0e30;
    const float haloBot = (halfY == 1u) ? LoadFillWater(gx, yBase + 4, w, h, lift_scale) : 1.0e30;
    float haloL[6];
    float haloR[6];

    [unroll]
    for (int k = 0; k < 6; ++k)
    {
        haloL[k] = (lx == 0u) ? LoadFillWater(gx - 1, yBase + k - 1, w, h, lift_scale) : 1.0e30;
        haloR[k] = (lx == 15u) ? LoadFillWater(gx + 1, yBase + k - 1, w, h, lift_scale) : 1.0e30;
    }

    const float eps = Uniforms.FillEpsM;
    const float epsDiag = eps * k_Sqrt2;
    const uint iters = max(Uniforms.FillLdsIters, 1u);

    for (uint iter = 0u; iter < iters; ++iter)
    {
        const float seamOut = (halfY == 0u) ? water[3] : water[0];
        const float seamIn = WaveReadLaneAt(seamOut, otherHalf);

        float c[6];
        c[0] = (halfY == 0u) ? haloTop : seamIn;
        c[1] = water[0];
        c[2] = water[1];
        c[3] = water[2];
        c[4] = water[3];
        c[5] = (halfY == 0u) ? seamIn : haloBot;

        float l[6];
        float rg[6];

        [unroll]
        for (int k = 0; k < 6; ++k)
        {
            const float shL = WaveReadLaneAt(c[k], leftLane);
            const float shR = WaveReadLaneAt(c[k], rightLane);
            l[k] = (lx > 0u) ? shL : haloL[k];
            rg[k] = (lx < 15u) ? shR : haloR[k];
        }

        [unroll]
        for (int r = 0; r < 4; ++r)
        {
            if ((pinnedMask & (1u << uint(r))) == 0u)
            {
                const int k = r + 1;
                float minNbr = min(min(rg[k], l[k]), min(c[k - 1], c[k + 1])) + eps;
                const float minDiag = min(min(rg[k - 1], l[k - 1]), min(l[k + 1], rg[k + 1])) + epsDiag;
                minNbr = min(minNbr, minDiag);
                water[r] = max(ground[r], min(water[r], minNbr));
            }
        }
    }

    if (gx < w)
    {
        [unroll]
        for (int r = 0; r < 4; ++r)
        {
            const int gy = yBase + r;

            if (gy < h)
            {
                ScalarDstRW[CellIndex(uint(gx), uint(gy), Uniforms.Width)] = water[r];
            }
        }
    }
}

// The first pass of each step: starts from the last step's water raised by this step's uplift.
[shader("compute")]
[numthreads(16, 8, 1)]
void ErosionFillTileWarmCS(uint3 group_id : SV_GroupID, uint3 local_tid : SV_GroupThreadID)
{
    FillTile(group_id, local_tid, 1.0);
}

[shader("compute")]
[numthreads(16, 8, 1)]
void ErosionFillTileCS(uint3 group_id : SV_GroupID, uint3 local_tid : SV_GroupThreadID)
{
    FillTile(group_id, local_tid, 0.0);
}

// Floods land that drains to the ocean below sea level (a subsided coast, a drowned valley). The fill pins ocean cells
// at their seafloor, so such a cell gets water below the sea. OceanBase only goes down: it keeps the lowest level at
// which the cell joined the ocean, so the cell is land again when the sea falls below that level.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionOceanUpdateCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= Uniforms.Width || tid.y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = CellIndex(tid.x, tid.y, Uniforms.Width);
    const float water = WaterHIn[idx];

    if (water < CurrentSeaLevelM())
    {
        OceanBaseRW[idx] = min(OceanBaseRW[idx], water);
    }
}

// Computes D8 steepest descent (ReceiverRW) and MFD flow weights (MfdWeightsRW, packed 8x uint8)
// on the depression-filled surface WaterHIn. When MfdExponent <= 0, writes 255 to the D8 receiver.
internal void ComputeReceivers(uint3 tid, float mfd_exponent);

[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionReceiverCS(uint3 tid : SV_DispatchThreadID)
{
    ComputeReceivers(tid, Uniforms.MfdExponent);
}

// Ice routes on the same filled surface with its own exponent: a higher exponent concentrates the flux into the
// steepest descent, so ice gathers into valleys instead of spreading as a sheet.
static const float k_IceMfdExponent = 4.0;

[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionIceReceiverCS(uint3 tid : SV_DispatchThreadID)
{
    ComputeReceivers(tid, k_IceMfdExponent);
}

internal void ComputeReceivers(uint3 tid, float mfd_exponent)
{
    const uint x = tid.x;
    const uint y = tid.y;

    if (x >= Uniforms.Width || y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = CellIndex(x, y, Uniforms.Width);

    if (IsOceanCell(OceanBaseIn[idx]) || IsBorderCell(x, y, Uniforms.Width, Uniforms.Height))
    {
        ReceiverRW[idx] = -1;
        MfdWeightsRW[idx] = uint2(0u, 0u);
        return;
    }

    const float hSelf = WaterHIn[idx];
    float bestSlope = 0.0;
    int bestNbr = -1;
    int bestDir = -1;
    uint bestTie = 0u;
    float rawW[8];
    float sumW = 0.0;
    const bool useMfd = mfd_exponent > 0.0;

    [unroll]
    for (int k = 0; k < 8; ++k)
    {
        rawW[k] = 0.0;
        const int nx = int(x) + k_D8Offset[k].x;
        const int ny = int(y) + k_D8Offset[k].y;

        if (nx < 0 || ny < 0 || nx >= int(Uniforms.Width) || ny >= int(Uniforms.Height))
        {
            continue;
        }

        const uint nIdx = CellIndex(uint(nx), uint(ny), Uniforms.Width);
        const float drop = hSelf - WaterHIn[nIdx];

        if (drop > 0.0)
        {
            const float slope = drop * k_D8InvDistScale[k];
            const uint tie = HashCell2D(uint(nx), uint(ny));

            if (slope > bestSlope || (slope == bestSlope && tie > bestTie))
            {
                bestSlope = slope;
                bestNbr = int(nIdx);
                bestDir = k;
                bestTie = tie;
            }

            if (useMfd)
            {
                const float wk = pow(slope, mfd_exponent);
                rawW[k] = wk;
                sumW += wk;
            }
        }
    }

    ReceiverRW[idx] = bestNbr;

    uint q[8];

    [unroll]
    for (int k = 0; k < 8; ++k)
    {
        q[k] = 0u;
    }

    if (bestDir >= 0)
    {
        if (useMfd && sumW > 0.0)
        {
            uint qSum = 0u;

            [unroll]
            for (int k = 0; k < 8; ++k)
            {
                const uint v = uint(round(255.0 * (rawW[k] / sumW)));
                q[k] = v;
                qSum += v;
            }

            // Ensure exact conservation (sum of packed bytes == 255) by adjusting the steepest direction.
            if (qSum != 255u)
            {
                const int delta = 255 - int(qSum);
                q[bestDir] = uint(clamp(int(q[bestDir]) + delta, 0, 255));
            }
        }
        else
        {
            q[bestDir] = 255u;
        }
    }

    const uint lo = q[0] | (q[1] << 8u) | (q[2] << 16u) | (q[3] << 24u);
    const uint hi = q[4] | (q[5] << 8u) | (q[6] << 16u) | (q[7] << 24u);
    MfdWeightsRW[idx] = uint2(lo, hi);
}

// 1-wave (16x2 = 32 lanes) register-blocked 16x8 tile Block-Jacobi gather drainage area over MFD/D8.
// Pre-gathers incoming neighbor flow weights into uint2 registers per cell before the loop;
// inner iterations use WaveReadLaneAt only (zero LDS, zero barriers).
internal float LoadAreaScalar(int gx, int gy, int w, int h)
{
    if (gx < 0 || gy < 0 || gx >= w || gy >= h)
    {
        return 0.0;
    }

    const uint idx = CellIndex(uint(gx), uint(gy), Uniforms.Width);
    return IsOceanCell(OceanBaseIn[idx]) ? 0.0 : ScalarSrcIn[idx];
}

internal uint2 GatherIncomingMfdWeights(int gx, int gy, int w, int h)
{
    uint lo = 0u;
    uint hi = 0u;

    [unroll]
    for (int k = 0; k < 8; ++k)
    {
        const int nx = gx + k_D8Offset[k].x;
        const int ny = gy + k_D8Offset[k].y;

        if (nx >= 0 && ny >= 0 && nx < w && ny < h)
        {
            const uint nIdx = CellIndex(uint(nx), uint(ny), Uniforms.Width);
            const uint oppDir = uint((k + 4) & 7);
            const uint wByte = UnpackMfdByte(MfdWeightsIn[nIdx], oppDir);

            if (k < 4)
            {
                lo |= (wByte << (uint(k) * 8u));
            }
            else
            {
                hi |= (wByte << (uint(k - 4) * 8u));
            }
        }
    }

    return uint2(lo, hi);
}

// The local source term of the gather. Water: precipitation times cell area. Ice: the surface mass balance times
// cell area, which is negative below the snowline.
internal float AreaLocalSource(uint idx, bool ice_flux)
{
    if (ice_flux)
    {
        return Uniforms.CellAreaM2 * IceMassBalanceMYr(idx, TotalHIn[idx]);
    }

    return (Uniforms.CellAreaM2 * PrecipIn[idx] * Uniforms.PrecipScale) + EdgeInflowIn[idx];
}

// Ice flux clamps at zero: the glacier ends where the flux from above has all melted.
internal void AreaJacobiTile(uint3 group_id, uint3 local_tid, bool ice_flux)
{
    const uint lx = local_tid.x;
    const uint halfY = local_tid.y & 1u;
    const uint lane = (halfY * 16u) + lx;
    const uint leftLane = (lx > 0u) ? (lane - 1u) : lane;
    const uint rightLane = (lx < 15u) ? (lane + 1u) : lane;
    const uint otherHalf = lane ^ 16u;

    const int gx = int(group_id.x) * 16 + int(lx);
    const int yBase = (int(group_id.y) * 8 + int(local_tid.y)) * 4;
    const int w = int(Uniforms.Width);
    const int h = int(Uniforms.Height);

    float area[4];
    float localA[4];
    uint2 inW[4];
    uint landMask = 0u;

    [unroll]
    for (int r = 0; r < 4; ++r)
    {
        const int gy = yBase + r;

        if (gx < 0 || gy < 0 || gx >= w || gy >= h)
        {
            area[r] = 0.0;
            localA[r] = 0.0;
            inW[r] = uint2(0u, 0u);
        }
        else
        {
            const uint idx = CellIndex(uint(gx), uint(gy), Uniforms.Width);
            const bool ocean = IsOceanCell(OceanBaseIn[idx]);
            area[r] = ocean ? 0.0 : ScalarSrcIn[idx];
            localA[r] = ocean ? 0.0 : AreaLocalSource(idx, ice_flux);
            inW[r] = ocean ? uint2(0u, 0u) : GatherIncomingMfdWeights(gx, gy, w, h);

            if (!ocean)
            {
                landMask |= (1u << uint(r));
            }
        }
    }

    const float haloTop = (halfY == 0u) ? LoadAreaScalar(gx, yBase - 1, w, h) : 0.0;
    const float haloBot = (halfY == 1u) ? LoadAreaScalar(gx, yBase + 4, w, h) : 0.0;
    float haloL[6];
    float haloR[6];

    [unroll]
    for (int k = 0; k < 6; ++k)
    {
        haloL[k] = (lx == 0u) ? LoadAreaScalar(gx - 1, yBase + k - 1, w, h) : 0.0;
        haloR[k] = (lx == 15u) ? LoadAreaScalar(gx + 1, yBase + k - 1, w, h) : 0.0;
    }

    const float inv255 = 1.0 / 255.0;
    const uint iters = max(Uniforms.AreaLdsIters, 1u);

    for (uint iter = 0u; iter < iters; ++iter)
    {
        const float seamOut = (halfY == 0u) ? area[3] : area[0];
        const float seamIn = WaveReadLaneAt(seamOut, otherHalf);

        float c[6];
        c[0] = (halfY == 0u) ? haloTop : seamIn;
        c[1] = area[0];
        c[2] = area[1];
        c[3] = area[2];
        c[4] = area[3];
        c[5] = (halfY == 0u) ? seamIn : haloBot;

        float l[6];
        float rg[6];

        [unroll]
        for (int k = 0; k < 6; ++k)
        {
            const float shL = WaveReadLaneAt(c[k], leftLane);
            const float shR = WaveReadLaneAt(c[k], rightLane);
            l[k] = (lx > 0u) ? shL : haloL[k];
            rg[k] = (lx < 15u) ? shR : haloR[k];
        }

        [unroll]
        for (int r = 0; r < 4; ++r)
        {
            float sum = localA[r];

            if ((landMask & (1u << uint(r))) != 0u)
            {
                const int k = r + 1;
                const uint lo = inW[r].x;
                const uint hi = inW[r].y;
                float inflow = 0.0;
                inflow += float((lo >>  0u) & 0xFFu) * rg[k];
                inflow += float((lo >>  8u) & 0xFFu) * rg[k - 1];
                inflow += float((lo >> 16u) & 0xFFu) * c[k - 1];
                inflow += float((lo >> 24u) & 0xFFu) * l[k - 1];
                inflow += float((hi >>  0u) & 0xFFu) * l[k];
                inflow += float((hi >>  8u) & 0xFFu) * l[k + 1];
                inflow += float((hi >> 16u) & 0xFFu) * c[k + 1];
                inflow += float((hi >> 24u) & 0xFFu) * rg[k + 1];
                sum += inflow * inv255;
            }

            area[r] = ice_flux ? max(sum, 0.0) : sum;
        }
    }

    if (gx < w)
    {
        [unroll]
        for (int r = 0; r < 4; ++r)
        {
            const int gy = yBase + r;

            if (gy < h)
            {
                ScalarDstRW[CellIndex(uint(gx), uint(gy), Uniforms.Width)] = area[r];
            }
        }
    }
}

[shader("compute")]
[numthreads(16, 8, 1)]
void ErosionAreaJacobiTileCS(uint3 group_id : SV_GroupID, uint3 local_tid : SV_GroupThreadID)
{
    AreaJacobiTile(group_id, local_tid, false);
}

[shader("compute")]
[numthreads(16, 8, 1)]
void ErosionIceFluxJacobiTileCS(uint3 group_id : SV_GroupID, uint3 local_tid : SV_GroupThreadID)
{
    AreaJacobiTile(group_id, local_tid, true);
}

// LDS buffers kept for exact topological gather (ErosionAreaExactTileCS).
groupshared float s_AreaA[324];
groupshared float s_AreaB[324];
groupshared float s_LocalA[324];
groupshared uint2 s_Mfd[324];

// Exact topological accumulation init: ocean cells start ready (0 area),
// land cells start unready with their local cell area + edge inflow.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionAreaExactInitCS(uint3 tid : SV_DispatchThreadID)
{
    const uint x = tid.x;
    const uint y = tid.y;

    if (x >= Uniforms.Width || y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = CellIndex(x, y, Uniforms.Width);

    if (IsOceanCell(OceanBaseIn[idx]))
    {
        ScalarDstRW[idx] = 0.0;
        ReadyDstRW[idx] = 1u;
        return;
    }

    ScalarDstRW[idx] = (Uniforms.CellAreaM2 * PrecipIn[idx] * Uniforms.PrecipScale) + EdgeInflowIn[idx];
    ReadyDstRW[idx] = 0u;
}

// 16x16 LDS tile monotone topological gather for exact MFD/D8 drainage area (zero atomics).
// Because every positive-weight MFD edge strictly descends WaterH, the flow graph is a DAG:
// a cell becomes Ready=1 as soon as all its positive-weight donors have Ready=1.
groupshared uint s_ReadyA[324];
groupshared uint s_ReadyB[324];

[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionAreaExactTileCS(uint3 group_id : SV_GroupID, uint3 local_tid : SV_GroupThreadID, uint linear_id : SV_GroupIndex)
{
    const int baseX = int(group_id.x) * 16 - 1;
    const int baseY = int(group_id.y) * 16 - 1;
    const int w = int(Uniforms.Width);
    const int h = int(Uniforms.Height);

    for (uint slot = linear_id; slot < 324u; slot += 256u)
    {
        const int lx = int(slot % 18u);
        const int ly = int(slot / 18u);
        const int gx = baseX + lx;
        const int gy = baseY + ly;

        if (gx < 0 || gy < 0 || gx >= w || gy >= h)
        {
            s_AreaA[slot] = 0.0;
            s_AreaB[slot] = 0.0;
            s_LocalA[slot] = 0.0;
            s_Mfd[slot] = uint2(0u, 0u);
            s_ReadyA[slot] = 1u;
            s_ReadyB[slot] = 1u;
        }
        else
        {
            const uint idx = CellIndex(uint(gx), uint(gy), Uniforms.Width);
            const bool ocean = IsOceanCell(OceanBaseIn[idx]);
            const float a = ocean ? 0.0 : ScalarSrcIn[idx];
            const float localA = ocean ? 0.0 : ((Uniforms.CellAreaM2 * PrecipIn[idx] * Uniforms.PrecipScale) + EdgeInflowIn[idx]);
            const uint rdy = ReadySrcIn[idx];
            s_AreaA[slot] = a;
            s_AreaB[slot] = a;
            s_LocalA[slot] = localA;
            s_Mfd[slot] = MfdWeightsIn[idx];
            s_ReadyA[slot] = rdy;
            s_ReadyB[slot] = rdy;
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const uint lx = local_tid.x + 1u;
    const uint ly = local_tid.y + 1u;
    const uint selfSlot = (ly * 18u) + lx;
    const uint gx = group_id.x * 16u + local_tid.x;
    const uint gy = group_id.y * 16u + local_tid.y;
    const bool inBounds = (gx < Uniforms.Width && gy < Uniforms.Height);
    const uint iters = max(Uniforms.AreaLdsIters, 1u);

    for (uint iter = 0u; iter < iters; ++iter)
    {
        const bool readA = (iter & 1u) == 0u;
        uint curReady = readA ? s_ReadyA[selfSlot] : s_ReadyB[selfSlot];
        float curArea = readA ? s_AreaA[selfSlot] : s_AreaB[selfSlot];

        if (curReady == 0u && inBounds)
        {
            bool allDonorsReady = true;
            float sum = s_LocalA[selfSlot];

            [unroll]
            for (int k = 0; k < 8; ++k)
            {
                const uint nSlot = uint((int(ly) + k_D8Offset[k].y) * 18 + (int(lx) + k_D8Offset[k].x));
                const uint oppDir = uint((k + 4) & 7);
                const uint wByte = UnpackMfdByte(s_Mfd[nSlot], oppDir);

                if (wByte != 0u)
                {
                    const uint nReady = readA ? s_ReadyA[nSlot] : s_ReadyB[nSlot];

                    if (nReady == 0u)
                    {
                        allDonorsReady = false;
                    }
                    else
                    {
                        const float wFrac = float(wByte) * (1.0 / 255.0);
                        sum += wFrac * (readA ? s_AreaA[nSlot] : s_AreaB[nSlot]);
                    }
                }
            }

            if (allDonorsReady)
            {
                curArea = sum;
                curReady = 1u;
            }
        }

        if (readA)
        {
            s_AreaB[selfSlot] = curArea;
            s_ReadyB[selfSlot] = curReady;
        }
        else
        {
            s_AreaA[selfSlot] = curArea;
            s_ReadyA[selfSlot] = curReady;
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (inBounds)
    {
        const uint idx = CellIndex(gx, gy, Uniforms.Width);
        const bool finalInB = (iters & 1u) == 1u;
        ScalarDstRW[idx] = finalInB ? s_AreaB[selfSlot] : s_AreaA[selfSlot];
        ReadyDstRW[idx] = finalInB ? s_ReadyB[selfSlot] : s_ReadyA[selfSlot];
    }
}
