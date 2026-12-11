implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;
__include Visual.Projections;

float3 HsvToRgb(float h, float s, float v)
{
    const float3 k = float3(1.0f, 2.0f / 3.0f, 1.0f / 3.0f);
    const float3 p = abs(frac(h.xxx + k) * 6.0f - 3.0f);
    return v * lerp(1.0f.xxx, saturate(p - 1.0f), s);
}

float Hash01(uint x)
{
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return float(x & 0x00ffffffu) / 16777216.0f;
}

float3 Heatmap(float t)
{
    t = saturate(t);
    const float3 c0 = float3(0.05f, 0.06f, 0.24f);
    const float3 c1 = float3(0.06f, 0.45f, 0.72f);
    const float3 c2 = float3(0.18f, 0.78f, 0.42f);
    const float3 c3 = float3(0.95f, 0.84f, 0.18f);
    const float3 c4 = float3(0.92f, 0.22f, 0.14f);

    if (t < 0.25f) return lerp(c0, c1, t * 4.0f);
    if (t < 0.50f) return lerp(c1, c2, (t - 0.25f) * 4.0f);
    if (t < 0.75f) return lerp(c2, c3, (t - 0.50f) * 4.0f);
    return lerp(c3, c4, (t - 0.75f) * 4.0f);
}

// The per-cell boundary class colours (Classify.slang k_Boundary*): closing red, spreading cyan, transform yellow
float3 BoundaryMotionColor(uint motion)
{
    if (motion == 1u)
    {
        return float3(0.95f, 0.15f, 0.15f);
    }

    if (motion == 2u)
    {
        return float3(0.10f, 0.78f, 0.92f);
    }

    return float3(0.96f, 0.85f, 0.15f);
}

// The chain kinds (EdgeChains.slang ChainKind*) in the boundary colours; New is white
float3 ChainKindColor(uint kind)
{
    switch (kind)
    {
    case 1u:
        return float3(0.95f, 0.95f, 0.95f);
    case 2u:
        return BoundaryMotionColor(2u);
    case 3u:
        return BoundaryMotionColor(1u);
    case 4u:
        return BoundaryMotionColor(3u);
    default:
        return float3(1.0f, 0.0f, 1.0f);
    }
}

float3 BathymetryTopographyColor(float elevKm, bool isContinental, bool isSubduction, float reliefKm)
{
    float3 color;

    if (!isContinental && reliefKm > 0.45f)
    {
        const float3 deepOcean = float3(0.04f, 0.12f, 0.32f);
        const float3 seamount = float3(0.14f, 0.42f, 0.64f);
        const float3 atollReef = float3(0.24f, 0.86f, 0.80f);
        const float3 islandGreen = float3(0.18f, 0.44f, 0.22f);
        const float3 basaltPeak = float3(0.40f, 0.36f, 0.28f);

        if (elevKm < -0.55f)
        {
            color = lerp(deepOcean, seamount, saturate((reliefKm - 0.45f) / 2.2f));
        }
        else if (elevKm <= 0.05f)
        {
            const float reefMask = saturate(1.0f - abs(elevKm + 0.20f) / 0.35f);
            color = lerp(seamount, atollReef, max(reefMask, saturate((elevKm + 0.55f) * 1.4f)));
        }
        else if (elevKm <= 1.6f)
        {
            color = lerp(islandGreen, basaltPeak, saturate((elevKm - 0.05f) / 1.55f));
        }
        else
        {
            color = lerp(basaltPeak, float3(0.56f, 0.48f, 0.38f), saturate((elevKm - 1.6f) / 2.2f));
        }
    }
    else if (!isContinental && elevKm < 0.0f)
    {
        const float3 abyssal = float3(0.03f, 0.08f, 0.22f);
        const float3 ocean   = float3(0.06f, 0.20f, 0.44f);
        const float3 ridge   = float3(0.12f, 0.42f, 0.62f);
        const float3 shelf   = float3(0.28f, 0.66f, 0.74f);

        if (elevKm < -4.2f)
        {
            color = lerp(abyssal, ocean, saturate((elevKm + 6.0f) / 1.8f));
        }
        else if (elevKm < -2.4f)
        {
            color = lerp(ocean, ridge, saturate((elevKm + 4.2f) / 1.8f));
        }
        else
        {
            color = lerp(ridge, shelf, saturate((elevKm + 2.4f) / 2.4f));
        }
    }
    else
    {
        const float3 lowland  = float3(0.22f, 0.48f, 0.24f);
        const float3 plains   = float3(0.46f, 0.58f, 0.28f);
        const float3 highland = float3(0.68f, 0.56f, 0.34f);
        const float3 alpine   = float3(0.48f, 0.38f, 0.32f);
        const float3 snow     = float3(0.94f, 0.96f, 0.98f);

        const float h = max(elevKm, 0.0f);
        if (h < 0.8f)
        {
            color = lerp(lowland, plains, saturate(h / 0.8f));
        }
        else if (h < 2.2f)
        {
            color = lerp(plains, highland, saturate((h - 0.8f) / 1.4f));
        }
        else if (h < 4.8f)
        {
            color = lerp(highland, alpine, saturate((h - 2.2f) / 2.6f));
        }
        else
        {
            color = lerp(alpine, snow, saturate((h - 4.8f) / 2.8f));
        }
    }

    if (isSubduction)
    {
        color = lerp(color, float3(0.02f, 0.04f, 0.12f), 0.55f);
    }

    return color;
}

float4 SampleElevationCorner(int pt, in float time)
{
    if (pt < 0)
    {
        return float4(-6.0f, 0.0f, 0.0f, 0.0f);
    }

    const OwnersData owners = LoadOwnersIn(uint(pt));
    const int plate = owners.GetBestPlate();
    const int cell = owners.GetBestCell();
    if (plate < 0 || cell < 0)
    {
        return float4(-6.0f, 0.0f, 0.0f, 0.0f);
    }

    const uint flat = PlateCellReadAddress(uint(plate), uint(cell), Globals.StepFrame.PointCount);
    const CrustFlagBits flags = LoadCrustFlagsIn(flat);
    const CrustStateData state = LoadCrustStateIn(flat);
    const FrontState front = LoadFrontStateIn(uint(pt));
    const bool isContinental = flags.IsContinental();
    const uint frontType = front.GetSubduction();
    const bool isSubduction = (frontType == 1u || frontType == 2u);

    const float elevKm = TectonicCellElevationKm(flags, state, time);
    const float reliefKm = CrustExcessElevationKm(flags, state, time);
    const float3 cellWorldPos = HealpixPixToVec(uint(pt), Globals.StepFrame.HealpixOrder);
    const float swellKm = EvaluatePlumeSwellKm(cellWorldPos, time);
    return float4(elevKm + swellKm, isContinental ? 1.0f : 0.0f, isSubduction ? 1.0f : 0.0f, reliefKm);
}

internal float4 SampleBilinearElevationAtPoint(in float3 dir, in float time, out float dEdU, out float dEdV, out float3 tU, out float3 tV)
{
    uint baseFace = 0u;
    float2 faceUV = float2(0.0f, 0.0f);
    HealpixVecToFaceUV(dir, Globals.StepFrame.HealpixOrder, baseFace, faceUV);

    const float2 shifted = faceUV - 0.5f;
    const int2 baseXY = int2(floor(shifted));
    const float2 fracUV = shifted - float2(baseXY);

    const int p00 = HealpixSampleIndex(baseFace, baseXY.x, baseXY.y, Globals.StepFrame.HealpixOrder);
    const int p10 = HealpixSampleIndex(baseFace, baseXY.x + 1, baseXY.y, Globals.StepFrame.HealpixOrder);
    const int p01 = HealpixSampleIndex(baseFace, baseXY.x, baseXY.y + 1, Globals.StepFrame.HealpixOrder);
    const int p11 = HealpixSampleIndex(baseFace, baseXY.x + 1, baseXY.y + 1, Globals.StepFrame.HealpixOrder);

    float4 s00 = (p00 >= 0) ? SampleElevationCorner(p00, time) : float4(0.0f);
    float4 s10 = (p10 >= 0) ? SampleElevationCorner(p10, time) : float4(0.0f);
    float4 s01 = (p01 >= 0) ? SampleElevationCorner(p01, time) : float4(0.0f);
    float4 s11 = (p11 >= 0) ? SampleElevationCorner(p11, time) : float4(0.0f);

    // Karlbauer et al. (2024) 24-corner bridge across missing rhombic-dodecahedron diagonal corners
    if (p00 < 0) s00 = 0.5f * (s10 + s01);
    if (p10 < 0) s10 = 0.5f * (s00 + s11);
    if (p01 < 0) s01 = 0.5f * (s00 + s11);
    if (p11 < 0) s11 = 0.5f * (s10 + s01);

    dEdU = lerp(s10.x - s00.x, s11.x - s01.x, fracUV.y);
    dEdV = lerp(s01.x - s00.x, s11.x - s10.x, fracUV.x);

    float3 v00 = (p00 >= 0) ? HealpixPixToVec(uint(p00), Globals.StepFrame.HealpixOrder) : float3(0.0f);
    float3 v10 = (p10 >= 0) ? HealpixPixToVec(uint(p10), Globals.StepFrame.HealpixOrder) : float3(0.0f);
    float3 v01 = (p01 >= 0) ? HealpixPixToVec(uint(p01), Globals.StepFrame.HealpixOrder) : float3(0.0f);
    float3 v11 = (p11 >= 0) ? HealpixPixToVec(uint(p11), Globals.StepFrame.HealpixOrder) : float3(0.0f);
    if (p00 < 0) v00 = normalize(v10 + v01);
    if (p10 < 0) v10 = normalize(v00 + v11);
    if (p01 < 0) v01 = normalize(v00 + v11);
    if (p11 < 0) v11 = normalize(v10 + v01);

    const float3 dPdU = lerp(v10 - v00, v11 - v01, fracUV.y);
    const float3 dPdV = lerp(v01 - v00, v11 - v10, fracUV.x);
    tU = dPdU - dir * dot(dir, dPdU);
    tV = dPdV - dir * dot(dir, dPdV);

    return lerp(lerp(s00, s10, fracUV.x), lerp(s01, s11, fracUV.x), fracUV.y);
}

internal float3 WarpSphereDirection(in float3 unitDir, in float amplitude, in float frequency, in uint seed)
{
    if (amplitude <= 0.0f)
    {
        return unitDir;
    }

    Fbm fbmRule;
    fbmRule.gain = 0.5f;

    Fractal<Simplex3, Fbm> warpField;
    warpField.rule = fbmRule;
    warpField.frequency = frequency * 0.65f;
    warpField.lacunarity = 2.05f;
    warpField.octaveCount = 3;
    warpField.rotateOctaves = 1;

    warpField.seed = seed + 17u;
    const float wx = warpField.eval(unitDir);
    warpField.seed = seed + 53u;
    const float wy = warpField.eval(unitDir);
    warpField.seed = seed + 109u;
    const float wz = warpField.eval(unitDir);

    const float3 rawWarp = float3(wx, wy, wz);
    const float3 tangentWarp = rawWarp - unitDir * dot(unitDir, rawWarp);
    return normalize(unitDir + amplitude * tangentWarp);
}

internal float EvaluateSculptedDetailKm(in float3 warpedDir, in float baseElevKm, in float reliefKm)
{
    const bool coastalEnabled = (Globals.PlanetConfig.Flags & ShapingFlagCoastalNoiseEnabled) != 0u;
    const bool atollEnabled = (Globals.PlanetConfig.Flags & ShapingFlagAtollShapingEnabled) != 0u;
    if (!coastalEnabled && !atollEnabled)
    {
        return 0.0f;
    }

    if (baseElevKm < -3.2f && reliefKm < 0.25f)
    {
        return 0.0f;
    }

    float deltaKm = 0.0f;
    const float freq = max(Globals.PlanetConfig.NoiseFrequency, 0.5f);
    const uint seed = Globals.PlanetConfig.NoiseSeed;

    float swissVal = 0.0f;
    if (coastalEnabled && Globals.PlanetConfig.CoastalDetailKm > 0.0f)
    {
        Swiss swissRule;
        swissRule.gain = 0.52f;
        swissRule.warpStrength = 0.14f;
        swissRule.compoundingWarp = 0;
        swissRule.warpFalloff = 1;
        swissRule.smoothClamp = 1;

        Fractal<Simplex3, Swiss> swissField;
        swissField.rule = swissRule;
        swissField.frequency = freq;
        swissField.lacunarity = 2.05f;
        swissField.octaveCount = 5;
        swissField.seed = seed;
        swissField.rotateOctaves = 1;
        swissVal = swissField.eval(warpedDir);

        // Coastal fjords and fractal inlets peak near sea level; attenuate in deep ocean.
        const float coastProximity = exp(-0.30f * baseElevKm * baseElevKm);
        const float shelfWeight = max(coastProximity, smoothstep(-1.6f, 0.4f, baseElevKm) * 0.40f);
        deltaKm += Globals.PlanetConfig.CoastalDetailKm * shelfWeight * (swissVal - 0.12f);

        if (reliefKm > 0.05f || baseElevKm > -0.25f)
        {
            RidgedMulti ridgeRule;
            ridgeRule.offset = 1.0f;
            ridgeRule.gain = 2.0f;
            ridgeRule.spectralExponent = 0.9f;

            Fractal<Perlin3, RidgedMulti> ridgeField;
            ridgeField.rule = ridgeRule;
            ridgeField.frequency = freq * 1.45f;
            ridgeField.lacunarity = 2.1f;
            ridgeField.octaveCount = 4;
            ridgeField.seed = seed + 97u;
            ridgeField.rotateOctaves = 1;
            const float ridgeVal = ridgeField.eval(warpedDir);
            const float alpineWeight = saturate(reliefKm / 2.2f);
            deltaKm += Globals.PlanetConfig.CoastalDetailKm * (0.28f + 0.85f * alpineWeight) * max(ridgeVal, -0.30f);
        }
    }

    if (atollEnabled && Globals.PlanetConfig.AtollLagoonStrength > 0.0f &&
        baseElevKm > -0.85f && reliefKm < 2.2f)
    {
        Cellular3 cellField;
        cellField.frequency = freq * 2.35f;
        cellField.jitter = 0.85f;
        cellField.density = 1.4f;
        cellField.metric = k_CellularEuclidean;
        cellField.minkowskiExponent = 2.0f;
        cellField.output = k_CellularF1;
        cellField.seed = seed + 313u;

        // Warp cellular distance with Swiss fractal noise so lagoons form jagged embayments, not circular polka-dots.
        const float f1 = cellField.eval(warpedDir) + 0.14f * swissVal;
        const float mountainMask = 1.0f - smoothstep(0.65f, 1.8f, reliefKm);
        const float landMask = smoothstep(-0.65f, 0.35f, baseElevKm);
        const float lagoonMask = smoothstep(0.28f, 0.08f, f1) * saturate(0.55f - 0.65f * swissVal);
        const float rimWave = exp(-pow((f1 - 0.44f) / 0.13f, 2.0f));
        const float gapCarve = saturate(0.45f + 0.55f * swissVal);

        deltaKm += Globals.PlanetConfig.AtollLagoonStrength * mountainMask * landMask *
                   (-1.45f * lagoonMask + 0.40f * rimWave * gapCarve);
    }

    return deltaKm;
}

internal float3 SculptedAtollSurfaceColor(in float elevKm, in bool isContinental, in bool isSubduction, in float reliefKm)
{
    if ((Globals.PlanetConfig.Flags & ShapingFlagAtollShapingEnabled) == 0u)
    {
        return BathymetryTopographyColor(elevKm, isContinental, isSubduction, reliefKm);
    }

    float3 color;
    if (!isContinental && reliefKm > 0.45f)
    {
        return BathymetryTopographyColor(elevKm, isContinental, isSubduction, reliefKm);
    }
    else if (elevKm < 0.0f)
    {
        const float3 abyssal = float3(0.01f, 0.04f, 0.14f);
        const float3 deepBlue = float3(0.02f, 0.10f, 0.28f);
        const float3 shelf = float3(0.04f, 0.28f, 0.48f);
        const float3 lagoon = float3(0.10f, 0.52f, 0.64f);

        if (elevKm < -3.6f)
        {
            color = lerp(abyssal, deepBlue, saturate((elevKm + 6.0f) / 2.4f));
        }
        else if (elevKm < -1.0f)
        {
            color = lerp(deepBlue, shelf, saturate((elevKm + 3.6f) / 2.6f));
        }
        else
        {
            color = lerp(shelf, lagoon, saturate((elevKm + 1.0f) / 1.0f));
        }
    }
    else
    {
        const float3 littoral = float3(0.24f, 0.38f, 0.14f);
        const float3 lushForest = float3(0.14f, 0.34f, 0.12f);
        const float3 uplandOlive = float3(0.32f, 0.42f, 0.16f);
        const float3 highland = float3(0.56f, 0.48f, 0.28f);
        const float3 alpine = float3(0.52f, 0.44f, 0.38f);
        const float3 snow = float3(0.92f, 0.94f, 0.96f);

        if (elevKm < 0.35f)
        {
            color = lerp(littoral, lushForest, saturate(elevKm / 0.35f));
        }
        else if (elevKm < 1.3f)
        {
            color = lerp(lushForest, uplandOlive, saturate((elevKm - 0.35f) / 0.95f));
        }
        else if (elevKm < 2.8f)
        {
            color = lerp(uplandOlive, highland, saturate((elevKm - 1.3f) / 1.5f));
        }
        else if (elevKm < 5.0f)
        {
            color = lerp(highland, alpine, saturate((elevKm - 2.8f) / 2.2f));
        }
        else
        {
            color = lerp(alpine, snow, saturate((elevKm - 5.0f) / 2.5f));
        }
    }

    if (isSubduction)
    {
        color = lerp(color, float3(0.01f, 0.02f, 0.09f), 0.55f);
    }

    return color;
}

// ---- Atlas view (mode 7): a map for people. Modes 0 to 6 keep their colours, because the diagnostics scripts read them.
// The ramp is continuous in elevation (km): no band snaps, and the same colour always means the same height.
internal float3 AtlasRamp(in float elevKm)
{
    if (elevKm < 0.0f)
    {
        // deep navy at the abyss, to pale cyan on the shelf
        const float3 abyss = float3(0.03f, 0.07f, 0.20f);
        const float3 basin = float3(0.06f, 0.17f, 0.40f);
        const float3 slope = float3(0.12f, 0.33f, 0.58f);
        const float3 shelf = float3(0.36f, 0.64f, 0.78f);

        if (elevKm < -4.5f)
        {
            return lerp(abyss, basin, saturate((elevKm - Globals.PlanetConfig.AtlasLowestKm) / 2.0f));
        }

        if (elevKm < -1.5f)
        {
            return lerp(basin, slope, (elevKm + 4.5f) / 3.0f);
        }

        return lerp(slope, shelf, (elevKm + 1.5f) / 1.5f);
    }

    // green lowland, tan upland, brown mountains, grey rock, white above about 6 km
    const float3 lowland = float3(0.30f, 0.50f, 0.27f);
    const float3 plain = float3(0.55f, 0.62f, 0.36f);
    const float3 upland = float3(0.76f, 0.68f, 0.46f);
    const float3 mountain = float3(0.60f, 0.45f, 0.33f);
    const float3 rock = float3(0.66f, 0.63f, 0.61f);
    const float3 snow = float3(0.97f, 0.97f, 0.98f);

    if (elevKm < 0.6f)
    {
        return lerp(lowland, plain, elevKm / 0.6f);
    }

    if (elevKm < 1.8f)
    {
        return lerp(plain, upland, (elevKm - 0.6f) / 1.2f);
    }

    if (elevKm < 3.5f)
    {
        return lerp(upland, mountain, (elevKm - 1.8f) / 1.7f);
    }

    if (elevKm < 5.5f)
    {
        return lerp(mountain, rock, (elevKm - 3.5f) / 2.0f);
    }

    return lerp(rock, snow, saturate((elevKm - 5.5f) / 1.5f));
}

// coverage of a line at each multiple of `spacing`, for a field that changes by `perPixel` units in one pixel
internal float AtlasLineCoverage(in float value, in float spacing, in float perPixel, in float halfWidthPixels)
{
    const float offset = abs(frac(value / spacing + 0.5f) - 0.5f) * spacing;
    return 1.0f - smoothstep(halfWidthPixels, halfWidthPixels + 1.0f, offset / max(perPixel, 1.0e-6f));
}

// the scale bar: AtlasLowestKm .. AtlasHighestKm left to right, a tick every km, a tall white tick at sea level
internal bool AtlasScaleBar(in RenderMapParams view, in uint2 pixel, out float3 rgb)
{
    rgb = float3(0.0f, 0.0f, 0.0f);
    const uint barWidth = min(320u, view.Width / 3u);
    const uint left = 12u;
    const uint bottom = view.Height - 12u;
    const uint barTop = bottom - 10u;
    const uint tickTop = barTop - 6u;

    if (barWidth < 64u || pixel.x + 2u < left || pixel.x >= left + barWidth + 2u || pixel.y + 2u < tickTop || pixel.y >= bottom + 2u)
    {
        return false;
    }

    // a dark frame around the bar and its ticks
    rgb = float3(0.06f, 0.07f, 0.08f);

    if (pixel.x < left || pixel.x >= left + barWidth || pixel.y < tickTop || pixel.y >= bottom)
    {
        return true;
    }

    const float kmPerPixel = (Globals.PlanetConfig.AtlasHighestKm - Globals.PlanetConfig.AtlasLowestKm) / float(barWidth);
    const float elevKm = Globals.PlanetConfig.AtlasLowestKm + (float(pixel.x - left) + 0.5f) * kmPerPixel;

    if (pixel.y >= barTop)
    {
        rgb = AtlasRamp(elevKm);
        return true;
    }

    const float nearestKm = round(elevKm);
    const bool onTick = abs(elevKm - nearestKm) < 0.5f * kmPerPixel;

    if (onTick && nearestKm == 0.0f)
    {
        rgb = float3(1.0f, 1.0f, 1.0f);
    }
    else if (onTick && pixel.y >= tickTop + 3u)
    {
        rgb = float3(0.75f, 0.75f, 0.75f);
    }

    return true;
}

internal float3 RenderAtlas(in RenderMapParams view, in uint2 pixel, in float3 worldPoint, in float lat, in float lon)
{
    float3 scaleRgb;

    if (AtlasScaleBar(view, pixel, scaleRgb))
    {
        return scaleRgb;
    }

    float dEdU, dEdV;
    float3 tU, tV;
    const float4 s = SampleBilinearElevationAtPoint(worldPoint, view.Time, dEdU, dEdV, tU, tV);
    const float elevKm = s.x;
    const bool isLand = elevKm >= 0.0f;

    // the gradient in km for each radian of arc, in the world frame
    float3 gradWorld = float3(0.0f, 0.0f, 0.0f);
    const float3 perpA = cross(worldPoint, tU);
    const float3 perpB = cross(worldPoint, tV);
    const float det = dot(tU, perpB);

    if (abs(det) > 1e-12f)
    {
        gradWorld = (dEdU * perpB - dEdV * perpA) / det;
    }

    // hillshade: the cartographic convention, sun from the north-west, 45 degrees high
    const float3 refUp = (abs(worldPoint.z) < 0.999f) ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f);
    const float3 east = normalize(cross(refUp, worldPoint));
    const float3 north = cross(worldPoint, east);
    const float3 sun = normalize(-0.5f * east + 0.5f * north + 0.7071f * worldPoint);
    const float exaggeration = isLand ? Globals.PlanetConfig.AtlasLandExaggeration : Globals.PlanetConfig.AtlasSeaExaggeration;
    const float3 normal = normalize(worldPoint - exaggeration * gradWorld / Globals.PlanetConfig.PlanetRadiusKm);
    const float shade = clamp(dot(normal, sun) / dot(worldPoint, sun), 0.55f, 1.3f);
    float3 rgb = AtlasRamp(elevKm) * lerp(1.0f, shade, isLand ? 1.0f : 0.6f);

    // the vertical size of one pixel, in radians of arc
    const float pixelArc = Pi / float(view.Height);
    const float kmPerPixel = length(gradWorld) * pixelArc;

    // faint contours every km, then the coastline over them
    const float contour = AtlasLineCoverage(elevKm, 1.0f, kmPerPixel, 0.35f) * (abs(elevKm) > 0.5f ? 1.0f : 0.0f);
    rgb = lerp(rgb, rgb * 0.72f, contour * (isLand ? 0.55f : 0.35f));
    const float coast = 1.0f - smoothstep(0.6f, 1.6f, abs(elevKm) / max(kmPerPixel, 1.0e-6f));
    rgb = lerp(rgb, float3(0.08f, 0.09f, 0.10f), coast * 0.85f);

    // a faint graticule every 30 degrees, the equator a little stronger
    const float degreesPerPixel = 180.0f / float(view.Height);
    const float latDeg = lat * (180.0f / Pi);
    const float lonDeg = lon * (180.0f / Pi);
    const float latLine = AtlasLineCoverage(latDeg, 30.0f, degreesPerPixel, 0.25f);
    const float lonLine = AtlasLineCoverage(lonDeg, 30.0f, degreesPerPixel, 0.25f);
    const float equator = AtlasLineCoverage(latDeg, 180.0f, degreesPerPixel, 0.25f);
    rgb = lerp(rgb, float3(1.0f, 1.0f, 1.0f), max(max(latLine, lonLine) * 0.12f, equator * 0.25f));

    return rgb;
}

