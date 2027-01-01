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
static const uint k_MarkerFamilyCount = 10u;
static const uint k_MarkerMinPerCell = 3u;
static const uint k_MarkerSeedPerCell = 4u;
static const uint k_MarkerMaxPerCell = 8u;

// Meta word bit layout (32 bits total):
//   bits  0..3  (4b): rockFamily   (0..9; column family that drives Trait stiffness)
//   bit   4     (1b): alive
//   bits  5..8  (4b): hotTime      (low bits)
//   bit   9     (1b): inOrogeny    (hysteresis flag for active collision episode)
//   bits 10..14 (5b): peakDamage   (low bits)
//   bit  15     (1b): exhumedMeta  (surface-only metamorphic label when unroofed >= 15 km)
//   bits 16..22 (7b): peakThickKm  (0..127 km, 1.0 km steps)
//   bits 23..28 (6b): hotTime      (high bits; My, 0 = hot at the start or before)
//   bits 29..31 (3b): peakDamage   (high bits; D in [0, 1.5] -> 0..255)
static const uint k_MetaInOrogenyBit = 0x0200u;
static const float k_CoverFixedScale = 100.0f;
static const uint k_CoverMask = 0x7FFu;
static const uint k_CoolCoverShift = 11u;
static const uint k_LandTimeShift = 22u;
static const uint k_LandTimeSea = 1023u;
static const uint k_LatestTime = 1022u;
static const uint k_LandTimeBits = 0x3FFu << k_LandTimeShift;
static const uint k_HotTimeLowShift = 5u;
static const uint k_HotTimeLowMask = 0xFu;
static const uint k_HotTimeHighShift = 23u;
static const uint k_HotTimeHighMask = 0x3Fu;
static const uint k_HotTimeBits = (k_HotTimeLowMask << k_HotTimeLowShift) | (k_HotTimeHighMask << k_HotTimeHighShift);
static const float k_UpliftFixedScale = 10000.0f;
static const float k_LowestUplift = -2.0f;
// The uplift is a mean over the time that the erosion runs.
static const float k_UpliftMemoryMy = 7.5f;
static const float k_PeakExtFixedScale = 4096.0f;
static const float k_PeakExtInvFixedScale = 1.0f / 4096.0f;
static const uint k_PeakExtMask = 0x7FFFu;
static const uint k_LowGroundBit = 0x80000000u;
static const float k_ShelfFloorKm = -0.6f;
// Shelf rock that lasts, where the planet brings no worn rock.
static const float k_ShelfKmPerMy = 0.04f;
static const uint k_MetaTerraneMask = 0xFFFFu;
static const uint k_VolcSourceShift = 16u;
static const uint k_VolcSourceMask = 0x7u;
static const uint k_MetaGradeShift = 19u;
static const uint k_MetaGradeMask = 0x3u;
static const uint k_WornShift = 21u;
static const uint k_WornMask = 0x7FFu;
static const uint k_TerraneGradeWornBits = k_MetaTerraneMask | (k_MetaGradeMask << k_MetaGradeShift) | (k_WornMask << k_WornShift);
static const float k_WornFixedScale = 20.0f;
static const uint k_MetaGradeNone = 0u;
static const uint k_MetaGradeGreenschist = 1u;
static const uint k_MetaGradeAmphibolite = 2u;
static const uint k_MetaGradeGranulite = 3u;
static const uint k_VolcSourceNone = 0u;
static const uint k_VolcSourceArc = 1u;
static const uint k_VolcSourceHotspot = 2u;
static const uint k_VolcSourceRift = 3u;
static const uint k_VolcSourceLip = 4u;
static const float k_NoEruptionTimeMy = -9999.0f;
static const uint k_VolcIntensityShift = 16u;
static const uint k_VolcIntensityMask = 0xFu;
static const uint k_ColdStrainShift = 20u;
static const uint k_ColdStrainMask = 0xFFFu;
static const uint k_ColdStrainBits = k_ColdStrainMask << k_ColdStrainShift;
static const float k_ColdStrainFixedScale = 1000.0f;
// Plates that do not break strain slower than this.
static const float k_BreakingPerMy = 1.0e-3f;
static const uint k_MetaExhumedBit = 0x8000u;
static const float k_ExhumationMetaKm = 15.0f;
static const uint k_MetaPeakThickShift = 16u;
static const uint k_MetaPeakThickMask = 0x7Fu;
static const uint k_MetaPeakDamageHighShift = 29u;
static const uint k_MetaPeakDamageLowShift = 10u;
static const uint k_MetaPeakDamageLowBits = 5u;
static const uint k_MetaPeakDamageLowMask = 0x1Fu;
static const uint k_MetaPeakDamageSteps = 255u;
static const uint k_MetaPeakDamageBits = (0x07u << k_MetaPeakDamageHighShift) | (k_MetaPeakDamageLowMask << k_MetaPeakDamageLowShift);
static const float k_MetaPeakDamageMax = 1.5f;

static const int k_AllocSlotFreeTop = 0;
static const int k_AllocSlotOverflow = 1;
static const int k_AllocSlotMigrateCount = 2;
static const int k_AllocSlotLostCount = 3;
static const uint k_AllocFreeBase = 4u;

static const float k_MarkerSeedThickKm = 0.5f;
static const float k_MarkerAliveThickKm = 0.25f;

// Stiffness trait per rock_family (contract v2 order 0..6 + planetary surface families 7..9).
// Single source of truth for Trait (LD3).
static const float k_FamilyStiffness[10] =
{
    0.85f,  // 0: mafic_volcanic (flood basalt / LIP / ocean shields)
    0.25f,  // 1: felsic_volcanic (arc volcanics / continental calderas)
    0.85f,  // 2: granitic (craton shields / granitoid batholiths)
    -0.60f, // 3: sandstone
    -0.70f, // 4: shale_slate (weak mobile margin / mudstone)
    -0.30f, // 5: limestone
    0.10f,  // 6: metamorphic (deformed basement)
    -0.40f, // 7: impact_breccia (fractured impact melt/breccia sheet)
    -0.75f, // 8: regolith (unconsolidated weathered plains cover)
    -0.85f, // 9: ice_rich (cryospheric / permafrost-rich crust)
};

groupshared uint gs_MarkerKeyHi[k_MarkerTileCapacity];
groupshared uint gs_MarkerKeyLo[k_MarkerTileCapacity];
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

// New crust: no uplift yet.
internal uint PackLipKm(float lipKm)
{
    return ((f32tof16(max(lipKm, 0.0f)) & 0xFFFFu) << 16u) | uint(-k_LowestUplift * k_UpliftFixedScale);
}

internal uint ReplaceLipKm(uint lipHalf, float lipKm)
{
    return ((f32tof16(max(lipKm, 0.0f)) & 0xFFFFu) << 16u) | (lipHalf & 0xFFFFu);
}

internal float UnpackLipKm(uint lipHalf)
{
    return f16tof32(lipHalf >> 16u);
}

internal uint EncodePeakThick(float thickKm)
{
    return min(uint(max(thickKm, 0.0f) + 0.5f), k_MetaPeakThickMask);
}

internal float DecodePeakThick(uint meta)
{
    return float((meta >> k_MetaPeakThickShift) & k_MetaPeakThickMask);
}

internal uint EncodePeakDamage(float dmg)
{
    return uint(clamp(dmg / k_MetaPeakDamageMax, 0.0f, 1.0f) * float(k_MetaPeakDamageSteps) + 0.5f);
}

internal uint PlacePeakDamage(uint steps)
{
    return ((steps >> k_MetaPeakDamageLowBits) << k_MetaPeakDamageHighShift)
        | ((steps & k_MetaPeakDamageLowMask) << k_MetaPeakDamageLowShift);
}

internal uint PeakDamageSteps(uint meta)
{
    return ((meta >> k_MetaPeakDamageHighShift) << k_MetaPeakDamageLowBits)
        | ((meta >> k_MetaPeakDamageLowShift) & k_MetaPeakDamageLowMask);
}

internal float DecodePeakDamage(uint meta)
{
    return (float(PeakDamageSteps(meta)) / float(k_MetaPeakDamageSteps)) * k_MetaPeakDamageMax;
}

// New crust: no rock is worn off it yet.
internal uint PackTerraneVolc(uint terraneId, uint volcSource, uint metaGrade)
{
    return (terraneId & k_MetaTerraneMask)
        | ((volcSource & k_VolcSourceMask) << k_VolcSourceShift)
        | ((metaGrade & k_MetaGradeMask) << k_MetaGradeShift);
}

internal uint ReplaceVolcSource(uint terraneVolc, uint volcSource)
{
    return (terraneVolc & k_TerraneGradeWornBits) | ((volcSource & k_VolcSourceMask) << k_VolcSourceShift);
}

internal uint UnpackTerraneId(uint terraneVolc)
{
    return terraneVolc & k_MetaTerraneMask;
}

internal uint UnpackVolcSource(uint terraneVolc)
{
    return (terraneVolc >> k_VolcSourceShift) & k_VolcSourceMask;
}

internal uint UnpackMetaGrade(uint terraneVolc)
{
    return (terraneVolc >> k_MetaGradeShift) & k_MetaGradeMask;
}

// The rock that denudation took off the top of the crust, in km.
internal float UnpackWornKm(uint terraneVolc)
{
    return float((terraneVolc >> k_WornShift) & k_WornMask) / k_WornFixedScale;
}

// New crust: no strain yet.
internal uint PackVolcHalfs(float lastEruptionTimeMy, float volcIntensity)
{
    const uint time = f32tof16(clamp(lastEruptionTimeMy, -60000.0f, 60000.0f));
    const uint intensity = uint(clamp(volcIntensity, 0.0f, 1.0f) * float(k_VolcIntensityMask) + 0.5f);
    return (time & 0xFFFFu) | (intensity << k_VolcIntensityShift);
}

internal uint ReplaceEruption(uint volcHalfs, float lastEruptionTimeMy, float volcIntensity)
{
    return (volcHalfs & k_ColdStrainBits) | PackVolcHalfs(lastEruptionTimeMy, volcIntensity);
}

internal float UnpackLastEruptionTimeMy(uint volcHalfs)
{
    return f16tof32(volcHalfs & 0xFFFFu);
}

internal float UnpackVolcIntensity(uint volcHalfs)
{
    return float((volcHalfs >> k_VolcIntensityShift) & k_VolcIntensityMask) / float(k_VolcIntensityMask);
}

// The strain of the rock at the surface from the time when it was cold enough to break.
internal float UnpackColdStrain(uint volcHalfs)
{
    return float(volcHalfs >> k_ColdStrainShift) / k_ColdStrainFixedScale;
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

internal uint QuantizeFixedU16Stochastic(float val, float scale, uint seed)
{
    const float scaled = clamp(val * scale, 0.0f, 65535.0f);
    const float base = floor(scaled);
    const float frac = scaled - base;

    if (frac <= 0.0f)
    {
        return uint(base);
    }

    const float u = float(HashUint(seed) & 0xFFFFu) * (1.0f / 65536.0f);
    return min(uint(base) + ((u < frac) ? 1u : 0u), 65535u);
}

internal uint ReplaceColdStrain(uint volcHalfs, float coldStrain, uint seed)
{
    const uint steps = min(QuantizeFixedU16Stochastic(coldStrain, k_ColdStrainFixedScale, seed ^ 0x3C6EF35Fu), k_ColdStrainMask);
    return (volcHalfs & ~k_ColdStrainBits) | (steps << k_ColdStrainShift);
}

internal uint ReplaceGradeAndWorn(uint terraneVolc, uint metaGrade, float wornKm, uint seed)
{
    const uint wornSteps = min(QuantizeFixedU16Stochastic(wornKm, k_WornFixedScale, seed ^ 0x5BD1E995u), k_WornMask);
    const uint kept = terraneVolc & (k_MetaTerraneMask | (k_VolcSourceMask << k_VolcSourceShift));
    return kept | ((metaGrade & k_MetaGradeMask) << k_MetaGradeShift) | (wornSteps << k_WornShift);
}

internal float UnpackUplift(uint lipHalf)
{
    return (float(lipHalf & 0xFFFFu) / k_UpliftFixedScale) + k_LowestUplift;
}

internal uint ReplaceUplift(uint lipHalf, float upliftKmPerMy, uint seed)
{
    return (lipHalf & 0xFFFF0000u) | QuantizeFixedU16Stochastic(upliftKmPerMy - k_LowestUplift, k_UpliftFixedScale, seed ^ 0x1B873593u);
}

internal uint TimeStamp(float timeMy)
{
    return uint(clamp(timeMy + 0.5f, 1.0f, float(k_LatestTime)));
}

internal uint ReplaceHotTime(uint meta, uint stamp)
{
    return (meta & ~k_HotTimeBits)
        | ((stamp & k_HotTimeLowMask) << k_HotTimeLowShift)
        | (((stamp >> 4u) & k_HotTimeHighMask) << k_HotTimeHighShift);
}

internal uint UnpackHotTime(uint meta)
{
    return ((meta >> k_HotTimeLowShift) & k_HotTimeLowMask) | (((meta >> k_HotTimeHighShift) & k_HotTimeHighMask) << 4u);
}

internal uint UnpackLandTime(uint cover)
{
    return cover >> k_LandTimeShift;
}

internal uint PackCover(float warmCarbonateKm, float coolClasticKm, uint landTime, uint seed)
{
    const uint warm = min(QuantizeFixedU16Stochastic(warmCarbonateKm, k_CoverFixedScale, seed ^ 0x13579BDFu), k_CoverMask);
    const uint cool = min(QuantizeFixedU16Stochastic(coolClasticKm, k_CoverFixedScale, seed ^ 0x2468ACE0u), k_CoverMask);
    return warm | (cool << k_CoolCoverShift) | (landTime << k_LandTimeShift);
}

internal float UnpackWarmCarbonateKm(uint cover)
{
    return float(cover & k_CoverMask) / k_CoverFixedScale;
}

internal float UnpackCoolClasticKm(uint cover)
{
    return float((cover >> k_CoolCoverShift) & k_CoverMask) / k_CoverFixedScale;
}

internal uint PackTectHalfs(float lastOrogenyTimeMy, float peakExtension, uint lowGroundBit, uint seed)
{
    const uint lo = f32tof16(clamp(lastOrogenyTimeMy, -60000.0f, 60000.0f));
    const uint hi = min(QuantizeFixedU16Stochastic(peakExtension, k_PeakExtFixedScale, seed ^ 0x9E3779B9u), k_PeakExtMask);
    return (lo & 0xFFFFu) | (hi << 16u) | lowGroundBit;
}

// Low or high ground, by chance, when a marker is made. Rivers look for the low places (SphereRivers.cpp).
internal uint RandomLowGroundBit(uint seed)
{
    return HashUint(seed ^ 0x7F4A7C15u) & k_LowGroundBit;
}

internal float UnpackLastOrogenyTimeMy(uint tectHalfs)
{
    return f16tof32(tectHalfs & 0xFFFFu);
}

internal float UnpackPeakExtension(uint tectHalfs)
{
    return float((tectHalfs >> 16u) & k_PeakExtMask) * k_PeakExtInvFixedScale;
}

internal uint PackMarkerMetaFull(uint rockFamily,
                                 bool alive,
                                 float peakThickKm,
                                 float peakDamage)
{
    return (rockFamily & k_MarkerFamilyMask)
        | (alive ? k_MarkerAliveBit : 0u)
        | (EncodePeakThick(peakThickKm) << k_MetaPeakThickShift)
        | PlacePeakDamage(EncodePeakDamage(peakDamage));
}

internal uint UpdateMarkerMetaPeaks(uint meta, float thickKm, float damage)
{
    const uint oldThick = (meta >> k_MetaPeakThickShift) & k_MetaPeakThickMask;
    const uint newThick = max(oldThick, EncodePeakThick(thickKm));
    const uint newDmg = max(PeakDamageSteps(meta), EncodePeakDamage(damage));
    const uint clearMask = ~((k_MetaPeakThickMask << k_MetaPeakThickShift) | k_MetaPeakDamageBits);
    return (meta & clearMask) | (newThick << k_MetaPeakThickShift) | PlacePeakDamage(newDmg);
}

// Terranes that are born during the run: arcs, new crust, traps and hot spots (SphereConstants.hpp has the same number)
static const uint k_FirstEventTerrane = 8192u;
// Crust that is born in one province within this time is one terrane
static const float k_InvTerraneBirthMy = 0.05f;

internal uint StartTerraneOfCell(uint cellIdx)
{
    return TerraneSeedIn[cellIdx] & 0xFFFFu;
}

internal uint ProvinceOfCell(uint cellIdx)
{
    return TerraneSeedIn[cellIdx] >> 16u;
}

internal uint EventTerrane(uint key)
{
    return k_FirstEventTerrane + (HashUint(key) % (k_MetaTerraneMask + 1u - k_FirstEventTerrane));
}

internal void HashOctPos(float2 octPos, out uint h1, out uint h2)
{
    const uint x = asuint(octPos.x);
    const uint y = asuint(octPos.y);
    h1 = HashUint(x ^ HashUint(y + 0x9E3779B9u));
    h2 = HashUint(y ^ HashUint(x + 0x85EBCA6Bu));
}

// Clamps the singular values of a 2x2 deformation gradient F = [[x, y], [z, w]] to [minSv, maxSv]
// via exact 2x2 SVD only when a bound is exceeded, preserving principal stretch directions and orientation.
internal float4 ClampDeformationGradient(float4 F, float minSv, float maxSv)
{
    const float c00 = F.x * F.x + F.z * F.z;
    const float c01 = F.x * F.y + F.z * F.w;
    const float c11 = F.y * F.y + F.w * F.w;
    const float tr = c00 + c11;
    const float diff = c00 - c11;
    const float rad = sqrt(max(0.25f * diff * diff + c01 * c01, 0.0f));
    const float lam1 = max(0.5f * tr + rad, 0.0f);
    const float lam2 = max(0.5f * tr - rad, 0.0f);
    const float s1 = sqrt(lam1);
    const float s2 = sqrt(lam2);

    if (s1 <= maxSv && s2 >= minSv)
    {
        return F;
    }

    float2 v1 = float2(1.0f, 0.0f);

    if (rad > 1e-6f)
    {
        v1 = (abs(c01) > 1e-7f)
            ? normalize(float2(lam1 - c11, c01))
            : ((c00 >= c11) ? float2(1.0f, 0.0f) : float2(0.0f, 1.0f));
    }

    const float2 v2 = float2(-v1.y, v1.x);
    const float2 fv1 = float2(F.x * v1.x + F.y * v1.y, F.z * v1.x + F.w * v1.y);
    const float fv1Len = length(fv1);
    const float2 u1 = (fv1Len > k_SmallEps) ? (fv1 / fv1Len) : float2(1.0f, 0.0f);
    const float detSign = ((F.x * F.w - F.y * F.z) >= 0.0f) ? 1.0f : -1.0f;
    const float2 u2 = float2(-u1.y, u1.x) * detSign;

    const float s1c = clamp(s1, minSv, maxSv);
    const float s2c = clamp(s2, minSv, maxSv);

    return float4(
        s1c * u1.x * v1.x + s2c * u2.x * v2.x,
        s1c * u1.x * v1.y + s2c * u2.x * v2.y,
        s1c * u1.y * v1.x + s2c * u2.y * v2.x,
        s1c * u1.y * v1.y + s2c * u2.y * v2.y);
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
