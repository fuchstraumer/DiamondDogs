implementing ErosionPatch;

// Credits: Kahan (1965), compensated sums.
// References: applications/PlanetGen/erosion/REFERENCES.md

// --audit mass ledger. After each pass that changes the terrain state, ErosionAuditCS compares the current bedrock,
// sediment and ice with a snapshot (AuditPrevRW), sums the changes per cell class into one partial row per thread
// group, and refreshes the snapshot. ErosionAuditReduceCS sums the partials of every slot into one ledger row per
// step. The host reads the ledger once per level and checks each pass against its contract (erosion README).

// Field layout of one (row, slot) record. Keep in step with AuditField in ErosionLedger.hpp.
static const uint k_AuditFields = 29u;
static const uint k_AuditSlots = 9u;

static const uint k_AudDBedLand = 0u;
static const uint k_AudDSedLand = 1u;
static const uint k_AudDIceLand = 2u;
static const uint k_AudDBedOcean = 3u;
static const uint k_AudDSedOcean = 4u;
static const uint k_AudDIceOcean = 5u;
static const uint k_AudDBedBorder = 6u;
static const uint k_AudDSedBorder = 7u;
static const uint k_AudDIceBorder = 8u;
static const uint k_AudAbsMoved = 9u;
static const uint k_AudUpliftExpected = 10u;
static const uint k_AudSumULand = 11u;
static const uint k_AudCreatedLand = 12u;
static const uint k_AudRemovedLand = 13u;
static const uint k_AudNegSed = 14u;
static const uint k_AudNegIce = 15u;
static const uint k_AudNonFinite = 16u;
static const uint k_AudBedRaised = 17u;
static const uint k_AudSurfRaised = 18u;
static const uint k_AudMaxRaise = 19u;
static const uint k_AudMaxLower = 20u;
static const uint k_AudMaxBedRaise = 21u;
static const uint k_AudLandCells = 22u;
static const uint k_AudWorstNegSed = 23u;
static const uint k_AudDGroundBorderRing = 24u;
static const uint k_AudDGroundOceanRing = 25u;
static const uint k_AudSupplyExpected = 26u;
static const uint k_AudImportExpected = 27u;
static const uint k_AudLavaExpected = 28u;

// A cell counts as raised above this change. Float rounding at 4 km of height is about 5e-4 m.
static const float k_AudRaiseEpsM = 1.0e-3;

[ls_resource_tags("SameAs:AuditPrev")]
RWStructuredBuffer<float4> AuditPrevRW;

[ls_resource_tags("SameAs:AuditPartial")]
StructuredBuffer<float> AuditPartialIn;
[ls_resource_tags("SameAs:AuditPartial")]
RWStructuredBuffer<float> AuditPartialRW;

[ls_resource_tags("SameAs:AuditLedger")]
RWStructuredBuffer<float> AuditLedgerRW;

internal bool AudIsMaxField(uint field)
{
    return (field == k_AudMaxRaise) || (field == k_AudMaxLower) || (field == k_AudMaxBedRaise) || (field == k_AudWorstNegSed);
}

internal bool AudFinite(float v)
{
    return !isnan(v) && !isinf(v);
}

// Up to 64 waves per 256-thread group (safe for wave sizes down to 4 lanes).
groupshared float gs_AuditWave[64];

internal float AuditGroupReduce(float value, uint tid, bool take_max)
{
    const float waveValue = take_max ? WaveActiveMax(value) : WaveActiveSum(value);
    const uint laneCount = max(WaveGetLaneCount(), 1u);
    const uint waveIdx = tid / laneCount;
    const uint waveCount = (256u + laneCount - 1u) / laneCount;

    GroupMemoryBarrierWithGroupSync();

    if (WaveIsFirstLane())
    {
        gs_AuditWave[waveIdx] = waveValue;
    }

    GroupMemoryBarrierWithGroupSync();

    float total = 0.0;

    for (uint w = 0u; w < waveCount; ++w)
    {
        total = take_max ? max(total, gs_AuditWave[w]) : (total + gs_AuditWave[w]);
    }

    return total;
}

// One thread per cell, 16x16 groups. Each group writes k_AuditFields partials for its slot.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionAuditCS(uint3 tid : SV_DispatchThreadID,
                    uint3 gid : SV_GroupID,
                    uint gindex : SV_GroupIndex,
                    uniform uint slot,
                    uniform uint groupsX,
                    uniform uint groupCount)
{
    const uint x = tid.x;
    const uint y = tid.y;
    const bool inside = (x < Uniforms.Width) && (y < Uniforms.Height);

    float values[k_AuditFields];

    [unroll]
    for (uint f = 0u; f < k_AuditFields; ++f)
    {
        values[f] = 0.0;
    }

    if (inside)
    {
        const uint idx = CellIndex(x, y, Uniforms.Width);
        const float bed = BedrockSrcIn[idx];
        const float sed = SedimentSrcIn[idx];
        const float ice = IceSrcIn[idx];
        const float4 prev = AuditPrevRW[idx];

        if (!AudFinite(bed) || !AudFinite(sed) || !AudFinite(ice))
        {
            values[k_AudNonFinite] = 1.0;
        }
        else
        {
            const float dBed = bed - prev.x;
            const float dSed = sed - prev.y;
            const float dIce = ice - prev.z;
            const float dGround = dBed + dSed;
            const bool border = IsBorderCell(x, y, Uniforms.Width, Uniforms.Height);
            const bool ocean = !border && IsOceanCell(OceanBaseIn[idx]);

            values[k_AudAbsMoved] = abs(dGround);
            values[k_AudNegSed] = (sed < -1.0e-4) ? 1.0 : 0.0;
            values[k_AudNegIce] = (ice < -1.0e-4) ? 1.0 : 0.0;
            values[k_AudWorstNegSed] = max(0.0, -sed);

            if (border)
            {
                values[k_AudDBedBorder] = dBed;
                values[k_AudDSedBorder] = dSed;
                values[k_AudDIceBorder] = dIce;
                // The border follows the coarse level: an import or export of ground, booked with the uplift.
                values[k_AudUpliftExpected] =
                    IsOceanCell(OceanBaseIn[idx]) ? 0.0 : (AnchorUIn[idx] * Uniforms.UpliftScale * Uniforms.DtYr);
            }
            else if (ocean)
            {
                values[k_AudDBedOcean] = dBed;
                values[k_AudDSedOcean] = dSed;
                values[k_AudDIceOcean] = dIce;
            }
            else
            {
                const float u = UpliftRateIn[idx] + AnchorUIn[idx];
                values[k_AudDBedLand] = dBed;
                values[k_AudDSedLand] = dSed;
                values[k_AudDIceLand] = dIce;
                const float supply = (SedSupplyIn[idx] * Uniforms.UpliftScale * Uniforms.DtYr) + BasinFillM(idx);
                const float lava = LavaStepM(idx);
                const float buried = BuriedSedimentM(prev.y + supply, lava);
                values[k_AudUpliftExpected] = (u * Uniforms.UpliftScale * Uniforms.DtYr) + lava + buried;
                values[k_AudSupplyExpected] = supply - buried;
                values[k_AudLavaExpected] = lava;
                values[k_AudImportExpected] = EdgeInflowIn[idx].y * Uniforms.DtYr / Uniforms.CellAreaM2;
                values[k_AudSumULand] = u;
                values[k_AudCreatedLand] = max(0.0, dGround);
                values[k_AudRemovedLand] = max(0.0, -dGround);
                values[k_AudBedRaised] = (dBed > k_AudRaiseEpsM) ? 1.0 : 0.0;
                values[k_AudSurfRaised] = (dGround > k_AudRaiseEpsM) ? 1.0 : 0.0;
                values[k_AudMaxRaise] = max(0.0, dGround);
                values[k_AudMaxLower] = max(0.0, -dGround);
                values[k_AudMaxBedRaise] = max(0.0, dBed);
                values[k_AudLandCells] = 1.0;

                // Land cells beside a border or an ocean cell: where a pass can trade mass with cells it does not
                // update. A net gain here, with no gain inland, points at import across that edge.
                bool besideBorder = false;
                bool besideOcean = false;

                for (uint k = 0u; k < 8u; ++k)
                {
                    const int nx = int(x) + k_D8Offset[k].x;
                    const int ny = int(y) + k_D8Offset[k].y;
                    const uint nIdx = CellIndex(uint(nx), uint(ny), Uniforms.Width);

                    if (IsBorderCell(uint(nx), uint(ny), Uniforms.Width, Uniforms.Height))
                    {
                        besideBorder = true;
                    }
                    else if (IsOceanCell(OceanBaseIn[nIdx]))
                    {
                        besideOcean = true;
                    }
                }

                if (besideBorder)
                {
                    values[k_AudDGroundBorderRing] = dGround;
                }
                else if (besideOcean)
                {
                    values[k_AudDGroundOceanRing] = dGround;
                }
            }
        }

        AuditPrevRW[idx] = float4(bed, sed, ice, 0.0);
    }

    const uint groupIndex = (gid.y * groupsX) + gid.x;
    const uint base = ((slot * groupCount) + groupIndex) * k_AuditFields;

    for (uint f = 0u; f < k_AuditFields; ++f)
    {
        const float total = AuditGroupReduce(values[f], gindex, AudIsMaxField(f));

        if (gindex == 0u)
        {
            AuditPartialRW[base + f] = total;
        }
    }
}

// One group per (slot, field) of the slots [slotFirst, slotFirst + slotCount). The ledger row is the step counter:
// row 0 is the amplify pre-pass, row s is step s. Slots outside activeMask are written as zero.
[shader("compute")]
[numthreads(256, 1, 1)]
void ErosionAuditReduceCS(uint3 gid : SV_GroupID,
                          uint3 gtid : SV_GroupThreadID,
                          uniform uint slotFirst,
                          uniform uint groupCount,
                          uniform uint activeMask,
                          uniform uint rowCount)
{
    const uint slot = slotFirst + (gid.x / k_AuditFields);
    const uint field = gid.x % k_AuditFields;
    const bool takeMax = AudIsMaxField(field);
    const bool active = ((activeMask >> slot) & 1u) != 0u;

    // Kahan sum per thread over a strided share of the partials, then a group tree reduce.
    float acc = 0.0;
    float carry = 0.0;

    if (active)
    {
        for (uint g = gtid.x; g < groupCount; g += 256u)
        {
            const float v = AuditPartialIn[((slot * groupCount) + g) * k_AuditFields + field];

            if (takeMax)
            {
                acc = max(acc, v);
            }
            else
            {
                const float yk = v - carry;
                const float tk = acc + yk;
                carry = (tk - acc) - yk;
                acc = tk;
            }
        }
    }

    const float total = AuditGroupReduce(acc, gtid.x, takeMax);
    const uint row = StepStateIn[0];

    if (gtid.x == 0u && row < rowCount)
    {
        AuditLedgerRW[((row * k_AuditSlots) + slot) * k_AuditFields + field] = active ? total : 0.0;
    }
}
