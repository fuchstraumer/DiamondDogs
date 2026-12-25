implementing ErosionPatch;

// Credits: Planchon and Darboux (2001), depression fill; Yuan et al. (2019), sediment flux.
// References: applications/PlanetGen/erosion/REFERENCES.md

// 1-wave (16x2 = 32 lanes) register-blocked 16x8 tile Planchon-Darboux depression fill.
// Each lane holds 4 vertical cells in registers and exchanges neighbors via WaveReadLaneAt:
// zero LDS, zero bank conflicts, zero workgroup barriers.
// Planchon-Darboux only lowers water, so the start water must be at or above the true fill. Each step starts from the
// last step's water; the first pass of a step (lift_scale 1) raises it by the uplift of this step, so a rising sill
// keeps its lake full. The host seeds the first step with an exact Priority-Flood fill.
internal float FillStartWater(uint idx, float g, float lift_scale)
{
    const float lift = lift_scale * max((UpliftRateIn[idx] + AnchorUIn[idx]) * Uniforms.UpliftScale * Uniforms.DtYr, 0.0);
    // On the step after a lake update, the warm pass starts from the host water balance instead of the last water. The
    // host solved it on this step's ground (uplift included), so it gets no lift: a per-cell lift would tilt the lakes.
    const bool lakeStart = (lift_scale > 0.5) && (LakeEpochIn[0] == StepStateIn[0]);
    return max(g, lakeStart ? LakeWaterIn[idx] : (ScalarSrcIn[idx] + lift));
}

// Water surface of a closed border cell, far above any ground. ErosionTypes.hpp has the same value (k_BorderWallM).
static const float k_BorderWallM = 1.0e5;

// The water surface of an ocean or border cell: its ground, the level of the coarse level's lake that stands on the border, or
// a wall where the border is closed.
internal float PinnedWater(uint idx, float ground_h, bool on_border)
{
    if (!on_border || IsOceanCell(OceanBaseIn[idx]))
    {
        return ground_h;
    }

    return (EdgeInflowIn[idx].x < 0.0) ? k_BorderWallM : max(ground_h, EdgeInflowIn[idx].y);
}

internal float LoadFillWater(int gx, int gy, int w, int h, float lift_scale)
{
    if (gx < 0 || gy < 0 || gx >= w || gy >= h)
    {
        return 1.0e30;
    }

    const uint idx = CellIndex(uint(gx), uint(gy), Uniforms.Width);
    const float g = TotalHIn[idx];
    const bool onBorder = IsBorderCell(uint(gx), uint(gy), Uniforms.Width, Uniforms.Height);
    const bool pinned = IsOceanCell(OceanBaseIn[idx]) || onBorder;
    return pinned ? PinnedWater(idx, g, onBorder) : FillStartWater(idx, g, lift_scale);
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
            const bool onBorder = IsBorderCell(uint(gx), uint(gy), Uniforms.Width, Uniforms.Height);
            const bool pinned = IsOceanCell(OceanBaseIn[idx]) || onBorder;
            ground[r] = g;
            water[r] = pinned ? PinnedWater(idx, g, onBorder) : FillStartWater(idx, g, lift_scale);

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

    // A closed lake below the sea (a Dead Sea) is not the ocean.
    if ((water < CurrentSeaLevelM()) && (LakeStateIn[idx] < 1.5))
    {
        OceanBaseRW[idx] = min(OceanBaseRW[idx], water);
    }
}

// LakeRecvIn of a cell inside a lake or closed basin (ErosionLakes.cpp has the same value).
static const int k_LakeInterior = -2;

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
    const int lakeRecv = LakeRecvIn[idx];

    // Inside a lake the flow fans out over all lake cells nearer the outlet, so a river builds a delta at its mouth. One
    // receiver per cell drew straight sediment causeways across the lake. It must not leave over a low rim, only through
    // the outlet cell. When the surface moved since the last lake update and no lake cell is lower, any lower cell will do.
    bool lakeOnly = false;

    if (lakeRecv == k_LakeInterior)
    {
        [unroll]
        for (int k = 0; k < 8; ++k)
        {
            const int nx = int(x) + k_D8Offset[k].x;
            const int ny = int(y) + k_D8Offset[k].y;

            if (nx >= 0 && ny >= 0 && nx < int(Uniforms.Width) && ny < int(Uniforms.Height))
            {
                const uint nIdx = CellIndex(uint(nx), uint(ny), Uniforms.Width);
                lakeOnly = lakeOnly || ((LakeRecvIn[nIdx] != -1) && (WaterHIn[nIdx] < hSelf));
            }
        }
    }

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

        if ((drop > 0.0) && !(lakeOnly && (LakeRecvIn[nIdx] == -1)))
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

    // An outlet or spillway cell with a host receiver routes D8 to it: one outlet per lake (erosion README,
    // "Lake outlets"). Only when the receiver is strictly lower on the current surface: then every edge goes down
    // and the graph has no cycle, also when the surface moved since the last lake update. Else MFD as usual.
    bool forced = false;

    if ((lakeRecv >= 0) && (WaterHIn[uint(lakeRecv)] < hSelf))
    {
        [unroll]
        for (int k = 0; k < 8; ++k)
        {
            const int nx = int(x) + k_D8Offset[k].x;
            const int ny = int(y) + k_D8Offset[k].y;

            if (nx >= 0 && ny >= 0 && nx < int(Uniforms.Width) && ny < int(Uniforms.Height) &&
                int(CellIndex(uint(nx), uint(ny), Uniforms.Width)) == lakeRecv)
            {
                bestNbr = lakeRecv;
                bestDir = k;
                forced = true;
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
        if (useMfd && sumW > 0.0 && !forced)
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

static const uint k_GatherWater = 0u;
static const uint k_GatherIce = 1u;
static const uint k_GatherSediment = 2u;

// The volume (m3/yr) that joins a cell's sediment flux this step: the fluvial cut, the lateral bank loss, and what enters
// across the patch border.
internal float SedSourceM3Yr(uint idx)
{
    return ((max(FluvialCutIn[idx], 0.0) + max(LateralCutIn[idx], 0.0)) * Uniforms.CellAreaM2 / Uniforms.DtYr) + EdgeInflowIn[idx].y;
}

// The share of the sediment supply that a cell passes on: 1 / (1 + G a / Q), Q the drainage area of the step.
internal float SedKeepFraction(uint idx)
{
    const float q = max(DrainAreaIn[idx], 1.0e-3 * Uniforms.CellAreaM2);
    return 1.0 / (1.0 + (max(Uniforms.DepositionG, 0.0) * Uniforms.CellAreaM2 / q));
}

// The share of the sediment supply of a cell that stays in a closed basin: the share of the water that the basin takes off
// there (LakeLoss, on its last cell before the outlet).
internal float BasinKeepShare(uint idx)
{
    const float loss = LakeLossIn[idx];
    return (loss > 0.0) ? (loss / (loss + max(DrainAreaIn[idx], 0.0))) : 0.0;
}

// Sediment that leaves a cell, from the volume that enters it (m3/yr). A lake cell traps everything until it is full
// to its surface, then passes the rest on. Other cells keep the Yuan 2019 fraction. ground_h must be the same value in the flux gather and the deposit pass. The water surface was
// filled before this step's cuts, so the cuts are added back: a river cut is not a lake.
internal float SedOutflowM3Yr(uint idx, float total_supply, float ground_h)
{
    const float supply = total_supply * (1.0 - BasinKeepShare(idx));
    const float preCutH = ground_h + max(FluvialCutIn[idx], 0.0) + max(LateralCutIn[idx], 0.0);
    const float depth = WaterHIn[idx] - preCutH;

    // S2: only the cells the host water balance marks trap sediment (erosion README, "Lakes S2"); eps water on a dry
    // flat is not a lake. A lake cell fills to its surface and a closed basin (states 2 and 3) to its rim. The rest goes
    // on along the host route. A sink that kept all it got put a whole river's sediment into one cell.
    const float lakeState = LakeStateIn[idx];

    if ((Uniforms.LakeTrap > 0.5) && (lakeState > 0.5) && (depth > 0.0))
    {
        return max(supply - (depth * Uniforms.CellAreaM2 / Uniforms.DtYr), 0.0);
    }

    // A full closed basin passes everything: its own water is gone, so the law below would drop it all in one cell.
    if (lakeState > 1.5)
    {
        return supply;
    }

    return supply * SedKeepFraction(idx);
}

// The local source term of the gather. Water: precipitation times cell area. Ice: the surface mass balance times
// cell area, which is negative below the snowline. Sediment: the eroded volume of the step.
internal float AreaLocalSource(uint idx, uint mode)
{
    if (mode == k_GatherIce)
    {
        return Uniforms.CellAreaM2 * IceMassBalanceMYr(idx, TotalHIn[idx]);
    }

    if (mode == k_GatherSediment)
    {
        return SedSourceM3Yr(idx);
    }

    return (Uniforms.CellAreaM2 * PrecipIn[idx] * Uniforms.PrecipScale) + max(EdgeInflowIn[idx].x, 0.0);
}

// Ice flux clamps at zero: the glacier ends where the flux from above has all melted.
// Sediment (S1, Yuan et al. 2019): Qs_out = (Qs_in + E a) / (1 + G a / Q), with Q the drainage area of the step (the
// precipitation-weighted water flux). Border cells are sinks for sediment, as ocean cells are: their flux is the export.
internal void AreaJacobiTile(uint3 group_id, uint3 local_tid, uint mode)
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
    float waterLoss[4];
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
            waterLoss[r] = 0.0;
            inW[r] = uint2(0u, 0u);
        }
        else
        {
            const uint idx = CellIndex(uint(gx), uint(gy), Uniforms.Width);
            const bool sink = IsOceanCell(OceanBaseIn[idx]) ||
                ((mode == k_GatherSediment) && IsBorderCell(uint(gx), uint(gy), Uniforms.Width, Uniforms.Height));
            area[r] = sink ? 0.0 : ScalarSrcIn[idx];
            localA[r] = sink ? 0.0 : AreaLocalSource(idx, mode);
            inW[r] = sink ? uint2(0u, 0u) : GatherIncomingMfdWeights(gx, gy, w, h);
            waterLoss[r] = (mode == k_GatherWater) ? LakeLossIn[idx] : 0.0;

            if (!sink)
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

            if (mode == k_GatherIce)
            {
                area[r] = max(sum, 0.0);
            }
            else if (mode == k_GatherSediment)
            {
                const uint outIdx = CellIndex(uint(gx), uint(yBase + r), Uniforms.Width);
                area[r] = SedOutflowM3Yr(outIdx, sum, TotalHIn[outIdx]);
            }
            else
            {
                // A closed basin loses its water here, on its last cell before the outlet.
                area[r] = max(sum - waterLoss[r], 0.0);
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
                ScalarDstRW[CellIndex(uint(gx), uint(gy), Uniforms.Width)] = area[r];
            }
        }
    }
}

[shader("compute")]
[numthreads(16, 8, 1)]
void ErosionAreaJacobiTileCS(uint3 group_id : SV_GroupID, uint3 local_tid : SV_GroupThreadID)
{
    AreaJacobiTile(group_id, local_tid, k_GatherWater);
}

[shader("compute")]
[numthreads(16, 8, 1)]
void ErosionIceFluxJacobiTileCS(uint3 group_id : SV_GroupID, uint3 local_tid : SV_GroupThreadID)
{
    AreaJacobiTile(group_id, local_tid, k_GatherIce);
}

[shader("compute")]
[numthreads(16, 8, 1)]
void ErosionSedFluxJacobiTileCS(uint3 group_id : SV_GroupID, uint3 local_tid : SV_GroupThreadID)
{
    AreaJacobiTile(group_id, local_tid, k_GatherSediment);
}
