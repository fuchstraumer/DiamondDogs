implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// 1. Coefficient & RHS Force Preparation
// =============================================================================


static const float k_LavaFullStrengthKm = 27.0f;

[shader("compute")]
[numthreads(256, 1, 1)]
void PrepCellsCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float tVal = ThicknessIn[idx];
    const float landMask = (tVal > Uniforms.EpsKm) ? 1.0f : 0.0f;
    const float th = clamp(tVal / Uniforms.T0Km, 0.0f, 1.0f);

    const float slabDrag = (Uniforms.SlabPull > 0.0f) ? SlabIn[idx].z : 0.0f;
    const float a = DriveCoupling(th + slabDrag, landMask, Uniforms.AFloor);

    // A pile of lava is as strong as its thinnest side. With the strength of its rock from RuptureKm on, a volcano of one or
    // two cells is 10,000 times stiffer than the crust next to it, and the velocity solve breaks down. The wide piles of
    // --hotspot-groups=0 do not need this.
    const bool isLavaPile = Uniforms.HotspotGroups > 0.0f && VolcIn[idx] > 0.5f * tVal;
    float pileStrength = 1.0f;

    if (isLavaPile)
    {
        const uint4 nbrs = CellNbrsIn[idx];
        const float thinnest = min(min(ThicknessIn[nbrs.x], ThicknessIn[nbrs.y]), min(ThicknessIn[nbrs.z], ThicknessIn[nbrs.w]));
        pileStrength = smoothstep(Uniforms.RuptureKm, k_LavaFullStrengthKm, min(tVal, thinnest));
    }

    const float rockTrait = (tVal > k_TracerFloor) ? clamp(TraitIn[idx] / tVal, -1.0f, 1.0f) : 0.0f;
    const float traitVal = isLavaPile ? lerp(-1.0f, rockTrait, pileStrength) : rockTrait;
    const float traitScale = (Uniforms.TraitLog2Span > 0.0f)
        ? exp2(Uniforms.TraitLog2Span * traitVal)
        : 1.0f;

    // M1 rift damage D = ln(beta) with thermal healing; 30x weakening over [D_w, 3 D_w], D_w = --rift-onset
    // (a tuning parameter; README, "Key Shortcuts, Caveats, and Non-Obvious Behavior")
    const float damageVal = (tVal > k_TracerFloor) ? max(DamageIn[idx] / tVal, 0.0f) : 0.0f;
    const float damageRamp = smoothstep(Uniforms.DamageW, 3.0f * Uniforms.DamageW, damageVal);
    const float damageSoft = pow(Uniforms.DamageMaxFactor, damageRamp);

    const float lc2 = Uniforms.LcKm * Uniforms.LcKm;
    const float lmin2 = Uniforms.LminKm * Uniforms.LminKm;
    // Membrane stiffness: depth-integrated viscosity is linear in layer thickness. Crust below the rupture
    // thickness is brittle through its whole depth: no ductile stiffness, only the LMIN floor.
    const float ductile = (tVal > Uniforms.RuptureKm) ? th : 0.0f;

    // England & McKenzie (1982) power-law rheology (Picard-lagged 1 step via smoothed EdotIn).
    // Centered at edotRef = 0.003 /My (active/quiet boundary) and clamped to [0.02, 5.0] (250x dynamic range).
    float rheologyScale = 1.0f;

    if (Uniforms.RheologyN > 1.0f)
    {
        const float edotVal = EdotIn[idx];

        if (edotVal > 1e-7f)
        {
            const float edotRef = 0.003f;
            const float ratio = max(edotVal / edotRef, 0.01f);
            const float expN = (1.0f - Uniforms.RheologyN) / Uniforms.RheologyN;
            rheologyScale = clamp(pow(ratio, expN), 0.02f, 5.0f);

            // Limit effective local Argand number in thick crust (T > T0) so belts localize in width
            // without losing viscosity against GPE collapse.
            if (tVal > Uniforms.T0Km)
            {
                rheologyScale = max(rheologyScale, Uniforms.RheologyThickFloor);
            }
        }
    }

    rheologyScale = isLavaPile ? lerp(min(rheologyScale, 1.0f), rheologyScale, pileStrength) : rheologyScale;

    const float rawC = lc2 * ductile * traitScale * rheologyScale
        / damageSoft;
    const float cVal = max(rawC, lmin2) * landMask;

    // Physical Airy GPE: KgOverA0 * max(T^2 - T0^2, 0)
    const float denser = Uniforms.RockDensitySpan * MaficExcess(MaficIn[idx], tVal);
    const float rockPush = (1.0f + denser) * (1.0f - (1.0f - Uniforms.CrustBuoyancy) * denser * Uniforms.InvCrustBuoyancy);
    const float averagePush = tVal * tVal - Uniforms.T0Km * Uniforms.T0Km;
    // A root of eclogite is denser than the mantle. It pulls the crust together, down to no push at all.
    const float rootKm = max(tVal - Uniforms.EclogiteDepthKm, 0.0f);
    const float rootSpan = Uniforms.EclogiteDensitySpan * saturate(MaficIn[idx] / max(tVal, k_TracerFloor));
    const float rootLoad = rootSpan * rootKm;
    const float rootPush = ((rootLoad * rootKm) - ((1.0f - Uniforms.CrustBuoyancy) * rootLoad * ((2.0f * (1.0f + denser) * tVal) + rootLoad)))
        * Uniforms.InvCrustBuoyancy;
    const float gpe = Uniforms.KgOverA0 * max(averagePush + ((rockPush - 1.0f) * tVal * tVal) + rootPush, 0.0f);

    CellCoeffOut[idx] = float4(landMask, a, cVal, gpe);
}

// The land bits of each cell and its 4 neighbours, after PrepCellsCS has set this step's coastline
[shader("compute")]
[numthreads(256, 1, 1)]
void CellLandCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    uint bits = (CellCoeffIn[idx].x > 0.0f) ? 1u : 0u;
    const uint4 nbrs = CellNbrsIn[idx];

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        if (CellCoeffIn[nbrs[k]].x > 0.0f)
        {
            bits |= 2u << k;
        }
    }

    CellLandOut[idx] = bits;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void PrepForceCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float4 coeff = CellCoeffIn[idx];
    const float m = coeff.x;

    if (m <= 0.0f)
    {
        CellForceOut[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float a = coeff.y;
    const float gpeSelf = coeff.w;

    const float4 cellPos = CellPosIn[idx];
    const float3 r = cellPos.xyz;
    const float invArea = cellPos.w;
    const uint4 packedEdges = CellEdgesIn[idx];

    const float3 drive = DriveIn[idx].xyz;

    float3 gradGpe = float3(0.0f, 0.0f, 0.0f);

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const float sgn = UnpackEdgeSign(packed);
        const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);
        const float4 nbCoeff = CellCoeffIn[nb];
        const float mNb = nbCoeff.x;
        const float gpeNb = nbCoeff.w;

        const float4 nLen = EdgeNormalLenIn[eIdx];
        const float3 nOut = nLen.xyz * sgn;
        const float edgeLen = nLen.w;

        // GPE gradient using (gpeNb - gpeSelf)/2 so constant GPE gives exact zero force
        const float gpeJump = 0.5f * (gpeNb - gpeSelf) * (0.5f * (m + mNb));
        gradGpe += (edgeLen * gpeJump) * nOut;
    }

    gradGpe *= invArea;

    float3 slabPull = float3(0.0f, 0.0f, 0.0f);

    if (Uniforms.SlabPull > 0.0f)
    {
        const float2 pull = SlabIn[idx].xy;
        float3 b1;
        float3 b2;
        BuildTangentBasis(r, b1, b2);
        slabPull = (pull.x * b1) + (pull.y * b2);
    }

    const float3 fRhs = ProjectTangent(a * drive - gradGpe + slabPull, r);
    CellForceOut[idx] = float4(fRhs, 0.0f);
}

