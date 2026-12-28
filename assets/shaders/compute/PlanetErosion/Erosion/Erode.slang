implementing ErosionPatch;

// 1-wave (16x2 = 32 lanes) register-blocked 16x8 tile Jacobi-implicit Braun & Willett (2013) stream power.
// Zero LDS, zero bank conflicts, zero workgroup barriers; exchanges neighbor heights via WaveReadLaneAt.
internal float LoadStreamHeight(int gx, int gy, int w, int h)
{
    if (gx < 0 || gy < 0 || gx >= w || gy >= h)
    {
        return 0.0;
    }

    return ScalarSrcIn[CellIndex(uint(gx), uint(gy), Uniforms.Width)];
}

internal void AccumStreamNbr(float h_self, float h_nbr, uint w_byte, float rate_scaled, inout float num, inout float den)
{
    if (w_byte != 0u && h_nbr < h_self)
    {
        const float c = rate_scaled * float(w_byte);
        num += c * h_nbr;
        den += c;
    }
}

// The steepness (sqrt of the area times the slope, m) at which K alone sets the cut.
static const float k_ReferenceSteepnessM = 250.0;

// One Newton step towards h = h_start - (cut of the step), for a cut that grows as the steepness to the power StreamN.
// den x h - num is the cut of the linear law. The cut is convex in h, so the steps come down to the answer from above.
internal float NewtonStreamStep(float h, float h_start, float num, float den, float reference_cut, float softness)
{
    const float linearCut = (den * h) - num;

    if (linearCut <= 0.0 || reference_cut <= 0.0)
    {
        return h_start;
    }

    const float stretch = softness * pow(linearCut / reference_cut, Uniforms.StreamN - 1.0);
    const float excess = (h - h_start) + (stretch * linearCut);
    return h - (excess / (1.0 + (Uniforms.StreamN * stretch * den)));
}

// Channel head (Montgomery and Dietrich): a channel starts where A S^2 passes C, so steep ground starts channels at a
// small area and gentle ground needs a large one. Large rivers cut on any slope, so a cell past the area limit always
// cuts. S is the steepest D8 descent of the step's start height, so the implicit solve stays linear. Below the head,
// diffusion and talus shape the hillslope. Smooth ramps, so the head makes no grid lines.
internal float ChannelHeadWeight(uint x, uint y, uint idx, float area)
{
    const float headC = Uniforms.ChannelHeadCM2;
    const float headA = Uniforms.ChannelHeadAreaM2;

    if (headC <= 0.0 && headA <= 0.0)
    {
        return 1.0;
    }

    const float hSelf = TotalHIn[idx];
    float slope = 0.0;

    [unroll]
    for (int k = 0; k < 8; ++k)
    {
        const int nx = int(x) + k_D8Offset[k].x;
        const int ny = int(y) + k_D8Offset[k].y;

        if (nx >= 0 && ny >= 0 && nx < int(Uniforms.Width) && ny < int(Uniforms.Height))
        {
            const float drop = hSelf - TotalHIn[CellIndex(uint(nx), uint(ny), Uniforms.Width)];
            slope = max(slope, drop * Uniforms.InvDxM / k_D8DistScale[k]);
        }
    }

    const float bySlope = (headC > 0.0) ? smoothstep(0.5, 2.0, (area * slope * slope) / headC) : 0.0;
    const float byArea = (headA > 0.0) ? smoothstep(0.5 * headA, 1.5 * headA, area) : 0.0;
    return max(bySlope, byArea);
}

// The square root of the drainage area that a cut meets on its way through the cell. A cut moves up a stream at K sqrt(A),
// so it needs the integral of ds / (K sqrt(A)) to cross the cell, and the cell gets the constant value with the same
// crossing time. With the area at the outlet in its place, a large cell crossed its small headwaters at the speed of the
// stream below them, and walls wore back faster on a coarse level (README, "Fluvial Incision, S1 Sediment,
// Hillslopes, and Coasts").
//
// Two cases, mixed by what the two cells beside the way of the water carry:
// - A river: the cells beside it carry little. Its area grows with the distance s from the divide as areaIn + s^2.
// - Lanes: the cells beside it carry as much. Down a wall the water runs in lanes that are one cell wide at every cell
//   size, so a large cell stands for several streams. One of them has the width laneM and the area areaIn / n + laneM s.
// Slopes shorter than HeadwaterM have no stream and count as one step at that length.
internal float StreamAreaRoot(uint x, uint y, uint idx, float area)
{
    const float headM = Uniforms.HeadwaterM;
    const float dx = Uniforms.DxM;

    if (headM <= 0.0 || dx <= headM || area <= 0.0)
    {
        return sqrt(area);
    }

    const float hSelf = TotalHIn[idx];
    float steepest = 0.0;
    int way = 0;

    [unroll]
    for (int k = 0; k < 8; ++k)
    {
        const int2 next = clamp(int2(int(x), int(y)) + k_D8Offset[k], int2(0, 0), int2(int(Uniforms.Width) - 1, int(Uniforms.Height) - 1));
        const float drop = hSelf - TotalHIn[CellIndex(uint(next.x), uint(next.y), Uniforms.Width)];
        const float slope = drop * Uniforms.InvDxM / k_D8DistScale[k];

        if (slope > steepest)
        {
            steepest = slope;
            way = k;
        }
    }

    // In a hollow no neighbour is lower, so the water has no way to look beside. It gathers there: a river.
    float beside = 0.0;

    [unroll]
    for (int side = 2; side <= 6; side += 4)
    {
        const int2 cell = int2(int(x), int(y)) + k_D8Offset[(way + side) & 7];

        if (steepest > 0.0 && cell.x >= 0 && cell.y >= 0 && cell.x < int(Uniforms.Width) && cell.y < int(Uniforms.Height))
        {
            beside += 0.5 * min(DrainAreaIn[CellIndex(uint(cell.x), uint(cell.y), Uniforms.Width)] / area, 1.0);
        }
    }

    const float areaIn = max(area - Uniforms.CellAreaM2, 0.0);
    // asinh(dx / r) - asinh(headM / r) with r = sqrt(areaIn), written so that areaIn = 0 is allowed
    const float riverGrowth = log((dx + sqrt((dx * dx) + areaIn)) / (headM + sqrt((headM * headM) + areaIn)));
    const float riverTime = riverGrowth + (headM / sqrt(areaIn + (headM * headM)));
    // One width at every cell size. A width that followed the distance between streams made large cells cut faster (T25).
    const float laneM = headM;
    const float laneIn = areaIn * laneM / dx;
    const float laneStart = sqrt(laneIn + (laneM * headM));
    const float laneTime = (2.0 * (sqrt(laneIn + (laneM * dx)) - laneStart) / laneM) + (headM / laneStart);
    return dx / lerp(riverTime, laneTime, beside);
}

internal bool IsUnderLake(uint idx)
{
    // A hollow no deeper than the silt of one step is a dam that the river dropped itself, and it cuts through.
    return (LakeStateIn[idx] > 0.5) && (LakeStateIn[idx] < 2.5) && (WaterHIn[idx] > TotalHIn[idx] + SiltDropRW[idx]);
}

[shader("compute")]
[numthreads(16, 8, 1)]
void ErosionStreamPowerTileCS(uint3 group_id : SV_GroupID, uint3 local_tid : SV_GroupThreadID)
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
    const float inv255 = 1.0 / 255.0;

    float hCur[4];
    float h0[4];
    float rate[4];
    float soilHead[4];
    float referenceCut[4];
    uint2 mfd[4];

    [unroll]
    for (int r = 0; r < 4; ++r)
    {
        const int gy = yBase + r;
        soilHead[r] = 0.0;
        referenceCut[r] = 0.0;

        if (gx < 0 || gy < 0 || gx >= w || gy >= h)
        {
            hCur[r] = 0.0;
            h0[r] = 0.0;
            rate[r] = 0.0;
            mfd[r] = uint2(0u, 0u);
        }
        else
        {
            const uint idx = CellIndex(uint(gx), uint(gy), Uniforms.Width);
            const bool fixedCell = IsOceanCell(OceanBaseIn[idx]) || IsBorderCell(uint(gx), uint(gy), Uniforms.Width, Uniforms.Height);
            h0[r] = TotalHIn[idx];
            hCur[r] = ScalarSrcIn[idx];

            // No river current under standing water: a lake cell (host lake state, below its surface) does not incise.
            if (fixedCell || IsUnderLake(idx))
            {
                rate[r] = 0.0;
                mfd[r] = uint2(0u, 0u);
            }
            else
            {
                const float area = max(DrainAreaIn[idx], 0.0);
                const float kEff = RockPropsIn[idx].x;
                const float channel = ChannelHeadWeight(uint(gx), uint(gy), idx, area);
                rate[r] = (area > 0.0)
                    ? (channel * kEff * pow(StreamAreaRoot(uint(gx), uint(gy), idx, area), 2.0 * Uniforms.StreamM) * Uniforms.DtYr * Uniforms.InvDxM * inv255)
                    : 0.0;
                referenceCut[r] = channel * kEff * Uniforms.DtYr * k_ReferenceSteepnessM;
                soilHead[r] = max(SedimentSrcIn[idx], 0.0) * (1.0 - (1.0 / Uniforms.SedimentKFactor));
                mfd[r] = MfdWeightsIn[idx];
            }
        }
    }

    const float haloTop = (halfY == 0u) ? LoadStreamHeight(gx, yBase - 1, w, h) : 0.0;
    const float haloBot = (halfY == 1u) ? LoadStreamHeight(gx, yBase + 4, w, h) : 0.0;
    float haloL[6];
    float haloR[6];

    [unroll]
    for (int k = 0; k < 6; ++k)
    {
        haloL[k] = (lx == 0u) ? LoadStreamHeight(gx - 1, yBase + k - 1, w, h) : 0.0;
        haloR[k] = (lx == 15u) ? LoadStreamHeight(gx + 1, yBase + k - 1, w, h) : 0.0;
    }

    const uint iters = max(Uniforms.StreamLdsIters, 1u);

    for (uint iter = 0u; iter < iters; ++iter)
    {
        const float seamOut = (halfY == 0u) ? hCur[3] : hCur[0];
        const float seamIn = WaveReadLaneAt(seamOut, otherHalf);

        float c[6];
        c[0] = (halfY == 0u) ? haloTop : seamIn;
        c[1] = hCur[0];
        c[2] = hCur[1];
        c[3] = hCur[2];
        c[4] = hCur[3];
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
            const float rt = rate[r];

            if (rt > 0.0)
            {
                const int k = r + 1;
                const float hSelf = hCur[r];
                const float rtDiag = rt * k_InvSqrt2;
                const uint lo = mfd[r].x;
                const uint hi = mfd[r].y;
                float num = 0.0;
                float den = 0.0;

                AccumStreamNbr(hSelf, rg[k],     (lo >>  0u) & 0xFFu, rt,     num, den);
                AccumStreamNbr(hSelf, rg[k - 1], (lo >>  8u) & 0xFFu, rtDiag, num, den);
                AccumStreamNbr(hSelf, c[k - 1],  (lo >> 16u) & 0xFFu, rt,     num, den);
                AccumStreamNbr(hSelf, l[k - 1],  (lo >> 24u) & 0xFFu, rtDiag, num, den);
                AccumStreamNbr(hSelf, l[k],      (hi >>  0u) & 0xFFu, rt,     num, den);
                AccumStreamNbr(hSelf, l[k + 1],  (hi >>  8u) & 0xFFu, rtDiag, num, den);
                AccumStreamNbr(hSelf, c[k + 1],  (hi >> 16u) & 0xFFu, rt,     num, den);
                AccumStreamNbr(hSelf, rg[k + 1], (hi >> 24u) & 0xFFu, rtDiag, num, den);

                // Soil of thickness s takes the time of s / SedimentKFactor of rock (README, "Fluvial
                // Incision, S1 Sediment, Hillslopes, and Coasts").
                const float soilFactor = Uniforms.SedimentKFactor;

                if (Uniforms.StreamN > 1.0)
                {
                    const float inSoil = NewtonStreamStep(hSelf, h0[r], num, den, referenceCut[r], soilFactor);
                    const float intoRock = NewtonStreamStep(hSelf, h0[r] - soilHead[r], num, den, referenceCut[r], 1.0);
                    hCur[r] = min(h0[r], max(inSoil, intoRock));
                }
                else
                {
                    const float cutInSoil = (h0[r] + (soilFactor * num)) / (1.0 + (soilFactor * den));
                    const float cutIntoRock = ((h0[r] - soilHead[r]) + num) / (1.0 + den);
                    hCur[r] = min(h0[r], max(cutInSoil, cutIntoRock));
                }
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
                ScalarDstRW[CellIndex(uint(gx), uint(gy), Uniforms.Width)] = hCur[r];
            }
        }
    }
}

// The lowest ground (bed + sediment) that a cell sends water to, or own_ground when it sends none. A river cannot cut its
// bed below that. The solve works on the surface with ice, and the ice refills a cut, so under ice nothing else stops it.
internal float LowestReceiverGround(uint x, uint y, float own_ground)
{
    const uint2 weights = MfdWeightsIn[CellIndex(x, y, Uniforms.Width)];
    float lowest = own_ground;
    bool found = false;

    [unroll]
    for (int k = 0; k < 8; ++k)
    {
        if (UnpackMfdByte(weights, uint(k)) != 0u)
        {
            const uint next = CellIndex(uint(int(x) + k_D8Offset[k].x), uint(int(y) + k_D8Offset[k].y), Uniforms.Width);
            const float ground = BedrockSrcIn[next] + SedimentSrcIn[next];
            lowest = found ? min(lowest, ground) : ground;
            found = true;
        }
    }

    return lowest;
}

// Applies the solved implicit stream-power incision dh = max(0, TotalHIn - ScalarSrcIn):
// strips Sediment first, then erodes Bedrock and accumulates WearH. Deposition is ErosionSedDepositCS (S1).
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionStreamPowerApplyCS(uint3 tid : SV_DispatchThreadID)
{
    const uint x = tid.x;
    const uint y = tid.y;

    if (x >= Uniforms.Width || y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = CellIndex(x, y, Uniforms.Width);
    float bed = BedrockSrcIn[idx];
    float sed = SedimentSrcIn[idx];
    float wear = WearHRW[idx];
    const float ice = IceHIn[idx];
    float appliedCut = 0.0;
    float rockCut = 0.0;

    if (!IsOceanCell(OceanBaseIn[idx]) && !IsBorderCell(x, y, Uniforms.Width, Uniforms.Height))
    {
        const float hTot = TotalHIn[idx];
        const float landFloor = 0.5 + CurrentSeaLevelM();

        if (hTot > landFloor)
        {
            const float targetH = max(landFloor, ScalarSrcIn[idx]);

            // Fluvial incision stays active under ice, so glaciers do not shield the bed on thin upland ice.
            // Clamp against ground height (bed + sed) so ice thickness never pushes fluvial cuts below sea level.
            const float cutFloor = (ice > 0.0) ? max(landFloor, LowestReceiverGround(x, y, bed + sed)) : landFloor;
            const float maxGroundCut = max(0.0, (bed + sed) - cutFloor);
            const float dh = min(max(0.0, hTot - targetH), maxGroundCut);
            appliedCut = dh;
            const float sedCut = min(sed, dh);
            sed -= sedCut;
            const float bedCut = dh - sedCut;
            bed -= bedCut;
            wear += bedCut;
            rockCut = bedCut;
        }
    }

    BedrockDstRW[idx] = bed;
    SedimentDstRW[idx] = sed;
    WearHRW[idx] = wear;
    FluvialCutRW[idx] = appliedCut;
    // The deposit pass of this step reads it, then puts its own check value there.
    TransportDistRW[idx] = rockCut;
    TotalHRW[idx] = bed + sed + ice;
}

internal float DiffuseNeighbourH(uint idxN, uint xN, uint yN, float hC, float sea)
{
    if (IsBorderCell(xN, yN, Uniforms.Width, Uniforms.Height))
    {
        return hC;
    }

    return IsOceanCell(OceanBaseIn[idxN]) ? min(hC, sea) : SourceGroundH(idxN);
}

// A height for the tangential part of a face gradient. A border or ocean cell gives the face mean (capped at the sea),
// so the two cells of the face compute the same gradient and the flux stays conservative.
internal float TangentH(uint xN, uint yN, float face_mean, float sea)
{
    const uint idxN = CellIndex(xN, yN, Uniforms.Width);

    if (IsBorderCell(xN, yN, Uniforms.Width, Uniforms.Height))
    {
        return face_mean;
    }

    return IsOceanCell(OceanBaseIn[idxN]) ? min(face_mean, sea) : SourceGroundH(idxN);
}

// Roering et al. 1999 factor 1 / (1 - (S / S_c)^2) for one face. normal_dh is the height step across the face,
// tangent_dh the mean step along it over two cells. r is capped at k_RoeringMaxR (the host substep bound uses the same
// value): steeper faces take a linear flux at 10.3 D, and the talus pass moves what is steeper than S_c.
static const float k_RoeringMaxR = 0.95;

// value + delta with stochastic rounding. A change far below one ulp of a large height rounds to no change: a tiny loss
// from tall bedrock or thick sediment vanished while the matching gain landed exactly in a thin layer, and with many
// diffuse substeps that made mass (+1.4e6 m3 per step at 156 m cells, D = 1). A small change is applied in whole ulps,
// the last one with probability equal to the remainder, so the rounding has no bias. A change of 64 ulps or more uses
// plain rounding (its relative bias is small, and its noise is lower). The hash mixes the cell index, the step, the
// value, the change, a salt and the substep. The substep must be in it: where a cell and its neighbours all move less
// than an ulp, nothing changes from one substep to the next, so without it the cell drew the same number every time and
// stayed stuck. Tall ground lost too little that way, and the thin sediment beside it still gained.
internal float AddUnbiased(float value, float delta, uint idx, float salt, uint substep)
{
    const float mag = abs(delta);
    const float ulp = asfloat(asuint(abs(value)) + 1u) - abs(value);
    // Near zero the ulp is denormal (flushed to 0 on the GPU).
    if ((mag <= 0.0) || (mag >= ulp * 64.0))
    {
        return value + delta;
    }
    const float steps = mag / ulp;
    const float whole = floor(steps);
    uint h = (idx * 747796405u) ^ (asuint(value) * 2891336453u) ^ (asuint(salt) * 1103515245u)
           ^ (asuint(delta) * 2246822519u) ^ (((StepStateIn[0] * 4096u) + substep) * 3266489917u);
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    h = h * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    const float u = float(h >> 8u) * (1.0 / 16777216.0);
    const float n = whole + ((u < (steps - whole)) ? 1.0 : 0.0);
    return value + (sign(delta) * n * ulp);
}

internal float RoeringFactor(float normal_dh, float tangent_dh, float sc)
{
    const float slope = sqrt((normal_dh * normal_dh) + (tangent_dh * tangent_dh)) * Uniforms.InvDxM;
    const float r = min(slope / max(sc, 1.0e-3), k_RoeringMaxR);
    return 1.0 / (1.0 - (r * r));
}

// Fresh soil forms more slowly under soil that is there already (m).
static const float k_SoilDepthM = 0.5;

// The rise that one face gives this cell, when creep moves only soil. The higher cell has its sediment and the rock that turns into
// soil in this substep. The soil flows as one arrow down the slope, and the arrow is at most a quarter of what the cell has: a face takes
// the part of the arrow that points through it. A limit for each face alone does not know the direction, and it wore cones into crosses.
// step_m and along_m: the height differences across the face and along it.
internal float SoilFluxM(float wanted_m, float step_m, float along_m, uint idx, uint idx_nbr)
{
    const uint donor = (wanted_m > 0.0) ? idx_nbr : idx;
    const float sediment = SedimentSrcIn[donor];
    const float rockRate = RockPropsIn[donor].y / max(Uniforms.BaseDiffusivity, 1.0e-9);
    const float fresh = Uniforms.SoilRateMYr * Uniforms.DiffuseDtYr * rockRate * exp(-sediment / k_SoilDepthM);
    const float throughFace = abs(step_m) / max(sqrt((step_m * step_m) + (along_m * along_m)), 1.0e-6);
    const float most = 0.25 * (sediment + fresh) * throughFace;
    return clamp(wanted_m, -most, most);
}

// Books a rise into sediment. A loss takes the sediment first, then rock.
internal void ApplyCreep(float dh, uint idx, uint substep, inout float bed, inout float sed, inout float wear)
{
    if (dh >= 0.0)
    {
        sed = AddUnbiased(sed, dh, idx, bed, substep);
    }
    else
    {
        const float loss = -dh;
        const float sedLoss = min(sed, loss);
        const float sedBefore = sed;
        sed = (sedLoss >= sed) ? 0.0 : AddUnbiased(sed, -sedLoss, idx, bed, substep);
        const float bedLoss = loss - sedLoss;
        const float bedBefore = bed;
        bed = AddUnbiased(bed, -bedLoss, idx, sedBefore, substep);
        wear += bedBefore - bed;
    }
}

// Explicit 2D hillslope diffusion (CFL-clamped) using per-layer diffusivity from RockProps.y.
// Diffusion lowers convex crests (stripping sediment first, then bedrock) and fills concave hollows (into sediment).
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionDiffuseCS(uint3 tid : SV_DispatchThreadID, uniform uint substep)
{
    const uint x = tid.x;
    const uint y = tid.y;

    if (x >= Uniforms.Width || y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = CellIndex(x, y, Uniforms.Width);
    float bed = BedrockSrcIn[idx];
    float sed = SedimentSrcIn[idx];
    float wear = WearHRW[idx];
    const float ice = IceHIn[idx];

    if (!IsOceanCell(OceanBaseIn[idx]) && !IsBorderCell(x, y, Uniforms.Width, Uniforms.Height))
    {
        const float hC = bed + sed;
        const float sea = CurrentSeaLevelM();
        const uint idxL = CellIndex(x - 1u, y, Uniforms.Width);
        const uint idxR = CellIndex(x + 1u, y, Uniforms.Width);
        const uint idxD = CellIndex(x, y - 1u, Uniforms.Width);
        const uint idxU = CellIndex(x, y + 1u, Uniforms.Width);
        // Zero flux across the patch border: border cells never uplift or erode, so as fixed walls they fed mass into
        // the interior every step. Ocean neighbours stay sinks at sea level.
        const float hL = DiffuseNeighbourH(idxL, x - 1u, y, hC, sea);
        const float hR = DiffuseNeighbourH(idxR, x + 1u, y, hC, sea);
        const float hD = DiffuseNeighbourH(idxD, x, y - 1u, hC, sea);
        const float hU = DiffuseNeighbourH(idxU, x, y + 1u, hC, sea);

        // Flux form with face diffusivities: the flux from i to j uses 0.5 (D_i + D_j), so the two cells see the same
        // flux and no mass leaks where D changes (strata, frost). With the cell's own D only, a contact lost or made
        // (D_i - D_j)(h_j - h_i) each step.
        const float dSelf = RockPropsIn[idx].y;
        const float dFaceL = 0.5 * (dSelf + RockPropsIn[idxL].y);
        const float dFaceR = 0.5 * (dSelf + RockPropsIn[idxR].y);
        const float dFaceD = 0.5 * (dSelf + RockPropsIn[idxD].y);
        const float dFaceU = 0.5 * (dSelf + RockPropsIn[idxU].y);
        // Nonlinear creep (Roering et al. 1999): q = D S / (1 - (S / S_c)^2). S_c of a face is the lower talus tangent
        // of its two cells. The tangential step uses the four diagonal cells.
        const float scSelf = RockPropsIn[idx].z;
        const float hUL = TangentH(x - 1u, y + 1u, 0.5 * (hC + hU), sea);
        const float hUR = TangentH(x + 1u, y + 1u, 0.5 * (hC + hU), sea);
        const float hDL = TangentH(x - 1u, y - 1u, 0.5 * (hC + hD), sea);
        const float hDR = TangentH(x + 1u, y - 1u, 0.5 * (hC + hD), sea);
        const float hLTu = TangentH(x - 1u, y, 0.5 * (hC + hU), sea);
        const float hRTu = TangentH(x + 1u, y, 0.5 * (hC + hU), sea);
        const float hLTd = TangentH(x - 1u, y, 0.5 * (hC + hD), sea);
        const float hRTd = TangentH(x + 1u, y, 0.5 * (hC + hD), sea);
        const float hULr = TangentH(x - 1u, y + 1u, 0.5 * (hC + hL), sea);
        const float hDLr = TangentH(x - 1u, y - 1u, 0.5 * (hC + hL), sea);
        const float hURr = TangentH(x + 1u, y + 1u, 0.5 * (hC + hR), sea);
        const float hDRr = TangentH(x + 1u, y - 1u, 0.5 * (hC + hR), sea);
        const float hUTl = TangentH(x, y + 1u, 0.5 * (hC + hL), sea);
        const float hDTl = TangentH(x, y - 1u, 0.5 * (hC + hL), sea);
        const float hUTr = TangentH(x, y + 1u, 0.5 * (hC + hR), sea);
        const float hDTr = TangentH(x, y - 1u, 0.5 * (hC + hR), sea);
        const float fL = RoeringFactor(hL - hC, 0.25 * ((hUTl - hDTl) + (hULr - hDLr)), min(scSelf, RockPropsIn[idxL].z));
        const float fR = RoeringFactor(hR - hC, 0.25 * ((hUTr - hDTr) + (hURr - hDRr)), min(scSelf, RockPropsIn[idxR].z));
        const float fD = RoeringFactor(hD - hC, 0.25 * ((hRTd - hLTd) + (hDR - hDL)), min(scSelf, RockPropsIn[idxD].z));
        const float fU = RoeringFactor(hU - hC, 0.25 * ((hRTu - hLTu) + (hUR - hUL)), min(scSelf, RockPropsIn[idxU].z));
        const float dtOverDx2 = Uniforms.DiffuseDtYr * Uniforms.InvDxM * Uniforms.InvDxM;
        // The clamp is per face: 0.20 keeps the explicit step stable (below 0.25) on every face. A clamped face moves
        // less than the law asks; the talus pass then moves the rest.
        const float cL = min(dFaceL * fL * dtOverDx2, 0.20);
        const float cR = min(dFaceR * fR * dtOverDx2, 0.20);
        const float cD = min(dFaceD * fD * dtOverDx2, 0.20);
        const float cU = min(dFaceU * fU * dtOverDx2, 0.20);
        // Two whole paths: one shared formula rounds differently on the GPU, and old runs must keep their bits.
        if (Uniforms.SoilRateMYr > 0.0)
        {
            const float alongL = 0.25 * ((hUTl - hDTl) + (hULr - hDLr));
            const float alongR = 0.25 * ((hUTr - hDTr) + (hURr - hDRr));
            const float alongD = 0.25 * ((hRTd - hLTd) + (hDR - hDL));
            const float alongU = 0.25 * ((hRTu - hLTu) + (hUR - hUL));
            const float dh = SoilFluxM(cL * (hL - hC), hL - hC, alongL, idx, idxL) + SoilFluxM(cR * (hR - hC), hR - hC, alongR, idx, idxR)
                + SoilFluxM(cD * (hD - hC), hD - hC, alongD, idx, idxD) + SoilFluxM(cU * (hU - hC), hU - hC, alongU, idx, idxU);
            ApplyCreep(dh, idx, substep, bed, sed, wear);
        }
        else
        {
            const float dh = (cL * (hL - hC)) + (cR * (hR - hC)) + (cD * (hD - hC)) + (cU * (hU - hC));
            ApplyCreep(dh, idx, substep, bed, sed, wear);
        }
    }

    BedrockDstRW[idx] = bed;
    SedimentDstRW[idx] = sed;
    WearHRW[idx] = wear;
    TotalHRW[idx] = bed + sed + ice;
}

// S1 deposition (Yuan et al. 2019): D a = (Qs_in + E a) G a / (Q + G a), with Qs_in gathered from the stored flux of
// the upstream cells. D is never negative. A conservative form, D a = Qs_in + E a - Qs_out, closes the mass exactly but
// goes negative wherever the gather lags (a route that changed this step), and on cand1 that dug holes hundreds of km
// deep. The convergence check: TransportDistRW holds |Qs_out - (Qs_in + E a) keep| (m3/yr) of the last step; the host
// reports it against Qs at the end of the run.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionSedDepositCS(uint3 tid : SV_DispatchThreadID)
{
    const uint x = tid.x;
    const uint y = tid.y;

    if (x >= Uniforms.Width || y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = CellIndex(x, y, Uniforms.Width);
    float bed = BedrockSrcIn[idx];
    float sed = SedimentSrcIn[idx];
    float wear = WearHRW[idx];
    const float ice = IceHIn[idx];
    float residual = 0.0;
    float dropped = 0.0;

    if (!IsOceanCell(OceanBaseIn[idx]) && !IsBorderCell(x, y, Uniforms.Width, Uniforms.Height))
    {
        const uint2 inW = GatherIncomingMfdWeights(int(x), int(y), int(Uniforms.Width), int(Uniforms.Height));
        float qsIn = 0.0;

        [unroll]
        for (int k = 0; k < 8; ++k)
        {
            const uint wByte = (k < 4) ? ((inW.x >> (uint(k) * 8u)) & 0xFFu) : ((inW.y >> (uint(k - 4) * 8u)) & 0xFFu);

            if (wByte != 0u)
            {
                const uint nIdx = CellIndex(uint(int(x) + k_D8Offset[k].x), uint(int(y) + k_D8Offset[k].y), Uniforms.Width);
                qsIn += float(wByte) * SedFluxIn[nIdx];
            }
        }

        qsIn *= (1.0 / 255.0);
        const float supply = qsIn + SedSourceM3Yr(idx);
        const float outflow = SedOutflowM3Yr(idx, supply, bed + sed + ice);
        const float basin = supply * BasinKeepShare(idx);
        const float deposit = (supply - basin - outflow) * Uniforms.DtYr / Uniforms.CellAreaM2;
        // A river that cuts more than it drops leaves bare rock. With the full cut and the full deposit booked apart, each
        // step turned rock into loose sediment, which erodes at SedimentKFactor times K, so rock strength hardly counted.
        const float refill = clamp(min(TransportDistRW[idx], FluvialCutIn[idx]), 0.0, max(deposit, 0.0));
        bed += refill;
        wear -= refill;
        sed += deposit - refill;
        LakeSedRW[idx] += basin * Uniforms.DtYr / Uniforms.CellAreaM2;
        dropped = max(deposit, 0.0);
        residual = abs(SedFluxIn[idx] - outflow);
    }

    TransportDistRW[idx] = residual;
    SiltDropRW[idx] = dropped;

    BedrockDstRW[idx] = bed;
    SedimentDstRW[idx] = sed;
    WearHRW[idx] = wear;
    TotalHRW[idx] = bed + sed + ice;
}
