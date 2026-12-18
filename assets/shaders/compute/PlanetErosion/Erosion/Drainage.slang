implementing ErosionPatch;

// 16x16 workgroup with 1-cell halo (18x18 = 324 cells) in LDS.
// Each dispatch advances monotone Planchon-Darboux depression filling by FillLdsIters hops
// with zero DRAM traffic between LDS iterations.
groupshared float s_WaterA[324];
groupshared float s_WaterB[324];
groupshared float s_Ground[324];
groupshared uint  s_Pinned[324];

[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionFillTileCS(uint3 group_id : SV_GroupID, uint3 local_tid : SV_GroupThreadID, uint linear_id : SV_GroupIndex)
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
            s_Ground[slot] = 1.0e30;
            s_WaterA[slot] = 1.0e30;
            s_Pinned[slot] = 1u;
        }
        else
        {
            const uint idx = CellIndex(uint(gx), uint(gy), Uniforms.Width);
            const float g = TotalHIn[idx];
            const bool pinned = IsOceanCell(OceanBaseIn[idx]) || IsBorderCell(uint(gx), uint(gy), Uniforms.Width, Uniforms.Height);
            const float water = pinned ? g : max(g, ScalarSrcIn[idx]);
            s_Ground[slot] = g;
            s_WaterA[slot] = water;
            s_Pinned[slot] = pinned ? 1u : 0u;
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const uint lx = local_tid.x + 1u;
    const uint ly = local_tid.y + 1u;
    const uint selfSlot = (ly * 18u) + lx;
    const float eps = Uniforms.FillEpsM;
    const uint iters = max(Uniforms.FillLdsIters, 1u);

    for (uint iter = 0u; iter < iters; ++iter)
    {
        const bool readA = (iter & 1u) == 0u;
        float val;

        if (s_Pinned[selfSlot] != 0u)
        {
            val = s_Ground[selfSlot];
        }
        else
        {
            float minNbr = 1.0e30;

            [unroll]
            for (int k = 0; k < 8; ++k)
            {
                const uint nSlot = uint((int(ly) + k_D8Offset[k].y) * 18 + (int(lx) + k_D8Offset[k].x));
                const float nVal = readA ? s_WaterA[nSlot] : s_WaterB[nSlot];
                const float stepEps = eps * k_D8DistScale[k];
                minNbr = min(minNbr, nVal + stepEps);
            }

            const float curVal = readA ? s_WaterA[selfSlot] : s_WaterB[selfSlot];
            val = max(s_Ground[selfSlot], min(curVal, minNbr));
        }

        if (readA)
        {
            s_WaterB[selfSlot] = val;
        }
        else
        {
            s_WaterA[selfSlot] = val;
        }

        GroupMemoryBarrierWithGroupSync();
    }

    const uint gx = group_id.x * 16u + local_tid.x;
    const uint gy = group_id.y * 16u + local_tid.y;

    if (gx < Uniforms.Width && gy < Uniforms.Height)
    {
        const uint idx = CellIndex(gx, gy, Uniforms.Width);
        const bool finalInB = (iters & 1u) == 1u;
        ScalarDstRW[idx] = finalInB ? s_WaterB[selfSlot] : s_WaterA[selfSlot];
    }
}

// Computes D8 steepest descent (ReceiverRW) and MFD flow weights (MfdWeightsRW, packed 8x uint8)
// on the depression-filled surface WaterHIn. When MfdExponent <= 0, writes 255 to the D8 receiver.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionReceiverCS(uint3 tid : SV_DispatchThreadID)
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
    const bool useMfd = Uniforms.MfdExponent > 0.0;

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
                const float wk = pow(slope, Uniforms.MfdExponent);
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

// 16x16 LDS tile Block-Jacobi gather drainage area over MFD/D8 weights (zero atomics, warm-started).
groupshared float s_AreaA[324];
groupshared float s_AreaB[324];
groupshared float s_LocalA[324];
groupshared uint2 s_Mfd[324];

[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionAreaJacobiTileCS(uint3 group_id : SV_GroupID, uint3 local_tid : SV_GroupThreadID, uint linear_id : SV_GroupIndex)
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
        }
        else
        {
            const uint idx = CellIndex(uint(gx), uint(gy), Uniforms.Width);
            const bool ocean = IsOceanCell(OceanBaseIn[idx]);
            const float a = ocean ? 0.0 : ScalarSrcIn[idx];
            const float localA = ocean ? 0.0 : ((Uniforms.CellAreaM2 * PrecipIn[idx] * Uniforms.PrecipScale) + EdgeInflowIn[idx]);
            s_AreaA[slot] = a;
            s_AreaB[slot] = a;
            s_LocalA[slot] = localA;
            s_Mfd[slot] = MfdWeightsIn[idx];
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
        float sum = s_LocalA[selfSlot];

        if (inBounds && sum > 0.0)
        {
            [unroll]
            for (int k = 0; k < 8; ++k)
            {
                const uint nSlot = uint((int(ly) + k_D8Offset[k].y) * 18 + (int(lx) + k_D8Offset[k].x));
                const uint oppDir = uint((k + 4) & 7);
                const uint wByte = UnpackMfdByte(s_Mfd[nSlot], oppDir);

                if (wByte != 0u)
                {
                    const float wFrac = float(wByte) * (1.0 / 255.0);
                    sum += wFrac * (readA ? s_AreaA[nSlot] : s_AreaB[nSlot]);
                }
            }
        }

        if (readA)
        {
            s_AreaB[selfSlot] = sum;
        }
        else
        {
            s_AreaA[selfSlot] = sum;
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (inBounds)
    {
        const uint idx = CellIndex(gx, gy, Uniforms.Width);
        const bool finalInB = (iters & 1u) == 1u;
        ScalarDstRW[idx] = finalInB ? s_AreaB[selfSlot] : s_AreaA[selfSlot];
    }
}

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
