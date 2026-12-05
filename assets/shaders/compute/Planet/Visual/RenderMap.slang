implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;
__include Visual.Projections;
__include Visual.Palettes;

internal void RenderMapPixel(in uint2 pixel, in RenderMapParams view)
{
    if (pixel.x >= view.Width || pixel.y >= view.Height)
    {
        return;
    }

    const uint mode = view.Mode;

    if (mode == RenderModeAtlas)
    {
        float3 scaleRgb;

        if (AtlasScaleBar(view, pixel, scaleRgb))
        {
            MapOutput[pixel] = float4(scaleRgb, 1.0f);
            return;
        }
    }

    const bool hasCrop = (view.CropMaxU > view.CropMinU) &&
                         (view.CropMaxV > view.CropMinV);
    const float minU = hasCrop ? view.CropMinU : 0.0f;
    const float minV = hasCrop ? view.CropMinV : 0.0f;
    const float maxU = hasCrop ? view.CropMaxU : 1.0f;
    const float maxV = hasCrop ? view.CropMaxV : 1.0f;

    const float rawU = (float(pixel.x) + 0.5f) / float(view.Width);
    const float rawV = (float(pixel.y) + 0.5f) / float(view.Height);
    const float u = lerp(minU, maxU, rawU);
    const float v = lerp(minV, maxV, rawV);

    float3 worldPoint;
    float lat;
    float lon;

    if (!ProjectUvToSphere(view, u, v, worldPoint, lat, lon))
    {
        if (mode == RenderModeRaw)
        {
            MapOutput[pixel] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        }
        else
        {
            MapOutput[pixel] = float4(0.02f, 0.03f, 0.05f, 1.0f);
        }

        return;
    }
    if (mode == RenderModeRaw)
    {
        float dEdU, dEdV;
        float3 tU, tV;
        const float elevKm = SampleBilinearElevationAtPoint(worldPoint, view.Time, dEdU, dEdV, tU, tV).x;
        const uint code = uint(round(saturate((elevKm + 11.0f) / 22.0f) * 65535.0f));
        MapOutput[pixel] = float4(float(code >> 8u) / 255.0f, float(code & 0xffu) / 255.0f, 0.0f, 1.0f);
        return;
    }

    if (mode == RenderModeAtlas)
    {
        MapOutput[pixel] = float4(RenderAtlas(view, pixel, worldPoint, lat, lon), 1.0f);
        return;
    }

    if (mode == RenderModeElevation)
    {
        const bool shapingNoiseActive =
            (Globals.PlanetConfig.Flags & (ShapingFlagCoastalNoiseEnabled | ShapingFlagAtollShapingEnabled)) != 0u;

        if (!shapingNoiseActive && Globals.PlanetConfig.TrenchDepthKm <= 0.0f)
        {
            float dEdU, dEdV;
            float3 tU, tV;
            const float4 s = SampleBilinearElevationAtPoint(worldPoint, view.Time, dEdU, dEdV, tU, tV);
            const bool isLand = s.y >= 0.5f;
            float3 rgb = BathymetryTopographyColor(s.x, isLand, s.z >= 0.35f, s.w);
            if (!isLand && s.y > 0.02f)
            {
                rgb = lerp(rgb, float3(0.24f, 0.62f, 0.72f), saturate(s.y * 1.6f) * 0.55f);
            }

            const float3 perpA = cross(worldPoint, tU);
            const float3 perpB = cross(worldPoint, tV);
            const float det = dot(tU, perpB);

            float shade = 1.0f;
            if (abs(det) > 1e-12f)
            {
                const float3 gradWorld = (dEdU * perpB - dEdV * perpA) / det;
                const float cellScale = sqrt(4.0f * Pi / float(Globals.StepFrame.PointCount));
                const float3 sunDir = normalize(float3(0.6f, 0.4f, 0.7f));
                shade = clamp(1.0f - 0.14f * dot(gradWorld * cellScale, sunDir), 0.78f, 1.22f);
            }
            rgb *= shade;

            MapOutput[pixel] = float4(rgb, 1.0f);
            return;
        }

        const float3 warpedPoint = shapingNoiseActive
            ? WarpSphereDirection(worldPoint, Globals.PlanetConfig.CoastalWarpAmplitude,
                                  Globals.PlanetConfig.NoiseFrequency, Globals.PlanetConfig.NoiseSeed)
            : worldPoint;

        float dEdU, dEdV;
        float3 tU, tV;
        const float4 s = SampleBilinearElevationAtPoint(warpedPoint, view.Time, dEdU, dEdV, tU, tV);
        const bool isSubduction = s.z >= 0.35f;
        const float trenchDepress = Globals.PlanetConfig.TrenchDepthKm * saturate((s.z - 0.25f) / 0.75f);
        const float rawElev = s.x + Globals.PlanetConfig.AtollLandBias - trenchDepress;
        const float detailDelta = EvaluateSculptedDetailKm(warpedPoint, rawElev, s.w);
        const float sculptedElev = rawElev + detailDelta;
        const bool isContCrust = s.y >= 0.5f;
        const bool isEmergentLand = isContCrust ? (sculptedElev >= 0.0f) : (sculptedElev >= 0.0f && s.w <= 0.45f);

        float3 rgb = SculptedAtollSurfaceColor(sculptedElev, isContCrust && (sculptedElev >= 0.0f || s.w > 0.45f),
                                               isSubduction, s.w);
        if (!isContCrust && s.y > 0.02f && sculptedElev < 0.0f)
        {
            rgb = lerp(rgb, float3(0.14f, 0.50f, 0.62f), saturate(s.y * 1.4f) * 0.45f);
        }

        // Combine HEALPix tectonic slope with a tangent-frame finite difference on the noise field.
        float3 gradWorld = float3(0.0f, 0.0f, 0.0f);
        const float3 perpA = cross(warpedPoint, tU);
        const float3 perpB = cross(warpedPoint, tV);
        const float det = dot(tU, perpB);
        if (abs(det) > 1e-12f)
        {
            gradWorld = (dEdU * perpB - dEdV * perpA) / det;
        }

        const float cellScale = sqrt(4.0f * Pi / float(Globals.StepFrame.PointCount));
        if (shapingNoiseActive && (rawElev > -2.8f || s.w > 0.25f))
        {
            const float3 refUp = (abs(warpedPoint.z) < 0.9f) ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f);
            const float3 eastAxis = normalize(cross(refUp, warpedPoint));
            const float3 northAxis = cross(warpedPoint, eastAxis);
            const float eps = max(0.35f * cellScale, 0.002f);
            const float detailE = EvaluateSculptedDetailKm(normalize(warpedPoint + eastAxis * eps), rawElev, s.w);
            const float detailN = EvaluateSculptedDetailKm(normalize(warpedPoint + northAxis * eps), rawElev, s.w);
            gradWorld += eastAxis * ((detailE - detailDelta) / eps) + northAxis * ((detailN - detailDelta) / eps);
        }

        const float3 sunDir = normalize(float3(0.6f, 0.4f, 0.7f));
        const float hillScale = isEmergentLand ? 0.18f : 0.10f;
        const float shade = clamp(1.0f - hillScale * dot(gradWorld * cellScale, sunDir), 0.68f, 1.28f);
        rgb *= shade;

        MapOutput[pixel] = float4(rgb, 1.0f);
        return;
    }

    const int pt = int(HealpixVecToPix(worldPoint, Globals.StepFrame.HealpixOrder));
    const OwnersData owners = LoadOwnersIn(uint(pt));
    const int plate = owners.GetBestPlate();
    const int cell = owners.GetBestCell();

    float3 rgb = float3(0.02f, 0.04f, 0.10f);
    if (plate >= 0 && cell >= 0)
    {
        const uint flat = PlateCellReadAddress(uint(plate), uint(cell), Globals.StepFrame.PointCount);
        const CrustFlagBits flags = LoadCrustFlagsIn(flat);
        const CrustStateData state = LoadCrustStateIn(flat);
        const FrontState front = LoadFrontStateIn(uint(pt));
        const bool isContinental = flags.IsContinental();
        const uint frontType = front.GetSubduction();
        const bool isSubduction = (frontType == 1u || frontType == 2u);
        const bool isCollisionFront = (frontType == 3u);
        const bool hasOverlap = owners.GetSecondPlate() >= 0;

        if (mode == RenderModePlates)
        {
            const float hue = frac(float(plate) * 0.61803398875f);
            const float sat = isContinental ? 0.55f : 0.80f;
            const float val = isContinental ? 0.90f : 0.55f;
            rgb = HsvToRgb(hue, sat, val);
            if (hasOverlap)
            {
                rgb = lerp(rgb, 1.0f.xxx, 0.65f);
            }
            else
            {
                // Draw a crisp 1-pixel dark seam wherever an adjacent screen pixel belongs to a different plate,
                // so Fibonacci-adjacent plate hues (e.g. P7 vs P20) never camouflage a real plate boundary.
                bool onPlateSeam = false;
                const float invW = 1.0f / float(view.Width);
                const float invH = 1.0f / float(view.Height);
                const float2 neighborOffsets[2] = { float2(invW, 0.0f), float2(0.0f, invH) };
                for (uint nIdx = 0u; nIdx < 2u; ++nIdx)
                {
                    const float nu = lerp(minU, maxU, rawU + neighborOffsets[nIdx].x);
                    const float nv = lerp(minV, maxV, rawV + neighborOffsets[nIdx].y);
                    float3 nWorld;
                    float nLat;
                    float nLon;
                    if (ProjectUvToSphere(view, nu, nv, nWorld, nLat, nLon))
                    {
                        const int nPt = int(HealpixVecToPix(nWorld, Globals.StepFrame.HealpixOrder));
                        const int nPlate = LoadOwnersIn(uint(nPt)).GetBestPlate();
                        if (nPlate >= 0 && nPlate != plate)
                        {
                            onPlateSeam = true;
                        }
                    }
                }
                if (onPlateSeam)
                {
                    rgb = lerp(rgb, float3(0.02f, 0.03f, 0.05f), 0.82f);
                }
            }
        }
        else if (mode == RenderModeOceanAge)
        {
            if (isContinental)
            {
                rgb = float3(0.18f, 0.20f, 0.22f);
            }
            else
            {
                const float age = max(view.Time - state.GetBirth(), 0.0f);
                // Young ridge (0 My) bright yellow-red -> old ocean (120+ My) dark blue
                rgb = Heatmap(1.0f - saturate(age / 120.0f));
            }
        }
        else if (mode == RenderModeRelief)
        {
            const float relief = CrustExcessElevationKm(flags, state, view.Time);
            if (relief <= 0.001f)
            {
                rgb = isContinental ? float3(0.16f, 0.18f, 0.20f) : float3(0.04f, 0.06f, 0.12f);
            }
            else
            {
                rgb = Heatmap(saturate(relief / 6.0f));
            }
        }
        else if (mode == RenderModeFronts)
        {
            const CellState cellFront = LoadCellState(flat);
            rgb = isContinental ? float3(0.24f, 0.26f, 0.24f) : float3(0.08f, 0.10f, 0.14f);
            if (cellFront.GetFrontPoint() >= 0)
            {
                const float distNorm = 1.0f - saturate(cellFront.GetDistance() / 1800.0f);
                rgb = lerp(rgb, float3(0.10f, 0.78f, 0.92f), distNorm * 0.75f);
            }
            if (isCollisionFront)
            {
                rgb = float3(0.96f, 0.85f, 0.15f);
            }
            else if (isSubduction)
            {
                rgb = float3(0.95f, 0.15f, 0.15f);
            }
            else if (hasOverlap)
            {
                rgb = float3(0.96f, 0.85f, 0.15f);
            }
        }
        else if (mode == RenderModeBoundaries)
        {
            // the chain kind (EdgeChains.slang); a boundary cell with no chain slot shows its own class, dimmed
            rgb = isContinental ? float3(0.24f, 0.26f, 0.24f) : float3(0.08f, 0.10f, 0.14f);
            const uint chainSlot = uint(EdgeChainSlotIn.Load(uint(pt)));

            if ((chainSlot & ChainSlotMask) != 0u)
            {
                rgb = ChainKindColor(chainSlot >> ChainSlotKindShift);
            }
            else
            {
                const uint motion = uint(BoundaryClassIn.Load(uint(pt))) & 3u;

                if (motion != 0u)
                {
                    rgb = lerp(rgb, BoundaryMotionColor(motion), 0.45f);
                }
            }
        }
        else if (mode == RenderModeBoundaryCells)
        {
            rgb = isContinental ? float3(0.24f, 0.26f, 0.24f) : float3(0.08f, 0.10f, 0.14f);
            const uint motion = uint(BoundaryClassIn.Load(uint(pt))) & 3u;

            if (motion != 0u)
            {
                rgb = BoundaryMotionColor(motion);
            }
        }
        else if (mode == RenderModeVoronoi)
        {
            const float worldShade = 0.35f + 0.65f * Hash01(uint(pt));
            const float plateHue = frac(float(plate) * 0.61803398875f);
            const float cellShade = 0.75f + 0.25f * Hash01(uint(cell) ^ (uint(plate) * 2654435761u));
            rgb = HsvToRgb(plateHue, isContinental ? 0.35f : 0.75f, worldShade * cellShade);
        }
        else if (mode == RenderModeTiles)
        {
            const uint entry = TilePageEntry(uint(plate), uint(cell), Globals.StepFrame.PointCount);
            const uint poolTile = TilePageTableIn.Load(entry);
            if (poolTile == NoTile)
            {
                rgb = float3(1.0f, 0.0f, 1.0f);
            }
            else
            {
                const float tileHue = frac(float(poolTile) * 0.61803398875f);
                const float tileSat = isContinental ? 0.55f : 0.78f;
                const float tileVal = (isContinental ? 0.88f : 0.62f) * (0.78f + 0.22f * Hash01(poolTile));
                rgb = HsvToRgb(tileHue, tileSat, tileVal);

                const uint cellInTile = uint(cell) & TileCellMask;
                const uint tx = CompactBits16(cellInTile);
                const uint ty = CompactBits16(cellInTile >> 1u);
                if (tx == 0u || ty == 0u)
                {
                    rgb *= 0.35f;
                }
            }
        }
        else if (mode == RenderModeThickness)
        {
            const float maxScale = max(Globals.PlanetConfig.MaxCrustThicknessKm, 1.0f);
            rgb = Heatmap(saturate(state.GetThickness() / maxScale));
        }
        else if (mode == RenderModePlumes)
        {
            rgb = isContinental ? float3(0.15f, 0.16f, 0.18f) : float3(0.03f, 0.05f, 0.11f);
            const float swellKm = EvaluatePlumeSwellKm(worldPoint, view.Time);
            if (swellKm > 0.05f)
            {
                rgb = lerp(rgb, float3(0.06f, 0.34f, 0.50f), saturate(swellKm / 1.8f));
            }

            const float excessKm = CrustExcessElevationKm(flags, state, view.Time);
            if (state.GetOrogenyType() == OrogenyVolcanic && excessKm > 0.05f)
            {
                const float volcanicAge = max(view.Time - state.GetOrogenyTime(), 0.0f);
                const float freshness = 1.0f - saturate(volcanicAge / 80.0f);
                const float3 oldSeamountColor = float3(0.36f, 0.12f, 0.54f);
                const float3 warmChainColor = float3(0.95f, 0.32f, 0.12f);
                const float3 activeCoreColor = float3(1.00f, 0.96f, 0.55f);
                const float3 trackColor = (freshness > 0.75f)
                    ? lerp(warmChainColor, activeCoreColor, (freshness - 0.75f) * 4.0f)
                    : lerp(oldSeamountColor, warmChainColor, freshness / 0.75f);
                rgb = lerp(rgb, trackColor, saturate(0.45f + excessKm / 3.0f));
            }

            if ((PlumeConstants.Flags & PlumeFlagEnabled) != 0u && PlumeConstants.PlumeCount > 0u)
            {
                const bool driftEnabled = (PlumeConstants.Flags & PlumeFlagDriftEnabled) != 0u;
                const uint activeCount = min(PlumeConstants.PlumeCount, MaxMantlePlumes);
                for (uint plumeIdx = 0u; plumeIdx < activeCount; ++plumeIdx)
                {
                    const MantlePlumeGpu plume = PlumeConstants.Plumes[plumeIdx];
                    const float lifeEnvelope = EvaluatePlumeLifeEnvelope(
                        view.Time, plume.TimingAndPulse.x, plume.TimingAndPulse.y);
                    if (lifeEnvelope <= 0.0f)
                    {
                        continue;
                    }

                    const float3 plumePos = EvaluatePlumePosition(plume, view.Time, driftEnabled);
                    const float distKm = GeodesicKm(worldPoint, plumePos);
                    if (abs(distKm - plume.PositionAndRadius.w) < 35.0f)
                    {
                        rgb = lerp(rgb, float3(0.20f, 0.96f, 1.00f), 0.85f);
                    }
                    else if (abs(distKm - plume.SwellAndFlux.x) < 25.0f)
                    {
                        rgb = lerp(rgb, float3(0.15f, 0.72f, 0.92f), 0.45f);
                    }
                }
            }
        }
    }

    MapOutput[pixel] = float4(rgb, 1.0f);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void RenderMapCS(uint3 threadId : SV_DispatchThreadID)
{
    RenderMapPixel(threadId.xy, RenderMapConstants);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void RenderMapPanelCS(uint3 threadId : SV_DispatchThreadID,
                      uniform uint width,
                      uniform uint height,
                      uniform float time,
                      uniform uint mode,
                      uniform uint projection)
{
    RenderMapParams view;
    view.Width = width;
    view.Height = height;
    view.Time = time;
    view.Mode = mode;
    view.Projection = projection;
    view.CenterLonRad = 0.0f;
    view.CenterLatRad = 0.0f;
    view.Pad0 = 0.0f;
    view.CropMinU = 0.0f;
    view.CropMinV = 0.0f;
    view.CropMaxU = 1.0f;
    view.CropMaxV = 1.0f;
    RenderMapPixel(threadId.xy, view);
}
