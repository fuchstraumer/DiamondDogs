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

internal float3 AtlasColor(float tVal, float volcVal, float seaLevelKm)
{
    // Airy isostasy: e = (T - 36) * 0.1515 on land, -4.0 km on ocean
    const float elev = (tVal > Uniforms.EpsKm)
        ? (tVal - Uniforms.T0Km) * (1.0f - 2800.0f / 3300.0f)
        : -4.0f;
    const float h = elev - seaLevelKm;

    if (h < 0.0f)
    {
        // Ocean / flooded shelf
        if (tVal > 5.0f)
        {
            const float shelf = saturate((tVal - 5.0f) / 25.0f);
            return lerp(float3(0.08f, 0.22f, 0.42f), float3(0.28f, 0.56f, 0.72f), shelf);
        }

        return float3(0.05f, 0.14f, 0.30f);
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

    // Subtle volcanic tint
    const float volcFrac = (tVal > 1.0f) ? saturate(volcVal / tVal * 2.5f) : 0.0f;
    return lerp(col, float3(0.85f, 0.22f, 0.14f), volcFrac * 0.55f);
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

[shader("compute")]
[numthreads(16, 16, 1)]
void RenderSheetCS(uint3 tid : SV_DispatchThreadID, uniform float4 sheetParams)
{
    // sheetParams: x = width, y = height, z = seaLevelKm, w = mode (0 = equirect 2x2, 1 = polar 2x2)
    const uint width = uint(sheetParams.x);
    const uint height = uint(sheetParams.y);
    const float seaLevelKm = sheetParams.z;
    const bool polarMode = (sheetParams.w > 0.5f);

    if (tid.x >= width || tid.y >= height)
    {
        return;
    }

    const uint halfW = width >> 1u;
    const uint halfH = height >> 1u;

    // 2px dark divider between the 4 panels
    if (tid.x == halfW || tid.x + 1u == halfW || tid.y == halfH || tid.y + 1u == halfH)
    {
        SheetImageOut[tid.xy] = float4(0.02f, 0.02f, 0.03f, 1.0f);
        return;
    }

    const uint qx = (tid.x >= halfW) ? 1u : 0u;
    const uint qy = (tid.y >= halfH) ? 1u : 0u;
    const uint lx = tid.x - qx * halfW;
    const uint ly = tid.y - qy * halfH;

    float3 dir = float3(0.0f, 0.0f, 1.0f);
    float lon = 0.0f;
    float lat = 0.0f;

    if (polarMode)
    {
        // Orthographic hemispheres: left = North (+Z), right = South (-Z)
        const float aspect = float(halfW) / float(halfH);
        const float px = ((float(lx) + 0.5f) / float(halfW) * 2.0f - 1.0f) * aspect;
        const float py = 1.0f - (float(ly) + 0.5f) / float(halfH) * 2.0f;
        const float r2 = px * px + py * py;

        if (r2 > 1.0f)
        {
            SheetImageOut[tid.xy] = float4(0.03f, 0.03f, 0.05f, 1.0f);
            return;
        }

        const float pz = sqrt(max(0.0f, 1.0f - r2));
        const float hemi = (qx == 0u) ? 1.0f : -1.0f;
        dir = float3(px, py * hemi, pz * hemi);
        lon = atan2(dir.y, dir.x);
        lat = asin(clamp(dir.z, -1.0f, 1.0f));
    }
    else
    {
        // Equirectangular projection: lon in [-pi, pi], lat in [pi/2, -pi/2]
        const float u = (float(lx) + 0.5f) / float(halfW);
        const float v = (float(ly) + 0.5f) / float(halfH);
        lon = (u - 0.5f) * k_TwoPi;
        lat = (0.5f - v) * k_Pi;

        float sinLat, cosLat, sinLon, cosLon;
        sincos(lat, sinLat, cosLat);
        sincos(lon, sinLon, cosLon);
        dir = float3(cosLat * cosLon, cosLat * sinLon, sinLat);
    }

    const uint pix = HealpixVecToPix(dir, Uniforms.Order);
    const float tVal = ThicknessIn[pix];
    const float volcVal = VolcIn[pix];
    const float traitMass = TraitIn[pix];
    const float edot = EdotIn[pix];
    const float speed = length(VelIn[pix].xyz);

    float3 rgb = float3(0.0f, 0.0f, 0.0f);

    if (polarMode)
    {
        rgb = (qy == 0u) ? AtlasColor(tVal, volcVal, seaLevelKm) : ThicknessColor(tVal);
    }
    else if (qx == 0u && qy == 0u)
    {
        rgb = AtlasColor(tVal, volcVal, seaLevelKm);
    }
    else if (qx == 1u && qy == 0u)
    {
        rgb = ThicknessColor(tVal);
    }
    else if (qx == 0u && qy == 1u)
    {
        rgb = TraitColor(tVal, traitMass, speed);
    }
    else
    {
        rgb = EdotColor(tVal, edot);
    }

    // Subtle 30-degree graticule
    const float lonDeg = abs(lon * (180.0f / k_Pi));
    const float latDeg = abs(lat * (180.0f / k_Pi));
    const float lonGrid = abs(frac(lonDeg / 30.0f + 0.5f) - 0.5f) * 30.0f;
    const float latGrid = abs(frac(latDeg / 30.0f + 0.5f) - 0.5f) * 30.0f;

    if (lonGrid < 0.35f || latGrid < 0.35f)
    {
        rgb = lerp(rgb, float3(1.0f, 1.0f, 1.0f), 0.12f);
    }

    SheetImageOut[tid.xy] = float4(saturate(rgb), 1.0f);
}

