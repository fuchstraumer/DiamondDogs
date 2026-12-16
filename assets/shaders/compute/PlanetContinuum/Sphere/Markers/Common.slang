implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// Sparse 8x8 Tiled Marker-in-Cell: Constants, Packing, and Tangent-Frame Math
// =============================================================================

static const uint k_MarkerTileShift = 6u;
static const uint k_MarkerTileCells = 64u;
static const uint k_MarkerTileCapacity = 512u;
static const uint k_MarkerNoTile = 0xFFFFFFFFu;
static const uint k_MarkerAliveBit = 0x10u;
static const uint k_MarkerFamilyMask = 0x0Fu;
static const uint k_MarkerFamilyCount = 7u;
static const uint k_MarkerMinPerCell = 3u;
static const uint k_MarkerSeedPerCell = 4u;
static const uint k_MarkerMaxPerCell = 8u;

static const int k_AllocSlotFreeTop = 0;
static const int k_AllocSlotOverflow = 1;
static const int k_AllocSlotMigrateCount = 2;
static const uint k_AllocFreeBase = 3u;

static const float k_MarkerSeedThickKm = 0.5f;
static const float k_MarkerAliveThickKm = 0.25f;

// Stiffness trait per rock_family (contract v2 order: mafic_volcanic, felsic_volcanic, granitic,
// sandstone, shale_slate, limestone, metamorphic). Single source of truth for Trait (LD3).
static const float k_FamilyStiffness[7] =
{
    0.85f,  // 0: mafic_volcanic (flood basalt / LIP / mafic underplate)
    0.25f,  // 1: felsic_volcanic (arc volcanics / calderas)
    0.85f,  // 2: granitic (craton shields / granitoid batholiths)
    -0.60f, // 3: sandstone
    -0.70f, // 4: shale_slate (weak mobile margin / mudstone)
    -0.30f, // 5: limestone
    0.10f,  // 6: metamorphic (deformed basement)
};

groupshared uint gs_MarkerKeys[k_MarkerTileCapacity];
groupshared uint gs_CellStart[k_MarkerTileCells];
groupshared uint gs_CellEnd[k_MarkerTileCells];
groupshared uint gs_CellProtoSlot[k_MarkerTileCells];
groupshared uint gs_TilePrefix[k_MarkerTileCells];
groupshared uint gs_TileScratch[4];

internal float2 OctEncode(float3 p)
{
    const float invL1 = 1.0f / max(abs(p.x) + abs(p.y) + abs(p.z), k_SmallEps);
    float2 o = p.xy * invL1;

    if (p.z < 0.0f)
    {
        const float2 signs = float2((o.x >= 0.0f) ? 1.0f : -1.0f, (o.y >= 0.0f) ? 1.0f : -1.0f);
        o = (1.0f - abs(o.yx)) * signs;
    }

    return o;
}

internal float3 OctDecode(float2 o)
{
    const float z = 1.0f - abs(o.x) - abs(o.y);
    float2 xy = o;

    if (z < 0.0f)
    {
        const float2 signs = float2((o.x >= 0.0f) ? 1.0f : -1.0f, (o.y >= 0.0f) ? 1.0f : -1.0f);
        xy = (1.0f - abs(o.yx)) * signs;
    }

    return normalize(float3(xy.x, xy.y, z));
}

// Deterministic 6-face cube tangent basis (singularity-free everywhere on the unit sphere).
internal void CubeTangentBasis(float3 p, out float3 t1, out float3 t2)
{
    const float3 ap = abs(p);
    const bool yDominant = (ap.y >= ap.x) && (ap.y >= ap.z);
    const float3 refUp = yDominant ? float3(0.0f, 0.0f, 1.0f) : float3(0.0f, 1.0f, 0.0f);
    t1 = normalize(cross(refUp, p));
    t2 = cross(p, t1);
}

// Exact minimal-rotation parallel transport of a tangent vector from unit p0 to unit p1.
internal float3 ParallelTransport(float3 v, float3 p0, float3 p1)
{
    const float denom = max(1.0f + dot(p0, p1), 1e-4f);
    float3 vNew = v - (dot(v, p1) / denom) * (p0 + p1);
    return ProjectTangent(vNew, p1);
}

internal uint PackMarkerHalfs(float resurfaceTimeMy, float lipKm)
{
    const uint lo = f32tof16(max(resurfaceTimeMy, 0.0f));
    const uint hi = f32tof16(max(lipKm, 0.0f));
    return (lo & 0xFFFFu) | ((hi & 0xFFFFu) << 16u);
}

internal float UnpackResurfaceTimeMy(uint packedHalfs)
{
    return f16tof32(packedHalfs & 0xFFFFu);
}

internal float UnpackLipKm(uint packedHalfs)
{
    return f16tof32((packedHalfs >> 16u) & 0xFFFFu);
}

internal uint PackMarkerMeta(uint rockFamily, bool alive)
{
    return (rockFamily & k_MarkerFamilyMask) | (alive ? k_MarkerAliveBit : 0u);
}

internal uint HashUint(uint x)
{
    x ^= x >> 16u;
    x *= 0x7FEB352Du;
    x ^= x >> 15u;
    x *= 0x846CA68Bu;
    x ^= x >> 16u;
    return x;
}

internal float3 JitterCellPosition(uint cellIdx, uint slotSeed, float3 cellCenter)
{
    float3 b1, b2;
    BuildTangentBasis(cellCenter, b1, b2);
    const uint h1 = HashUint(cellIdx * 747796405u + slotSeed * 2891336453u + 1u);
    const uint h2 = HashUint(h1 ^ 0x9E3779B9u);
    const float u = (float(h1 & 0xFFFFu) / 65535.0f - 0.5f) * 0.55f;
    const float v = (float(h2 & 0xFFFFu) / 65535.0f - 0.5f) * 0.55f;
    const float dAng = Uniforms.DxKm / max(Uniforms.PlanetRadiusKm, 1.0f);
    return normalize(cellCenter + (b1 * u + b2 * v) * dAng);
}

internal uint InitialFamilyFromTrait(float traitNorm)
{
    if (traitNorm > 0.30f)
    {
        return 2u; // granitic craton
    }

    if (traitNorm > -0.20f)
    {
        return 6u; // metamorphic basement
    }

    return 4u; // shale_slate weak margin
}
