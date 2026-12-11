implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;

// Renders the current plate simulation state to a 2D equirectangular RGBA8 storage texture
// for headless FrameCapture PNG dumps, debug layer inspection, and future interactive previews.
//
// RenderMapConstants.Mode:
//   0 = Elevation (bathymetry + topography + subduction trench tint)
//   1 = Plates    (distinct categorical color per plate ID + white overlap highlight)
//   2 = OceanAge  (spreading-ridge age heatmap; continents muted gray)
//   3 = Relief    (uplift relief heatmap in km)
//   4 = Fronts    (subduction red, collision yellow, nearest-front distance gradient)
//   5 = Voronoi   (world & plate Fibonacci cell hash to inspect sampling / stair-stepping)
//   6 = Plumes    (mantle hotspot conduits, thermal swell, and volcanic island/seamount track age)
//   7 = Atlas     (for people: one continuous elevation ramp, hillshade, coastline, contours, scale bar)
//   8 = Raw       (for scripts: elevation in R (high byte) and G (low byte), km = 22 * (R*256+G)/65535 - 11)
//   9 = Boundaries (the smoothed boundary motion class: closing red, spreading cyan, transform yellow)
//  10 = Tiles      (8x8 sparse crust pool tile IDs with Morton tile borders)
//  11 = Thickness  (crustal thickness T heatmap in km, normalized to ShapingConstants.MaxCrustThicknessKm)

// RenderMapConstants.Projection:
//   0 = Equirectangular (default)
//   1 = EqualEarth      (Savric et al. 2018 equal-area world map)
//   2 = Mollweide       (elliptical equal-area world map)
//   3 = Orthographic    (globe view centered on CenterLonRad, CenterLatRad)
//   4 = PolarNorth      (Lambert azimuthal equal-area northern hemisphere)
//   5 = PolarSouth      (Lambert azimuthal equal-area southern hemisphere)

struct RenderMapParams
{
    uint Width;
    uint Height;
    float Time;
    uint Mode;

    uint Projection;
    float CenterLonRad;
    float CenterLatRad;
    float Pad0;

    float CropMinU;
    float CropMinV;
    float CropMaxU;
    float CropMaxV;
};

ConstantBuffer<RenderMapParams> RenderMapConstants;
[ls_resource_tags("Access:WriteOnly")]
[format("rgba8")]
RWTexture2D<float4> MapOutput;

internal static const float Pi = 3.141592653589793f;
internal static const float TwoPi = 6.283185307179586f;

internal static const uint RenderModeElevation = 0u;
internal static const uint RenderModePlates    = 1u;
internal static const uint RenderModeOceanAge  = 2u;
internal static const uint RenderModeRelief    = 3u;
internal static const uint RenderModeFronts    = 4u;
internal static const uint RenderModeVoronoi   = 5u;
internal static const uint RenderModePlumes    = 6u;
internal static const uint RenderModeAtlas     = 7u;
internal static const uint RenderModeRaw       = 8u;
internal static const uint RenderModeBoundaries = 9u;
internal static const uint RenderModeTiles      = 10u;
internal static const uint RenderModeThickness  = 11u;
internal static const uint RenderModeBoundaryCells = 12u;

internal static const uint RenderProjectionEquirectangular = 0u;
internal static const uint RenderProjectionEqualEarth      = 1u;
internal static const uint RenderProjectionMollweide       = 2u;
internal static const uint RenderProjectionOrthographic    = 3u;
internal static const uint RenderProjectionPolarNorth      = 4u;
internal static const uint RenderProjectionPolarSouth      = 5u;

internal float WrapLongitude(in float lon)
{
    return lon - TwoPi * floor((lon + Pi) / TwoPi);
}

internal bool ProjectUvToSphere(in RenderMapParams view,
                                in float u,
                                in float v,
                                out float3 worldPoint,
                                out float lat,
                                out float lon)
{
    worldPoint = float3(1.0f, 0.0f, 0.0f);
    lat = 0.0f;
    lon = 0.0f;

    const uint projection = view.Projection;

    if (projection == RenderProjectionEquirectangular)
    {
        lon = WrapLongitude(view.CenterLonRad + (u - 0.5f) * TwoPi);
        lat = (0.5f - v) * Pi;
        float sinLat;
        float cosLat;
        float sinLon;
        float cosLon;
        sincos(lat, sinLat, cosLat);
        sincos(lon, sinLon, cosLon);
        worldPoint = float3(cosLat * cosLon, cosLat * sinLon, sinLat);
        return true;
    }

    const float mapAspect = float(view.Width) / max(float(view.Height), 1.0f);

    if (projection == RenderProjectionEqualEarth)
    {
        // Savric et al. (2018) Equal Earth equal-area pseudocylindrical projection.
        const float a1 = 1.340264f;
        const float a2 = -0.081106f;
        const float a3 = 0.000893f;
        const float a4 = 0.003796f;
        const float mFactor = 0.8660254037844386f;
        const float maxTheta = Pi / 3.0f;
        const float maxTheta2 = maxTheta * maxTheta;
        const float maxTheta6 = maxTheta2 * maxTheta2 * maxTheta2;
        const float yMax = maxTheta * (a1 + a2 * maxTheta2 + maxTheta6 * (a3 + a4 * maxTheta2));
        const float xMax = (4.0f * mFactor * Pi) / (3.0f * a1);
        const float projAspect = xMax / yMax;

        float nx = (u - 0.5f) * 2.0f;
        float ny = (0.5f - v) * 2.0f;

        if (mapAspect > projAspect)
        {
            nx *= mapAspect / projAspect;
        }
        else
        {
            ny *= projAspect / mapAspect;
        }

        const float x = nx * xMax;
        const float y = ny * yMax;

        if (abs(y) > yMax)
        {
            return false;
        }

        float theta = clamp(y / a1, -maxTheta, maxTheta);

        [unroll]
        for (uint iter = 0u; iter < 6u; ++iter)
        {
            const float t2 = theta * theta;
            const float t6 = t2 * t2 * t2;
            const float fVal = theta * (a1 + a2 * t2 + t6 * (a3 + a4 * t2)) - y;
            const float dfVal = a1 + 3.0f * a2 * t2 + t6 * (7.0f * a3 + 9.0f * a4 * t2);
            theta = clamp(theta - fVal / dfVal, -maxTheta, maxTheta);
        }

        const float t2 = theta * theta;
        const float t6 = t2 * t2 * t2;
        const float dfVal = a1 + 3.0f * a2 * t2 + t6 * (7.0f * a3 + 9.0f * a4 * t2);
        const float cosTheta = cos(theta);
        const float deltaLon = (3.0f * x * dfVal) / (4.0f * mFactor * max(cosTheta, 1.0e-6f));

        if (abs(deltaLon) > Pi)
        {
            return false;
        }

        const float sinLat = clamp(sin(theta) / mFactor, -1.0f, 1.0f);
        lat = asin(sinLat);
        lon = WrapLongitude(view.CenterLonRad + deltaLon);
        float sinLon;
        float cosLon;
        sincos(lon, sinLon, cosLon);
        const float cosLat = sqrt(max(1.0f - sinLat * sinLat, 0.0f));
        worldPoint = float3(cosLat * cosLon, cosLat * sinLon, sinLat);
        return true;
    }

    if (projection == RenderProjectionMollweide)
    {
        float nx = (u - 0.5f) * 2.0f;
        float ny = (0.5f - v) * 2.0f;

        if (mapAspect > 2.0f)
        {
            nx *= mapAspect * 0.5f;
        }
        else
        {
            ny *= 2.0f / mapAspect;
        }

        if (nx * nx + ny * ny > 1.0f)
        {
            return false;
        }

        const float theta = asin(clamp(ny, -1.0f, 1.0f));
        const float cosTheta = cos(theta);
        const float deltaLon = Pi * nx / max(cosTheta, 1.0e-6f);

        if (abs(deltaLon) > Pi)
        {
            return false;
        }

        const float sinLat = clamp((2.0f * theta + sin(2.0f * theta)) / Pi, -1.0f, 1.0f);
        lat = asin(sinLat);
        lon = WrapLongitude(view.CenterLonRad + deltaLon);
        float sinLon;
        float cosLon;
        sincos(lon, sinLon, cosLon);
        const float cosLat = sqrt(max(1.0f - sinLat * sinLat, 0.0f));
        worldPoint = float3(cosLat * cosLon, cosLat * sinLon, sinLat);
        return true;
    }

    float px = (u - 0.5f) * 2.0f;
    float py = (0.5f - v) * 2.0f;

    if (mapAspect > 1.0f)
    {
        px *= mapAspect;
    }
    else
    {
        py /= mapAspect;
    }

    const float r2 = px * px + py * py;

    if (r2 > 1.0f)
    {
        return false;
    }

    if (projection == RenderProjectionOrthographic)
    {
        const float pz = sqrt(max(1.0f - r2, 0.0f));
        float sinCLat;
        float cosCLat;
        float sinCLon;
        float cosCLon;
        sincos(view.CenterLatRad, sinCLat, cosCLat);
        sincos(view.CenterLonRad, sinCLon, cosCLon);
        const float3 forward = float3(cosCLat * cosCLon, cosCLat * sinCLon, sinCLat);
        const float3 refUp = (abs(forward.z) < 0.999f) ? float3(0.0f, 0.0f, 1.0f) : float3(0.0f, 1.0f, 0.0f);
        const float3 east = normalize(cross(refUp, forward));
        const float3 north = cross(forward, east);
        worldPoint = normalize(forward * pz + east * px + north * py);
        lat = asin(clamp(worldPoint.z, -1.0f, 1.0f));
        lon = atan2(worldPoint.y, worldPoint.x);
        return true;
    }

    // Lambert azimuthal equal-area hemisphere: zAbs = 1 - r^2 gives uniform area from pole (r=0) to equator (r=1).
    const float zAbs = 1.0f - r2;
    const float sinColat = sqrt(max(1.0f - zAbs * zAbs, 0.0f));
    const float phi = atan2(py, px) + view.CenterLonRad;
    float sinPhi;
    float cosPhi;
    sincos(phi, sinPhi, cosPhi);

    if (projection == RenderProjectionPolarNorth)
    {
        worldPoint = float3(sinColat * cosPhi, sinColat * sinPhi, zAbs);
    }
    else
    {
        worldPoint = float3(sinColat * cosPhi, -sinColat * sinPhi, -zAbs);
    }

    lat = asin(clamp(worldPoint.z, -1.0f, 1.0f));
    lon = atan2(worldPoint.y, worldPoint.x);
    return true;
}

