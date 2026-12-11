module ddHealpix;

// HEALPix face map in float, for the GPU side of planet_geo (modules/PlanetGeo, README "GPU"). Face coordinates follow
// planet_geo: (face, x, y), x and y in [0, 1], along the face's HEALPix x and y axes.
//
// Two functions:
// - HealpixFaceToDirection: the absolute unit direction. Good for directions (normals, up, tile lookups), not for
//   positions: float steps at Earth radius are about 0.5 m.
// - HealpixFaceOffset: P(ref + delta) - P(ref) on the unit sphere, exact in float relative to |delta|, so a vertex
//   position is (the reference position from the CPU, in double, camera-relative) + radius * offset. Every term is
//   written as a difference that is small by itself (for example cos(a) - cos(b) = -2 sin((a + b) / 2) sin((a - b) / 2)),
//   so the error scales with the patch, not with the planet: about 2.4e-7 of the patch width.

internal static const float k_QuarterPi = 0.785398163397448;
internal static const float k_TwoThirds = 0.666666666666667;
internal static const uint k_ZoneNorth = 0u;
internal static const uint k_ZoneEquator = 1u;
internal static const uint k_ZoneSouth = 2u;

// the ring number of each face's south corner, and its longitude in eighths of a turn, both at Nside = 1
internal static const float k_FaceSouthRing[12] = { 2.0, 2.0, 2.0, 2.0, 3.0, 3.0, 3.0, 3.0, 4.0, 4.0, 4.0, 4.0 };
internal static const float k_FaceLongitude[12] = { 1.0, 3.0, 5.0, 7.0, 0.0, 2.0, 4.0, 6.0, 1.0, 3.0, 5.0, 7.0 };

public float3 HealpixFaceToDirection(uint face, float2 xy)
{
    const float ringFromNorth = k_FaceSouthRing[face] - xy.x - xy.y;
    float ringWidth = 1.0;
    float z = 0.0;
    float sinTheta = 0.0;

    if (ringFromNorth < 1.0 || ringFromNorth > 3.0)
    {
        ringWidth = (ringFromNorth < 1.0) ? ringFromNorth : 4.0 - ringFromNorth;
        const float fromPole = ringWidth * ringWidth / 3.0;
        z = (ringFromNorth < 1.0) ? 1.0 - fromPole : fromPole - 1.0;
        sinTheta = ringWidth * sqrt((2.0 - fromPole) / 3.0);
    }
    else
    {
        z = (2.0 - ringFromNorth) * k_TwoThirds;
        sinTheta = sqrt((1.0 - z) * (1.0 + z));
    }

    const float phi = (ringWidth < 1e-30) ? 0.0 : k_QuarterPi * (k_FaceLongitude[face] * ringWidth + xy.x - xy.y) / ringWidth;
    return float3(sinTheta * cos(phi), sinTheta * sin(phi), z);
}

// sin with a relative error bound for small angles. GPU sin often has only an absolute bound (about 2^-21 on NVIDIA),
// which is no bound at all for sin(1e-6). Below 0.25 the series to x^9 is exact to float (the next term is < 2e-13 x).
internal float SinRelative(float x)
{
    if (abs(x) >= 0.25)
    {
        return sin(x);
    }

    const float x2 = x * x;
    return x * (1.0 - x2 / 6.0 * (1.0 - x2 / 20.0 * (1.0 - x2 / 42.0 * (1.0 - x2 / 72.0))));
}

internal uint ZoneOf(uint face, float2 xy)
{
    const float ringFromNorth = k_FaceSouthRing[face] - xy.x - xy.y;

    if (ringFromNorth < 1.0)
    {
        return k_ZoneNorth;
    }

    return (ringFromNorth > 3.0) ? k_ZoneSouth : k_ZoneEquator;
}

// P(ref + delta) - P(ref), with ref and ref + delta in the same zone
internal float3 ZoneOffset(uint zone, uint face, float2 ref, float2 delta)
{
    const float longitude = k_FaceLongitude[face];
    const float acrossRef = ref.x - ref.y;
    const float acrossDelta = delta.x - delta.y;
    float sinThetaRef = 0.0;
    float sinThetaDelta = 0.0;
    float zDelta = 0.0;
    float phiRef = 0.0;
    float phiDelta = 0.0;

    if (zone == k_ZoneEquator)
    {
        // z is linear in x + y and phi in x - y; sin(theta) differences go through (zr^2 - z^2) / (s + sr)
        const float zRef = (2.0 - (k_FaceSouthRing[face] - ref.x - ref.y)) * k_TwoThirds;
        zDelta = (delta.x + delta.y) * k_TwoThirds;
        const float z = zRef + zDelta;
        sinThetaRef = sqrt((1.0 - zRef) * (1.0 + zRef));
        const float sinTheta = sqrt((1.0 - z) * (1.0 + z));
        sinThetaDelta = -zDelta * (z + zRef) / (sinTheta + sinThetaRef);
        phiRef = k_QuarterPi * (longitude + acrossRef);
        phiDelta = k_QuarterPi * acrossDelta;
    }
    else
    {
        // a polar cap: ringWidth n is the distance from the pole; sin(theta) = n g(n), g = sqrt((2 - n^2 / 3) / 3)
        const bool north = (zone == k_ZoneNorth);
        const float widthRef = north ? k_FaceSouthRing[face] - ref.x - ref.y : 4.0 - k_FaceSouthRing[face] + ref.x + ref.y;
        const float widthDelta = north ? -(delta.x + delta.y) : delta.x + delta.y;
        const float width = widthRef + widthDelta;
        const float gRef = sqrt((2.0 - widthRef * widthRef / 3.0) / 3.0);
        const float g = sqrt((2.0 - width * width / 3.0) / 3.0);
        const float gDelta = -widthDelta * (width + widthRef) / (9.0 * (g + gRef));
        sinThetaRef = widthRef * gRef;
        sinThetaDelta = widthDelta * g + widthRef * gDelta;
        const float fromPoleDelta = widthDelta * (width + widthRef) / 3.0;
        zDelta = north ? -fromPoleDelta : fromPoleDelta;
        phiRef = k_QuarterPi * (longitude + acrossRef / widthRef);

        // at the pole itself sin(theta) is 0 and phi does not matter
        phiDelta = (width < 1e-30) ? 0.0 : k_QuarterPi * (acrossDelta * widthRef - acrossRef * widthDelta) / (width * widthRef);
    }

    const float halfDelta = 0.5 * phiDelta;
    const float sinHalf = SinRelative(halfDelta);
    const float cosChange = -2.0 * sin(phiRef + halfDelta) * sinHalf;
    const float sinChange = 2.0 * cos(phiRef + halfDelta) * sinHalf;
    const float phi = phiRef + phiDelta;

    return float3((sinThetaDelta * cos(phi)) + (sinThetaRef * cosChange),
                  (sinThetaDelta * sin(phi)) + (sinThetaRef * sinChange),
                  zDelta);
}

// The reference must not be a face corner at a pole (use a patch centre). A step that crosses |z| = 2/3, where the map's
// derivative jumps, is split at the zone boundary, so each piece uses its own zone's formulas.
public float3 HealpixFaceOffset(uint face, float2 ref, float2 delta)
{
    const uint zoneRef = ZoneOf(face, ref);
    const uint zoneEnd = ZoneOf(face, ref + delta);

    if (zoneRef == zoneEnd)
    {
        return ZoneOffset(zoneRef, face, ref, delta);
    }

    const float ringRef = k_FaceSouthRing[face] - ref.x - ref.y;
    const float ringEnd = ringRef - delta.x - delta.y;
    const float boundary = (zoneRef == k_ZoneNorth || zoneEnd == k_ZoneNorth) ? 1.0 : 3.0;
    const float2 split = ref + delta * ((ringRef - boundary) / (ringRef - ringEnd));
    const float2 toSplit = split - ref;
    return ZoneOffset(zoneRef, face, ref, toSplit) + ZoneOffset(zoneEnd, face, split, delta - toSplit);
}
