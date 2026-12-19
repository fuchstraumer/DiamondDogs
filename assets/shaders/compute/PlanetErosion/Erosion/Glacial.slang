implementing ErosionPatch;

// Shallow-ice glacial accumulation, nonlinear ice flow, basal abrasion/quarrying (U-shaped troughs,
// cirques, and sharp aretes), and terminus moraine till deposition above the climate snowline (ELA).
// Runs in pairs (2x AddIterated) so BedrockH, SedimentH, and IceH ping-pong A -> B -> A.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionGlacialCS(uint3 tid : SV_DispatchThreadID)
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
    float ice = IceSrcIn[idx];
    float wear = WearHRW[idx];

    if (IsOceanCell(OceanBaseIn[idx]) || IsBorderCell(x, y, Uniforms.Width, Uniforms.Height))
    {
        // Calve ice into the ocean and keep patch borders clean.
        ice = 0.0;
    }
    else
    {
        const float halfDt = 0.5 * Uniforms.DtYr;
        const float sea = CurrentSeaLevelM();
        const float hBed = bed + sed;
        const float hSurf = hBed + ice;
        const float relH = max(hSurf - sea, 0.0);

        // Environmental lapse rate (-6.5 C/km) sets the dynamic Equilibrium Line Altitude (ELA).
        const float tempC = Uniforms.SeaLevelTempC - (0.0065 * relH);
        const float precip = max(PrecipIn[idx] * Uniforms.PrecipScale, 0.05);
        const float acc = precip * smoothstep(0.0, -5.0, tempC) * 0.0020 * halfDt;
        const float abl = smoothstep(0.0, 6.0, tempC) * 0.010 * halfDt;

        // Shallow-ice approximation (SIA) nonlinear diffusion along cardinal neighbors,
        // CFL-clamped so ice flow stays unconditionally stable at dx = 125..1000 m.
        const float maxCflDiff = 0.16 * Uniforms.DxM * Uniforms.DxM / max(halfDt, 1.0);
        const float invDx = Uniforms.InvDxM;
        float fluxSum = 0.0;
        float sL = hSurf;
        float sR = hSurf;
        float sD = hSurf;
        float sU = hSurf;
        float minNbrBed = hBed;

        [unroll]
        for (int k = 0; k < 4; ++k)
        {
            const int dir = k * 2;
            const int nx = int(x) + k_D8Offset[dir].x;
            const int ny = int(y) + k_D8Offset[dir].y;
            const uint nIdx = CellIndex(uint(nx), uint(ny), Uniforms.Width);
            const bool nOcean = IsOceanCell(OceanBaseIn[nIdx]);
            const float nIce = nOcean ? 0.0 : IceSrcIn[nIdx];
            const float nBed = nOcean ? min(hBed, sea) : (BedrockSrcIn[nIdx] + SedimentSrcIn[nIdx]);
            const float nSurf = nOcean ? sea : (nBed + nIce);
            minNbrBed = min(minNbrBed, nBed);

            if (k == 0)
            {
                sR = nSurf;
            }
            else if (k == 1)
            {
                sU = nSurf;
            }
            else if (k == 2)
            {
                sL = nSurf;
            }
            else
            {
                sD = nSurf;
            }

            const float hMean = 0.5 * (ice + nIce);

            if (hMean > 0.5)
            {
                const float dS = (nSurf - hSurf) * invDx;
                const float dIce = min(0.18 * hMean * hMean * abs(dS), maxCflDiff);
                fluxSum += dIce * (nSurf - hSurf) * invDx * invDx;
            }
        }

        const float nextIce = clamp(ice + acc - abl + (fluxSum * halfDt), 0.0, 350.0);

        // Glacial quarrying & abrasion: basal sliding ~ H * |grad S| widens V-valleys into
        // U-shaped troughs and scoops cirques while thin ice on divides preserves sharp aretes.
        const float gradX = 0.5 * (sR - sL) * invDx;
        const float gradY = 0.5 * (sU - sD) * invDx;
        const float gradS = sqrt((gradX * gradX) + (gradY * gradY));
        float dhBed = 0.0;

        if (nextIce > 15.0 && hBed > (sea + 1.0))
        {
            const float uSlide = nextIce * gradS;
            const float rockRel = clamp(RockPropsIn[idx].x / max(Uniforms.BaseK, 1.0e-9), 0.30, 3.0);
            // Over-deepening cap: the bed may sink below its lowest neighbour by a 3 % reverse slope only. Without it
            // the cut dug closed basins up to 1 km deep, which became lakes after the ice melted.
            const float floorH = max(sea + 0.5, minNbrBed - (0.03 * Uniforms.DxM));
            const float cut = min(
                max(hBed - floorH, 0.0),
                Uniforms.GlacialStrength * 1.2e-6 * uSlide * rockRel * halfDt);
            dhBed -= cut;
        }

        // Terminus & lateral moraine till deposition where flowing ice ablates near/below ELA.
        if (ice > 5.0 && tempC > -1.5 && abl > acc)
        {
            const float till = min(
                0.5,
                Uniforms.GlacialStrength * 0.0005 * min(ice, 80.0) * smoothstep(-1.5, 2.5, tempC)) * (halfDt * 2.0 / k_RefDtYr);
            dhBed += till;
        }

        if (Uniforms.MaxDevM > 0.0)
        {
            const float minH = CoarseRefHIn[idx] - Uniforms.MaxDevM;
            const float maxH = CoarseRefHIn[idx] + Uniforms.MaxDevM;
            const float clampedH = clamp(hBed + dhBed, minH, maxH);
            dhBed = clampedH - hBed;
        }

        if (dhBed >= 0.0)
        {
            sed += dhBed;
        }
        else
        {
            const float loss = -dhBed;
            const float sedLoss = min(sed, loss);
            sed -= sedLoss;
            const float bedLoss = loss - sedLoss;
            bed -= bedLoss;
            wear += bedLoss;
        }

        ice = nextIce;
    }

    BedrockDstRW[idx] = bed;
    SedimentDstRW[idx] = sed;
    IceDstRW[idx] = ice;
    WearHRW[idx] = wear;
    TotalHRW[idx] = bed + sed + ice;
}
