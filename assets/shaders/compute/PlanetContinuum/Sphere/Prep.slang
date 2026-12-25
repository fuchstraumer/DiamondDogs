implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// Credits: England and McKenzie (1982), power-law rheology.
// References: applications/PlanetGen/continuum/REFERENCES.md

// =============================================================================
// 1. Coefficient & RHS Force Preparation
// =============================================================================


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
    const float ex = max(tVal - Uniforms.T0Km, 0.0f);

    const float a = DriveCoupling(th, landMask, Uniforms.AFloor);

    const float traitVal = (tVal > k_TracerFloor) ? clamp(TraitIn[idx] / tVal, -1.0f, 1.0f) : 0.0f;
    const float traitScale = (Uniforms.TraitLog2Span > 0.0f)
        ? exp2(Uniforms.TraitLog2Span * traitVal)
        : 1.0f;

    // M1 rift damage D = ln(beta) with thermal healing; 30x weakening over [D_w, 3 D_w], D_w = --rift-onset
    // (a tuning parameter; the README section "Rift damage" says why)
    const float damageVal = (tVal > k_TracerFloor) ? max(DamageIn[idx] / tVal, 0.0f) : 0.0f;
    const float damageRamp = smoothstep(Uniforms.DamageW, 3.0f * Uniforms.DamageW, damageVal);
    const float damageSoft = pow(Uniforms.DamageMaxFactor, damageRamp);

    const float lc2 = Uniforms.LcKm * Uniforms.LcKm;
    const float lmin2 = Uniforms.LminKm * Uniforms.LminKm;
    // Membrane stiffness: depth-integrated viscosity is linear in layer thickness. Crust below the rupture
    // thickness is brittle through its whole depth: no ductile stiffness, only the LMIN floor.
    const float ductile = (tVal > Uniforms.RuptureKm) ? th : 0.0f;
    const float exSoft = (Uniforms.ExWKm > 0.0f) ? (1.0f + ex / Uniforms.ExWKm) : 1.0f;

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

    const float rawC = lc2 * ductile * traitScale * rheologyScale
        / exSoft
        / damageSoft;
    const float cVal = max(rawC, lmin2) * landMask;

    // Physical Airy GPE: KgOverA0 * max(T^2 - T0^2, 0)
    const float gpe = Uniforms.KgOverA0 * max(tVal * tVal - Uniforms.T0Km * Uniforms.T0Km, 0.0f);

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
    const float cSelf = coeff.z;
    const float gpeSelf = coeff.w;

    const float4 cellPos = CellPosIn[idx];
    const float3 r = cellPos.xyz;
    const float invArea = cellPos.w;
    const uint4 packedEdges = CellEdgesIn[idx];

    const float3 drive = DriveIn[idx].xyz;

    float3 gradGpe = float3(0.0f, 0.0f, 0.0f);
    float viscDiag = 0.0f;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const float sgn = UnpackEdgeSign(packed);
        const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);
        const float4 nbCoeff = CellCoeffIn[nb];
        const float mNb = nbCoeff.x;
        const float cNb = nbCoeff.z;
        const float gpeNb = nbCoeff.w;

        const float4 nLen = EdgeNormalLenIn[eIdx];
        const float3 nOut = nLen.xyz * sgn;
        const float edgeLen = nLen.w;
        const float dist = EdgeMidDistIn[eIdx].w;

        // GPE gradient using (gpeNb - gpeSelf)/2 so constant GPE gives exact zero force
        const float gpeJump = 0.5f * (gpeNb - gpeSelf) * (0.5f * (m + mNb));
        gradGpe += (edgeLen * gpeJump) * nOut;

        if (mNb > 0.0f)
        {
            const float cEdge = HarmonicEdgeCoeff(cSelf, cNb);
            viscDiag += 4.0f * cEdge * edgeLen / max(dist, k_SmallEps);
        }
    }

    gradGpe *= invArea;
    viscDiag *= invArea;

    const float3 fRhs = ProjectTangent(a * drive - gradGpe, r);
    // Gershgorin bound: 2x compact normal diagonal covers checkerboard + tangential shear modes
    const float diag = a + 2.0f * viscDiag;
    const float dtau = Uniforms.PtCfl / max(diag, 1e-6f);

    CellForceOut[idx] = float4(fRhs, dtau);
}

