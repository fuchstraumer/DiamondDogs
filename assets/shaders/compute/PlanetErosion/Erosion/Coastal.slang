implementing ErosionPatch;

// Wind-driven coastal wave erosion, oblique longshore beach drift, and low-slope alluvial fan spreading.
// Runs in pairs (2x AddIterated) after Talus so BedrockH/SedimentH ping-pong A -> B -> A.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionCoastalCS(uint3 tid : SV_DispatchThreadID)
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
        const float sea = Uniforms.SeaLevelOffsetM;
        const float hSelf = bed + sed + ice;
        const float relH = hSelf - sea;
        const float strength = Uniforms.CoastalStrength;

        const float2 windRaw = float2(Uniforms.WindX, Uniforms.WindY);
        const float windLen = length(windRaw);
        const float2 windDir = (windLen > 1.0e-4) ? (windRaw / windLen) : float2(0.0, 0.0);

        int seaNbrs = 0;
        int landNbrs = 0;
        float2 seaVec = float2(0.0, 0.0);
        float beachSumH = 0.0;
        float beachSumW = 0.0;
        float sedNbrSum = 0.0;
        float sedNbrW = 0.0;
        float maxSlope = 0.0;

        [unroll]
        for (int k = 0; k < 8; ++k)
        {
            const int nx = int(x) + k_D8Offset[k].x;
            const int ny = int(y) + k_D8Offset[k].y;

            if (nx < 0 || ny < 0 || nx >= int(Uniforms.Width) || ny >= int(Uniforms.Height))
            {
                continue;
            }

            const uint nIdx = CellIndex(uint(nx), uint(ny), Uniforms.Width);
            const bool nbrPinnedOcean = IsOceanCell(OceanBaseIn[nIdx]);
            const float hNbr = nbrPinnedOcean ? min(sea, hSelf) : SourceTotalH(nIdx);
            const float relNbr = hNbr - sea;
            const float2 dirK = normalize(float2(float(k_D8Offset[k].x), float(k_D8Offset[k].y)));

            if (nbrPinnedOcean || relNbr <= 0.0)
            {
                ++seaNbrs;
                seaVec += dirK;
            }
            else
            {
                ++landNbrs;
            }

            if (!nbrPinnedOcean)
            {
                const float distM = Uniforms.DxM * k_D8DistScale[k];
                maxSlope = max(maxSlope, abs(hNbr - hSelf) / distM);

                // Longshore beach smoothing only exchanges between real unpinned coastal/surf cells
                // (never lifting deep shelf edges toward pinned sea = 0).
                if (relNbr > -35.0 && relNbr < 90.0)
                {
                    const float upwindBias = (windLen > 1.0e-4) ? (1.0 + 0.75 * max(0.0, dot(-dirK, windDir))) : 1.0;
                    const float w = upwindBias * k_D8InvDistScale[k];
                    beachSumH += w * hNbr;
                    beachSumW += w;
                }

                // Cardinal neighbors for low-slope alluvial fan & coastal plain spreading.
                if ((k & 1) == 0)
                {
                    sedNbrSum += SedimentSrcIn[nIdx];
                    sedNbrW += 1.0;
                }
            }
        }

        float dhTotal = 0.0;

        // 1. Directional wave headland attack: quadratic in coastal exposure so skinny protruding
        // fingers (seaNbrs >= 4) blunt back into sea cliffs and wave-cut platforms.
        if (seaNbrs >= 2 && relH > 1.0 && relH < 420.0)
        {
            const float exposure = float(seaNbrs) * 0.125;
            const float seaLen = length(seaVec);
            const float2 shoreOut = (seaLen > 1.0e-4) ? (seaVec / seaLen) : float2(0.0, 0.0);
            const float windFactor = (windLen > 1.0e-4)
                ? (0.35 + 1.25 * saturate(dot(shoreOut, -windDir)))
                : 1.0;
            const float heightWeight = 1.0 - smoothstep(25.0, 420.0, relH);
            const float rockRel = clamp(RockPropsIn[idx].x / max(Uniforms.BaseK, 1.0e-9), 0.30, 3.0);
            const float cut = min(
                relH - 1.0,
                strength * 0.0045 * exposure * exposure * windFactor * heightWeight * rockRel * Uniforms.DtYr * 0.5);
            dhTotal -= cut;
        }

        // 2. Longshore beach & cove filling: smooths the actual shoreline band (-30 m .. +75 m)
        // where land and shallow water meet, building curved pocket beaches and gentle aprons.
        const bool nearShore = (seaNbrs > 0 && landNbrs > 0) || (relH > -20.0 && relH < 35.0 && (seaNbrs > 0 || landNbrs >= 4));

        if (beachSumW > 0.0 && nearShore && relH > -30.0 && relH < 75.0)
        {
            const float avgBeachH = beachSumH / beachSumW;
            const float bandWeight = 1.0 - smoothstep(18.0, 75.0, abs(relH));
            const float littoralRate = min(0.22, 0.10 * strength) * bandWeight;
            dhTotal += littoralRate * (avgBeachH - hSelf);
        }

        // 3. Low-slope alluvial fan & beach apron spreading (gated to gentle slopes < 8 deg so
        // alpine ridges stay razor-sharp while river mouths and valley floors fan out cleanly).
        float dSedFan = 0.0;

        if (sedNbrW > 0.0 && maxSlope < 0.14 && relH > -25.0 && (sed > 0.2 || sedNbrSum > 0.8))
        {
            const float avgSed = sedNbrSum / sedNbrW;
            const float slopeWeight = 1.0 - smoothstep(0.03, 0.14, maxSlope);
            const float fanRate = min(0.16, 0.10 * strength) * slopeWeight;
            dSedFan = clamp(fanRate * (avgSed - sed), -sed, 12.0);
        }

        float totalDelta = dhTotal + dSedFan;

        if (Uniforms.MaxDevM > 0.0)
        {
            const float minH = CoarseRefHIn[idx] - Uniforms.MaxDevM;
            const float maxH = CoarseRefHIn[idx] + Uniforms.MaxDevM;
            const float clampedH = clamp(hSelf + totalDelta, minH, maxH);
            totalDelta = clampedH - hSelf;
        }

        if (totalDelta >= 0.0)
        {
            sed += totalDelta;
        }
        else
        {
            const float loss = -totalDelta;
            const float sedLoss = min(sed, loss);
            sed -= sedLoss;
            const float bedLoss = loss - sedLoss;
            bed -= bedLoss;
            wear += bedLoss;
        }
    }

    BedrockDstRW[idx] = bed;
    SedimentDstRW[idx] = sed;
    WearHRW[idx] = wear;
    TotalHRW[idx] = bed + sed + ice;
}
