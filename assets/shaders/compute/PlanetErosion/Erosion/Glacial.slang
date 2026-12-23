implementing ErosionPatch;

// Steady-state glaciers. A glacier adjusts in about a century, and a step is 1875 to 15000 years, so each step uses the
// steady ice: ErosionIceFluxJacobiTileCS sums the surface mass balance down the MFD graph (IceFluxIn), and this pass
// sets the thickness that carries that flux by shallow-ice deformation and sliding. Then basal abrasion and terminus
// till. Runs in pairs (2x AddIterated) so BedrockH, SedimentH, and IceH ping-pong A -> B -> A.

// Mass balance b = min(p_max, beta (z_s - ELA)) in m of ice per year (Cordonnier et al. 2023, eq. 2). The ELA is the
// 0 C level of the lapse-rate temperature. Precipitation scales the snowfall side only.
static const float k_IceBalanceGradient = 0.007;
static const float k_IceMaxAccumulationMYr = 2.0;
static const float k_IceMaxAblationMYr = 10.0;

// Shallow-ice deformation flux q_d = c S^3 H^5, c = 2 A (rho g)^3 / (n + 2) with A = 7.57e-17 Pa^-3 yr^-1, n = 3.
static const float k_IceDeformC = 2.2e-5;
static const float k_IceSlidingFraction = 0.5;
static const float k_IceMinSurfaceSlope = 0.005;
// Basal stress cap of 200 kPa: H <= 200e3 / (rho g S).
static const float k_IceStressCapM = 22.2;
static const float k_IceMaxM = 2000.0;
static const float k_IceAbrasionK = 5.0e-5;
// Meltwater carries the debris away from under a glacier. Where the bed climbs toward its outlet 1.2 to 1.7 times as steeply as
// the ice surface falls, the water freezes on its way up, the debris stays as a cover, and abrasion ends (Alley et al.
// 2003). We use one surface slope of about 0.012 for every glacier, so the cut fades out between these bed slopes.
static const float k_IceClimbFadeStart = 0.014;
static const float k_IceClimbMax = 0.02;

internal float IceMassBalanceMYr(uint idx, float surface_m)
{
    const float relH = max(surface_m - CurrentSeaLevelM(), 0.0);
    const float elaRelM = Uniforms.SeaLevelTempC / 0.0065;
    const float b = k_IceBalanceGradient * (relH - elaRelM);

    if (b <= 0.0)
    {
        return max(b, -k_IceMaxAblationMYr);
    }

    const float precip = clamp(PrecipIn[idx] * Uniforms.PrecipScale, 0.2, 2.0);
    return min(b, k_IceMaxAccumulationMYr) * precip;
}

// Ice flux averaged over a 3x3 binomial window. A wider window spread valley flux onto narrow spurs. Per-cell MFD flux on an ice surface is noisy, and noise in the flux
// feeds noise in the thickness, the surface and the next routing.
internal float GlacialSmoothFlux(int x, int y)
{
    const float wts[3] = { 1.0, 2.0, 1.0 };
    float sum = 0.0;

    [unroll]
    for (int j = -1; j <= 1; ++j)
    {
        [unroll]
        for (int i = -1; i <= 1; ++i)
        {
            const uint cx = uint(clamp(x + i, 0, int(Uniforms.Width) - 1));
            const uint cy = uint(clamp(y + j, 0, int(Uniforms.Height) - 1));
            sum += wts[i + 1] * wts[j + 1] * max(IceFluxIn[CellIndex(cx, cy, Uniforms.Width)], 0.0);
        }
    }

    return sum * (1.0 / 16.0);
}

internal float GlacialSurfaceAt(int x, int y)
{
    const uint cx = uint(clamp(x, 0, int(Uniforms.Width) - 1));
    const uint cy = uint(clamp(y, 0, int(Uniforms.Height) - 1));
    const uint nIdx = CellIndex(cx, cy, Uniforms.Width);
    return BedrockSrcIn[nIdx] + SedimentSrcIn[nIdx] + IceSrcIn[nIdx];
}

// Ice averages stress over several thicknesses (longitudinal coupling), so the slope comes from a smoothed surface: a
// central difference over 4 cells, weighted 1-2-1 across the 3 rows (or columns) beside it.
internal float GlacialSmoothSlope(int x, int y)
{
    float gx = 0.0;
    float gy = 0.0;

    [unroll]
    for (int o = -1; o <= 1; ++o)
    {
        const float wgt = (o == 0) ? 0.5 : 0.25;
        gx += wgt * (GlacialSurfaceAt(x + 2, y + o) - GlacialSurfaceAt(x - 2, y + o));
        gy += wgt * (GlacialSurfaceAt(x + o, y + 2) - GlacialSurfaceAt(x + o, y - 2));
    }

    const float scale = 0.25 * Uniforms.InvDxM;
    return length(float2(gx, gy) * scale);
}

// The next cell on the way out over the ground without its ice: the ground there (x) and the distance (y, m). The distance is 0
// where there is no way out. The way comes from the host flood of the bare ground, which points to the rim of a hollow.
// The routing of the ice does not do: in a hollow full of ice its surface is flat, so bumps turn the flow back into the
// hollow, and then the deepest bed counts as the way out.
internal float2 NextGroundOut(int x, int y)
{
    const uint idx = CellIndex(uint(x), uint(y), Uniforms.Width);
    const float own = BareWaterIn[idx];
    float steepest = 0.0;
    float2 way = float2(0.0, 0.0);

    [unroll]
    for (int k = 0; k < 8; ++k)
    {
        const uint next = CellIndex(uint(x + k_D8Offset[k].x), uint(y + k_D8Offset[k].y), Uniforms.Width);
        const float slope = (own - BareWaterIn[next]) * k_D8InvDistScale[k];

        if (slope > steepest)
        {
            steepest = slope;
            way = float2(BedrockSrcIn[next] + SedimentSrcIn[next], Uniforms.DxM * k_D8DistScale[k]);
        }
    }

    return way;
}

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

        const float tempC = Uniforms.SeaLevelTempC - (0.0065 * relH);
        const float invDx = Uniforms.InvDxM;
        float sL = hSurf;
        float sR = hSurf;
        float sD = hSurf;
        float sU = hSurf;
        float minNbrBed = hBed;
        float sumNbrIce = 0.0;
        float maxBedDrop = 0.0;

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
            sumNbrIce += nIce;
            maxBedDrop = max(maxBedDrop, hBed - nBed);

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
        }

        // Thickness that carries the steady flux: the deformation share (1 - f_s) q = c S^3 H^5, per unit width.
        // Thick where the flux is high and the surface flat (trunk valleys, hollows), thin on steep ridges.
        const float fluxPerWidth = GlacialSmoothFlux(int(x), int(y)) * invDx;
        const float slopeS = max(GlacialSmoothSlope(int(x), int(y)), k_IceMinSurfaceSlope);
        float targetIce = 0.0;

        if (fluxPerWidth > 0.0)
        {
            const float deformQ = (1.0 - k_IceSlidingFraction) * fluxPerWidth;
            targetIce = pow(deformQ / (k_IceDeformC * slopeS * slopeS * slopeS), 0.2);
            targetIce = min(targetIce, min(k_IceStressCapM / slopeS, k_IceMaxM));
            // The same stress cap on the bed: ice cannot stay thick on a bed that drops steeply to a neighbour. Crests and
            // aretes keep thin ice; a trough floor drops little and is not capped.
            const float bedDropSlope = max(maxBedDrop * invDx, k_IceMinSurfaceSlope);
            targetIce = min(targetIce, k_IceStressCapM / bedDropSlope);
            // Ice fills closed basins of the filled surface. A trough the ice deepens keeps its ice surface high, so the
            // ice does not follow the bed down below the snowline and melt out into a lake.
            targetIce = max(targetIce, min(WaterHIn[idx] - hBed, k_IceMaxM));
        }

        // Half way per pass: a full snap oscillates, because the slope depends on the ice of the last pass. Then half way
        // to the neighbour mean, a stand-in for longitudinal stress: the slope stencil skips the cell itself, so
        // nothing else damps a one-cell spike of ice.
        const float relaxedIce = ice + (0.1 * (targetIce - ice));
        const float nextIce = lerp(relaxedIce, 0.25 * sumNbrIce, 0.15);
        const float massBalance = IceMassBalanceMYr(idx, hSurf);

        // Glacial abrasion E = K_g u_s^l with l = 1 (Hallet 1979, as used by iSOSIA and OpenLEM). The sliding speed comes
        // from the steady flux, u_s = f_s q / H, so the cut grows downstream with flux: trunk valleys deepen into U
        // troughs, thin ice on divides keeps aretes. K_g = 5e-5 /m gives about 2 mm/yr for a 350 m trunk glacier
        // sliding at 43 m/yr. The cut fades in over 5..50 m of ice, the inverse of the river blend in ErosionCS.
        float dhBed = 0.0;

        if (nextIce > 5.0 && hBed > (sea + 1.0))
        {
            const float slideSpeed = k_IceSlidingFraction * fluxPerWidth / max(nextIce, 10.0);
            const float rockRel = clamp(RockPropsIn[idx].x / max(Uniforms.BaseK, 1.0e-9), 0.30, 3.0);
            const float iceWeight = smoothstep(5.0, 50.0, nextIce);
            const float rate = Uniforms.GlacialStrength * k_IceAbrasionK * slideSpeed * rockRel * iceWeight;
            // Ice cannot cut more than a fraction of its own thickness per step before the thickness feedback acts.
            // Tied to H, which is smooth, so it leaves no grid pattern (the old cap on the lowest neighbour did).
            // Subtract the half-step fluvial cut already applied in ErosionStreamPowerApplyCS so combined erosion is
            // max(fluvial, glacial) rather than fluvial + glacial.
            const float glacialCut = min(min(rate * halfDt, 0.125 * nextIce), max(hBed - (sea + 0.5), 0.0));
            const float fluvialCutHalf = 0.5 * max(FluvialCutIn[idx], 0.0);
            const float2 way = NextGroundOut(int(x), int(y));
            const float climb = (way.y > 0.0) ? ((way.x - hBed) / way.y) : k_IceClimbMax;
            const float fade = 1.0 - smoothstep(k_IceClimbFadeStart, k_IceClimbMax, climb);
            const float deepestBed = (way.y > 0.0) ? (way.x - (k_IceClimbMax * way.y)) : hBed;
            const float cut = min(max(0.0, glacialCut - fluvialCutHalf) * fade, max(hBed - deepestBed, 0.0));
            dhBed -= cut;
        }

        // Terminus till deposition is omitted until S5 feeds glacial abrasion into carried sediment flux Qs,
        // so glacial erosion never creates sediment mass out of nothing.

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
