implementing ErosionPatch;

// Lateral channel erosion (wide flat floodplains and paired river terraces on low-slope major rivers)
// and arid playa / evaporite basin flattening inside closed depressions.
// Runs in pairs (2x AddIterated) so BedrockH and SedimentH ping-pong A -> B -> A.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionLateralCS(uint3 tid : SV_DispatchThreadID)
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
        const float hSelf = bed + sed;
        const float areaThresh = 12.0 * Uniforms.CellAreaM2;

        // 1. Lateral bank undercutting by adjacent low-slope major rivers: widens V-cuts into flat floodplains.
        float bestCut = 0.0;
        float bestFloor = hSelf;

        [unroll]
        for (int k = 0; k < 8; ++k)
        {
            const int nx = int(x) + k_D8Offset[k].x;
            const int ny = int(y) + k_D8Offset[k].y;
            const uint nIdx = CellIndex(uint(nx), uint(ny), Uniforms.Width);

            if (IsOceanCell(OceanBaseIn[nIdx]))
            {
                continue;
            }

            const float nArea = DrainAreaIn[nIdx];
            const float hN = BedrockSrcIn[nIdx] + SedimentSrcIn[nIdx];

            if (nArea >= areaThresh && hSelf > (hN + 0.25))
            {
                // Check that the neighbor river has a gentle longitudinal gradient (floodplain regime).
                const int rec = ReceiverIn[nIdx];
                float riverSlope = 0.0;

                if (rec >= 0 && uint(rec) != nIdx)
                {
                    const float hRec = BedrockSrcIn[uint(rec)] + SedimentSrcIn[uint(rec)];
                    riverSlope = max(hN - hRec, 0.0) * Uniforms.InvDxM;
                }

                if (riverSlope < 0.035)
                {
                    const float gentle = 1.0 - (riverSlope / 0.035);
                    const float qScale = sqrt(nArea / Uniforms.CellAreaM2) * 0.004;
                    const float bankH = hSelf - hN;
                    const float rockRel = clamp(RockPropsIn[idx].x / max(Uniforms.BaseK, 1.0e-9), 0.35, 3.0);
                    const float cut = min(bankH * 0.12, Uniforms.LateralStrength * qScale * gentle * rockRel * bankH * 0.08);

                    if (cut > bestCut)
                    {
                        bestCut = cut;
                        bestFloor = hN;
                    }
                }
            }
        }

        if (bestCut > 0.0)
        {
            const float loss = min(bestCut, max(hSelf - max(bestFloor, sea + 0.5), 0.0));
            const float sedLoss = min(sed, loss);
            sed -= sedLoss;
            const float bedLoss = loss - sedLoss;
            bed -= bedLoss;
            wear += bedLoss;
            // Convert 35% of undercut bank material into flat alluvial floodplain sediment.
            sed += 0.35 * loss;
        }

        // 2. Arid closed-basin playa / evaporite flattening: where Planchon-Darboux WaterH sits above
        // the basin floor and precipitation is low, aggrade flat evaporite sediment.
        const float lakeDepth = WaterHIn[idx] - (bed + sed);
        const float effPrecip = PrecipIn[idx] * Uniforms.PrecipScale;

        if (lakeDepth > 0.5 && effPrecip < 0.45)
        {
            const float arid = 1.0 - saturate(effPrecip / 0.45);
            const float fill = min(lakeDepth * 0.15, Uniforms.LateralStrength * 0.35 * arid);
            sed += fill;
        }
    }

    BedrockDstRW[idx] = bed;
    SedimentDstRW[idx] = sed;
    WearHRW[idx] = wear;
    TotalHRW[idx] = bed + sed + ice;
}
