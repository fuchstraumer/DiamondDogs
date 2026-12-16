implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// 8. GPU Diagnostic Sheet Renderer (Equirectangular 2x2 Sheet for FrameCapture)
// =============================================================================

internal uint SpreadBits16(uint value)
{
    value &= 0x0000FFFFu;
    value = (value | (value << 8u)) & 0x00FF00FFu;
    value = (value | (value << 4u)) & 0x0F0F0F0Fu;
    value = (value | (value << 2u)) & 0x33333333u;
    value = (value | (value << 1u)) & 0x55555555u;
    return value;
}

// Polar-safe nested HEALPix lookup (Gorski et al. 2005, ApJ 622:759).
internal uint HealpixVecToPix(float3 dir, uint order)
{
    const uint sideLength = 1u << order;
    const int sideLengthSigned = int(sideLength);
    const int maxCoord = sideLengthSigned - 1;
    const float absZ = abs(dir.z);

    float phi = atan2(dir.y, dir.x);

    if (phi < 0.0f)
    {
        phi += k_TwoPi;
    }

    const float quarterTurns = min(phi * k_InvHalfPi, 3.9999995f);

    uint baseFace = 0u;
    uint faceX = 0u;
    uint faceY = 0u;

    if (absZ <= 0.66666666667f)
    {
        const float beltAlong = float(sideLength) * (0.5f + quarterTurns);
        const float beltAcross = float(sideLength) * dir.z * 0.75f;
        const int diagDescending = int(beltAlong - beltAcross);
        const int diagAscending = int(beltAlong + beltAcross);
        const int descendingBand = diagDescending >> int(order);
        const int ascendingBand = diagAscending >> int(order);

        if (descendingBand == ascendingBand)
        {
            baseFace = uint(descendingBand | 4);
        }
        else if (descendingBand < ascendingBand)
        {
            baseFace = uint(descendingBand);
        }
        else
        {
            baseFace = uint(ascendingBand + 8);
        }

        faceX = uint(diagAscending & maxCoord);
        faceY = uint(sideLengthSigned - (diagDescending & maxCoord) - 1);
    }
    else
    {
        const int polarQuadrant = min(int(quarterTurns), 3);
        const float quadrantFraction = quarterTurns - float(polarQuadrant);
        const float oneMinusAbsZ = (dir.x * dir.x + dir.y * dir.y) / (1.0f + absZ);
        const float polarRadialPixels = float(sideLength) * sqrt(max(0.0f, 3.0f * oneMinusAbsZ));
        const int clockwiseOffset = min(int(quadrantFraction * polarRadialPixels), maxCoord);
        const int counterClockwiseOffset = min(int((1.0f - quadrantFraction) * polarRadialPixels), maxCoord);

        if (dir.z >= 0.0f)
        {
            baseFace = uint(polarQuadrant);
            faceX = uint(sideLengthSigned - counterClockwiseOffset - 1);
            faceY = uint(sideLengthSigned - clockwiseOffset - 1);
        }
        else
        {
            baseFace = uint(polarQuadrant + 8);
            faceX = uint(clockwiseOffset);
            faceY = uint(counterClockwiseOffset);
        }
    }

    return (baseFace << (2u * order)) | SpreadBits16(faceX) | (SpreadBits16(faceY) << 1u);
}

internal float3 AtlasColor(float tVal, float volcVal, float lipVal, float oceanElevKm, float flexOffsetKm, float dynTopoKm, float seaLevelKm)
{
    // Smooth blend from Parsons-Sclater seafloor + buoyant seamount relief (T = 0) to continental Airy isostasy (T >= 20 km)
    const float elevPerT = 1.0f - 2800.0f / 3300.0f;
    const float airyElev = (tVal - Uniforms.T0Km) * elevPerT;
    const float seamountElev = oceanElevKm + tVal * elevPerT;
    const float elev = lerp(seamountElev, airyElev, smoothstep(0.0f, 20.0f, tVal)) + flexOffsetKm + dynTopoKm;
    const float h = elev - seaLevelKm;
    const uint palette = Uniforms.Flags & 0xFFu;

    if (palette == 1u)
    {
        // Steppes key-art palette: steel-blue inland seas, warm ochre/golden straw plains, cool slate-grey inselbergs
        if (h < 0.0f)
        {
            const float bathy = saturate((elev + 8.5f) / 8.0f);
            return lerp(float3(0.03f, 0.06f, 0.14f), float3(0.32f, 0.48f, 0.60f), bathy);
        }

        const float s = saturate(h / 4.5f);
        float3 col;

        if (s < 0.18f)
        {
            col = lerp(float3(0.64f, 0.44f, 0.18f), float3(0.76f, 0.62f, 0.30f), s / 0.18f);
        }
        else if (s < 0.42f)
        {
            col = lerp(float3(0.76f, 0.62f, 0.30f), float3(0.56f, 0.50f, 0.36f), (s - 0.18f) / 0.24f);
        }
        else if (s < 0.72f)
        {
            col = lerp(float3(0.56f, 0.50f, 0.36f), float3(0.33f, 0.36f, 0.42f), (s - 0.42f) / 0.30f);
        }
        else
        {
            col = lerp(float3(0.33f, 0.36f, 0.42f), float3(0.72f, 0.75f, 0.80f), (s - 0.72f) / 0.28f);
        }

        const float nonLipVolc = max(volcVal - lipVal, 0.0f);
        const float volcFrac = (tVal > 1.0f) ? saturate(nonLipVolc / tVal * 2.5f) : 0.0f;
        col = lerp(col, float3(0.36f, 0.22f, 0.16f), volcFrac * 0.45f);
        const float lipFrac = saturate(lipVal / 6.0f);
        return lerp(col, float3(0.24f, 0.22f, 0.21f), lipFrac * 0.55f);
    }

    if (h < 0.0f)
    {
        const float bathy = saturate((elev + 8.5f) / 8.0f);
        return lerp(float3(0.02f, 0.06f, 0.16f), float3(0.28f, 0.56f, 0.72f), bathy);
    }

    // Hypsometric land ramp (0..5 km)
    const float s = saturate(h / 4.5f);
    float3 col;

    if (s < 0.22f)
    {
        col = lerp(float3(0.22f, 0.48f, 0.24f), float3(0.54f, 0.66f, 0.34f), s / 0.22f);
    }
    else if (s < 0.55f)
    {
        col = lerp(float3(0.54f, 0.66f, 0.34f), float3(0.68f, 0.52f, 0.34f), (s - 0.22f) / 0.33f);
    }
    else if (s < 0.85f)
    {
        col = lerp(float3(0.68f, 0.52f, 0.34f), float3(0.55f, 0.44f, 0.38f), (s - 0.55f) / 0.30f);
    }
    else
    {
        col = lerp(float3(0.55f, 0.44f, 0.38f), float3(0.95f, 0.95f, 0.97f), (s - 0.85f) / 0.15f);
    }

    // Subtle volcanic tint (non-LIP arcs/shields in dark volcanic brown; flood-basalt traps in dark charcoal basalt)
    const float nonLipVolc = max(volcVal - lipVal, 0.0f);
    const float volcFrac = (tVal > 1.0f) ? saturate(nonLipVolc / tVal * 2.0f) : 0.0f;
    col = lerp(col, float3(0.38f, 0.28f, 0.24f), volcFrac * 0.48f);
    const float lipFrac = saturate(lipVal / 6.0f);
    return lerp(col, float3(0.26f, 0.24f, 0.26f), lipFrac * 0.55f);
}

internal float3 ThicknessColor(float tVal)
{
    const float s = saturate(tVal / 65.0f);
    const float3 c0 = float3(0.05f, 0.06f, 0.14f);
    const float3 c1 = float3(0.18f, 0.32f, 0.58f);
    const float3 c2 = float3(0.24f, 0.68f, 0.56f);
    const float3 c3 = float3(0.92f, 0.78f, 0.24f);
    const float3 c4 = float3(0.95f, 0.25f, 0.15f);

    if (s < 0.25f)
    {
        return lerp(c0, c1, s * 4.0f);
    }

    if (s < 0.50f)
    {
        return lerp(c1, c2, (s - 0.25f) * 4.0f);
    }

    if (s < 0.75f)
    {
        return lerp(c2, c3, (s - 0.50f) * 4.0f);
    }

    return lerp(c3, c4, (s - 0.75f) * 4.0f);
}

internal float3 TraitColor(float tVal, float traitMass, float speed)
{
    if (tVal <= Uniforms.EpsKm)
    {
        const float sp = saturate(speed / 60.0f);
        return lerp(float3(0.04f, 0.08f, 0.16f), float3(0.10f, 0.18f, 0.32f), sp);
    }

    const float tr = clamp(traitMass / max(tVal, k_TracerFloor), -1.0f, 1.0f);

    if (tr >= 0.0f)
    {
        return lerp(float3(0.62f, 0.62f, 0.60f), float3(0.92f, 0.66f, 0.18f), tr);
    }

    return lerp(float3(0.62f, 0.62f, 0.60f), float3(0.24f, 0.56f, 0.90f), -tr);
}

internal float3 EdotColor(float tVal, float edot)
{
    if (tVal <= Uniforms.EpsKm)
    {
        return float3(0.04f, 0.05f, 0.09f);
    }

    const float s = saturate(edot / 0.08f);
    const float3 c0 = float3(0.14f, 0.14f, 0.18f);
    const float3 c1 = float3(0.75f, 0.22f, 0.38f);
    const float3 c2 = float3(0.99f, 0.88f, 0.32f);

    if (s < 0.5f)
    {
        return lerp(c0, c1, s * 2.0f);
    }

    return lerp(c1, c2, (s - 0.5f) * 2.0f);
}

// The sheet is a 3 x 2 grid of panels. Equirectangular mode:
//   Atlas      Thickness     Mantle
//   Trait      Strain rate   Motion
// Polar mode (orthographic hemispheres, N = +Z):
//   Atlas N    Atlas S       Mantle N
//   Motion N   Motion S      Mantle S
static const uint k_PanelAtlas = 0u;
static const uint k_PanelThickness = 1u;
static const uint k_PanelMantle = 2u;
static const uint k_PanelTrait = 3u;
static const uint k_PanelEdot = 4u;
static const uint k_PanelMotion = 5u;

static const float k_ArrowCellPx = 24.0f;
static const float k_ArrowFullSpeedKmPerMy = 50.0f;
static const float k_ArrowMinLengthPx = 2.0f;

// One point of a panel: its direction on the sphere and the world vectors of its screen axes (x right, y up).
struct PanelPoint
{
    bool Valid;
    float3 Dir;
    float3 ScreenX;
    float3 ScreenY;
    float Lon;
    float Lat;
};

internal PanelPoint PanelPointAt(float2 local, float2 panelSize, bool polarMode, float hemi)
{
    PanelPoint here;
    here.Valid = true;
    here.Dir = float3(0.0f, 0.0f, 1.0f);
    here.ScreenX = float3(1.0f, 0.0f, 0.0f);
    here.ScreenY = float3(0.0f, 1.0f, 0.0f);
    here.Lon = 0.0f;
    here.Lat = 0.0f;

    if (polarMode)
    {
        const float aspect = panelSize.x / panelSize.y;
        const float px = (local.x / panelSize.x * 2.0f - 1.0f) * aspect;
        const float py = 1.0f - local.y / panelSize.y * 2.0f;
        const float r2 = px * px + py * py;

        if (r2 > 1.0f)
        {
            here.Valid = false;
            return here;
        }

        const float pz = sqrt(max(0.0f, 1.0f - r2));
        here.Dir = float3(px, py * hemi, pz * hemi);
        here.ScreenY = float3(0.0f, hemi, 0.0f);
        here.Lon = atan2(here.Dir.y, here.Dir.x);
        here.Lat = asin(clamp(here.Dir.z, -1.0f, 1.0f));
        return here;
    }

    here.Lon = (local.x / panelSize.x - 0.5f) * k_TwoPi;
    here.Lat = (0.5f - local.y / panelSize.y) * k_Pi;

    float sinLat, cosLat, sinLon, cosLon;
    sincos(here.Lat, sinLat, cosLat);
    sincos(here.Lon, sinLon, cosLon);
    here.Dir = float3(cosLat * cosLon, cosLat * sinLon, sinLat);
    here.ScreenX = float3(-sinLon, cosLon, 0.0f);
    here.ScreenY = float3(-sinLat * cosLon, -sinLat * sinLon, cosLat);
    return here;
}

internal bool IsAboveSea(float tVal, float oceanElevKm, float dynTopoKm, float seaLevelKm)
{
    const float elevPerT = 1.0f - 2800.0f / 3300.0f;
    const float airyElev = (tVal - Uniforms.T0Km) * elevPerT;
    const float seamountElev = oceanElevKm + tVal * elevPerT;
    const float elev = lerp(seamountElev, airyElev, smoothstep(0.0f, 20.0f, tVal)) + dynTopoKm;
    return elev >= seaLevelKm;
}

internal float DistanceToSegment(float2 p, float2 a, float2 b)
{
    const float2 ab = b - a;
    const float t = saturate(dot(p - a, ab) / max(dot(ab, ab), k_SmallEps));
    return length(p - (a + t * ab));
}

// Arrow coverage (0..1) at a pixel for the vector field at the centre of its arrow cell. useVel selects the crust
// velocity; otherwise the mantle drive.
internal float ArrowCoverage(float2 local, float2 panelSize, bool polarMode, float hemi, bool useVel)
{
    const float2 cellCentre = (floor(local / k_ArrowCellPx) + 0.5f) * k_ArrowCellPx;
    const PanelPoint centre = PanelPointAt(cellCentre, panelSize, polarMode, hemi);

    if (!centre.Valid)
    {
        return 0.0f;
    }

    const uint pix = HealpixVecToPix(centre.Dir, Uniforms.Order);
    const float3 field = useVel ? VelIn[pix].xyz : DriveIn[pix].xyz;
    const float2 screen = float2(dot(field, centre.ScreenX), -dot(field, centre.ScreenY));
    const float speed = length(screen);
    const float arrowLength = 0.9f * k_ArrowCellPx * saturate(speed / k_ArrowFullSpeedKmPerMy);

    if (arrowLength < k_ArrowMinLengthPx)
    {
        return 0.0f;
    }

    const float2 along = screen / speed;
    const float2 tip = cellCentre + 0.5f * arrowLength * along;
    const float2 tail = cellCentre - 0.5f * arrowLength * along;
    const float headLength = min(0.4f * arrowLength, 7.0f);
    const float2 side = float2(-along.y, along.x);
    const float2 headA = tip - headLength * (0.87f * along + 0.5f * side);
    const float2 headB = tip - headLength * (0.87f * along - 0.5f * side);

    const float dist = min(DistanceToSegment(local, tail, tip),
                           min(DistanceToSegment(local, tip, headA), DistanceToSegment(local, tip, headB)));
    return saturate(1.5f - dist);
}

internal bool IsCoast(float2 local, float2 panelSize, bool polarMode, float hemi, bool land, float seaLevelKm, float dynTopoMean)
{
    const PanelPoint right = PanelPointAt(local + float2(1.0f, 0.0f), panelSize, polarMode, hemi);
    const PanelPoint below = PanelPointAt(local + float2(0.0f, 1.0f), panelSize, polarMode, hemi);
    const uint rightPix = right.Valid ? HealpixVecToPix(right.Dir, Uniforms.Order) : 0u;
    const uint belowPix = below.Valid ? HealpixVecToPix(below.Dir, Uniforms.Order) : 0u;
    const bool rightLand = right.Valid && IsAboveSea(ThicknessIn[rightPix], OceanElevIn[rightPix], DynamicTopoIn[rightPix] - dynTopoMean, seaLevelKm);
    const bool belowLand = below.Valid && IsAboveSea(ThicknessIn[belowPix], OceanElevIn[belowPix], DynamicTopoIn[belowPix] - dynTopoMean, seaLevelKm);
    return (right.Valid && rightLand != land) || (below.Valid && belowLand != land);
}

internal float3 MantleColor(float sourceMap, bool land)
{
    const float3 neutral = land ? float3(0.36f, 0.36f, 0.38f) : float3(0.24f, 0.24f, 0.27f);
    const float3 upwelling = float3(0.86f, 0.36f, 0.24f);
    const float3 downwelling = float3(0.24f, 0.46f, 0.88f);
    return (sourceMap >= 0.0f) ? lerp(neutral, upwelling, sourceMap) : lerp(neutral, downwelling, -sourceMap);
}

[shader("compute")]
[numthreads(16, 16, 1)]
void RenderSheetCS(uint3 tid : SV_DispatchThreadID, uniform float4 sheetParams, uniform float dynTopoMean)
{
    // sheetParams: x = width, y = height, z = seaLevelKm, w = mode (0 = equirectangular, 1 = polar)
    const uint width = uint(sheetParams.x);
    const uint height = uint(sheetParams.y);
    const float seaLevelKm = sheetParams.z;
    const bool polarMode = (sheetParams.w > 0.5f);

    if (tid.x >= width || tid.y >= height)
    {
        return;
    }

    const uint panelW = width / 3u;
    const uint panelH = height >> 1u;
    const uint column = min(tid.x / panelW, 2u);
    const uint row = min(tid.y / panelH, 1u);
    const uint lx = tid.x - column * panelW;
    const uint ly = tid.y - row * panelH;

    // 2px dark divider between the panels
    if ((column > 0u && lx < 1u) || lx + 1u >= panelW || (row > 0u && ly < 1u) || ly + 1u >= panelH)
    {
        SheetImageOut[tid.xy] = float4(0.02f, 0.02f, 0.03f, 1.0f);
        return;
    }

    uint panel = row * 3u + column;
    float hemi = 1.0f;

    if (polarMode)
    {
        const uint polarPanels[6] = { k_PanelAtlas, k_PanelAtlas, k_PanelMantle, k_PanelMotion, k_PanelMotion, k_PanelMantle };
        const float polarHemi[6] = { 1.0f, -1.0f, 1.0f, 1.0f, -1.0f, -1.0f };
        hemi = polarHemi[panel];
        panel = polarPanels[panel];
    }

    const float2 panelSize = float2(float(panelW), float(panelH));
    const float2 local = float2(float(lx), float(ly)) + 0.5f;
    const PanelPoint here = PanelPointAt(local, panelSize, polarMode, hemi);

    if (!here.Valid)
    {
        SheetImageOut[tid.xy] = float4(0.03f, 0.03f, 0.05f, 1.0f);
        return;
    }

    const uint pix = HealpixVecToPix(here.Dir, Uniforms.Order);
    const float tVal = ThicknessIn[pix];
    const float volcVal = VolcIn[pix];
    const float lipVal = LipIn[pix];
    const float oceanElevKm = OceanElevIn[pix];
    const float flexOffsetKm = FlexureOffsetIn[pix];
    const float dynTopoKm = DynamicTopoIn[pix] - dynTopoMean;
    const bool land = IsAboveSea(tVal, oceanElevKm, dynTopoKm, seaLevelKm);

    float3 rgb = float3(0.0f, 0.0f, 0.0f);

    switch (panel)
    {
    case k_PanelAtlas:
        rgb = AtlasColor(tVal, volcVal, lipVal, oceanElevKm, flexOffsetKm, dynTopoKm, seaLevelKm);
        break;
    case k_PanelThickness:
        rgb = ThicknessColor(tVal);
        break;
    case k_PanelMantle:
        rgb = MantleColor(DriveIn[pix].w, land);
        break;
    case k_PanelTrait:
        rgb = TraitColor(tVal, TraitIn[pix], length(VelIn[pix].xyz));
        break;
    case k_PanelEdot:
        rgb = EdotColor(tVal, EdotIn[pix]);
        break;
    default:
        rgb = 0.6f * AtlasColor(tVal, volcVal, lipVal, oceanElevKm, flexOffsetKm, dynTopoKm, seaLevelKm);
        break;
    }

    // Subtle 30-degree graticule
    const float lonDeg = abs(here.Lon * (180.0f / k_Pi));
    const float latDeg = abs(here.Lat * (180.0f / k_Pi));
    const float lonGrid = abs(frac(lonDeg / 30.0f + 0.5f) - 0.5f) * 30.0f;
    const float latGrid = abs(frac(latDeg / 30.0f + 0.5f) - 0.5f) * 30.0f;

    if (lonGrid < 0.35f || latGrid < 0.35f)
    {
        rgb = lerp(rgb, float3(1.0f, 1.0f, 1.0f), 0.12f);
    }

    // Mantle and motion panels: coastlines and flow arrows (the mantle drive, or the crust velocity)
    if (panel == k_PanelMantle || panel == k_PanelMotion)
    {
        if (IsCoast(local, panelSize, polarMode, hemi, land, seaLevelKm, dynTopoMean))
        {
            rgb = lerp(rgb, float3(0.95f, 0.93f, 0.85f), 0.85f);
        }

        const bool useVel = (panel == k_PanelMotion);
        const float coverage = ArrowCoverage(local, panelSize, polarMode, hemi, useVel);
        const float arrowAlpha = (useVel && !land) ? 0.45f : 0.95f;
        rgb = lerp(rgb, float3(0.98f, 0.98f, 0.98f), coverage * arrowAlpha);
    }

    SheetImageOut[tid.xy] = float4(saturate(rgb), 1.0f);
}

