implementing ErosionPatch;

// Wind-driven coastal wave erosion, conservative longshore beach smoothing, and low-slope alluvial fan spreading.
// Runs in pairs (2x AddIterated) after Talus so BedrockH/SedimentH ping-pong A -> B -> A.
// Longshore beach smoothing and alluvial fan spreading use symmetric pairwise face fluxes between interior unpinned
// cells (F_ij = -F_ji) so they conserve bedrock + sediment to floating-point round-off.

internal float CoastalBeachWeight(float rel_h, float strength)
{
    if (rel_h <= -30.0 || rel_h >= 75.0)
    {
        return 0.0;
    }

    const float bandWeight = 1.0 - smoothstep(18.0, 75.0, abs(rel_h));
    return min(0.22, 0.10 * strength) * bandWeight;
}

internal float CoastalCellMaxSlope(int x, int y, float h_self, float sea)
{
    float maxSlope = 0.0;

    [unroll]
    for (int k = 0; k < 8; ++k)
    {
        const int nx = x + k_D8Offset[k].x;
        const int ny = y + k_D8Offset[k].y;

        if (nx < 0 || ny < 0 || nx >= int(Uniforms.Width) || ny >= int(Uniforms.Height))
        {
            continue;
        }

        const uint nIdx = CellIndex(uint(nx), uint(ny), Uniforms.Width);

        if (!IsOceanCell(OceanBaseIn[nIdx]))
        {
            const float hNbr = SourceTotalH(nIdx);
            const float distM = Uniforms.DxM * k_D8DistScale[k];
            maxSlope = max(maxSlope, abs(hNbr - h_self) / distM);
        }
    }

    return maxSlope;
}

internal float CoastalFanWeight(int x, int y, float h_self, float sea, float strength)
{
    const float relH = h_self - sea;

    if (relH <= -25.0)
    {
        return 0.0;
    }

    const float maxSlope = CoastalCellMaxSlope(x, y, h_self, sea);

    if (maxSlope >= 0.14)
    {
        return 0.0;
    }

    const float slopeWeight = 1.0 - smoothstep(0.03, 0.14, maxSlope);
    return min(0.16, 0.10 * strength) * slopeWeight;
}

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
        const float sea = CurrentSeaLevelM();
        const float hSelf = bed + sed + ice;
        const float relH = hSelf - sea;
        const float strength = Uniforms.CoastalStrength;

        const float2 windRaw = float2(Uniforms.WindX, Uniforms.WindY);
        const float windLen = length(windRaw);
        const float2 windDir = (windLen > 1.0e-4) ? (windRaw / windLen) : float2(0.0, 0.0);

        const float selfBeachW = CoastalBeachWeight(relH, strength);
        const float selfFanW = CoastalFanWeight(int(x), int(y), hSelf, sea, strength);

        int seaNbrs = 0;
        int pinnedSeaNbrs = 0;
        float2 seaVec = float2(0.0, 0.0);
        float dhBeach = 0.0;
        float dSedFan = 0.0;

        // Sum of k_D8InvDistScale over 8 neighbors is 4 + 4/sqrt(2) = 6.82842712.
        const float invEightWeight = 1.0 / 6.82842712;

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
            const bool nbrBorder = IsBorderCell(uint(nx), uint(ny), Uniforms.Width, Uniforms.Height);
            const float hNbr = nbrPinnedOcean ? min(sea, hSelf) : SourceTotalH(nIdx);
            const float relNbr = hNbr - sea;
            const float2 dirK = normalize(float2(float(k_D8Offset[k].x), float(k_D8Offset[k].y)));

            if (nbrPinnedOcean || relNbr <= 0.0)
            {
                ++seaNbrs;
                seaVec += dirK;
            }

            if (nbrPinnedOcean)
            {
                ++pinnedSeaNbrs;
            }

            // Conservative pairwise fluxes only exchange between interior unpinned cells.
            if (!nbrPinnedOcean && !nbrBorder)
            {
                const float nbrBeachW = CoastalBeachWeight(relNbr, strength);
                const float faceBeachW = 0.5 * (selfBeachW + nbrBeachW);

                if (faceBeachW > 0.0)
                {
                    // Symmetric wind anisotropy: faster along the wind axis, F_ij = -F_ji identically.
                    const float windSym = (windLen > 1.0e-4) ? (1.0 + 0.5 * abs(dot(dirK, windDir))) : 1.0;
                    dhBeach += faceBeachW * windSym * k_D8InvDistScale[k] * invEightWeight * (hNbr - hSelf);
                }

                // Cardinal neighbors for conservative low-slope alluvial fan spreading. The flux follows the surface, so
                // sediment only moves downhill. It followed the sediment thickness before, which pushed thick valley
                // fill uphill onto thin banks and dug a pond into every valley. Each face takes at most a quarter of
                // the donor's sediment, so sed + dSedFan >= 0, and both cells compute the same flux.
                if ((k & 1) == 0)
                {
                    const float nbrFanW = CoastalFanWeight(nx, ny, hNbr, sea, strength);
                    const float faceFanW = 0.5 * (selfFanW + nbrFanW);

                    if (faceFanW > 0.0)
                    {
                        const float want = 0.25 * faceFanW * (hNbr - hSelf);
                        dSedFan += clamp(want, -0.25 * SedimentSrcIn[idx], 0.25 * SedimentSrcIn[nIdx]);
                    }
                }
            }
        }

        float dhWave = 0.0;

        // 1. Directional wave headland attack (pure marine export/erosion): quadratic in coastal exposure so
        // protruding headlands blunt back into sea cliffs and wave-cut platforms. Waves cut to the wave base, below
        // the sea: a stop at +1 m left flat remnant islets that nothing could remove. Below the sea only open-ocean
        // neighbours count, so a closed below-sea basin is not cut deeper.
        const float k_WaveBaseM = -5.0;
        const bool waveReach = (relH > 1.0) || (pinnedSeaNbrs >= 2);
        if (seaNbrs >= 2 && waveReach && relH > k_WaveBaseM && relH < 420.0)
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
                relH - k_WaveBaseM,
                strength * 0.0045 * exposure * exposure * windFactor * heightWeight * rockRel * Uniforms.DtYr * 0.5);
            dhWave = -cut;
        }

        // Apply conservative fan sediment flux directly to sediment (guaranteed non-negative).
        sed += dSedFan;

        float totalDelta = dhWave + dhBeach;

        if (Uniforms.MaxDevM > 0.0)
        {
            const float curH = bed + sed + ice;
            const float minH = CoarseRefHIn[idx] - Uniforms.MaxDevM;
            const float maxH = CoarseRefHIn[idx] + Uniforms.MaxDevM;
            const float clampedH = clamp(curH + totalDelta, minH, maxH);
            totalDelta = clampedH - curH;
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
