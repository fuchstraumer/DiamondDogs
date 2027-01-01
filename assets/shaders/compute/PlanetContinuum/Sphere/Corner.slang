implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// The sheet as elements round the corners of the cells
// =============================================================================
// An element joins the crust cells that meet in one corner: four make a quad (bilinear, four Gauss points), three a
// triangle, two that share a side a bar. The force of an element is the slope of its energy, so the matrix is symmetric and
// rock can only lose energy. continuum/README.md, "Velocity Solver".

internal static const uint k_NoCell = 0xFFFFFFFFu;
internal static const uint k_CornerSlotShift = 30u;
internal static const uint k_CornerIndexMask = 0x3FFFFFFFu;
internal static const float k_GaussPlace = 0.57735027f;

struct CornerShape
{
    // Slots of the corner that hold crust, and how many
    uint Slots[4];
    uint Count;
    uint Points;
    bool IsBar;
    float3 T1;
    float3 T2;
    // Per point and node: the slope of the node's share (1/km). A bar has the direction of its axis over its length.
    float2 Slope[4][4];
    // Per point: area x stiffness over the area of a cell
    float Weight[4];
};

struct CornerStress
{
    float XX;
    float YY;
    float XY;
};

// Empty (Count 0) where the crust cells of the corner share no side
internal CornerShape MakeCornerShape(uint4 cells)
{
    CornerShape shape = {};
    float invStiffness = 0.0f;
    float3 middle = float3(0.0f, 0.0f, 0.0f);
    bool isWhole = true;

    [unroll]
    for (uint slot = 0u; slot < 4u; ++slot)
    {
        if (cells[slot] == k_NoCell)
        {
            isWhole = false;
            continue;
        }

        const float4 coeff = CellCoeffIn[cells[slot]];

        if (coeff.x > 0.0f)
        {
            shape.Slots[shape.Count] = slot;
            ++shape.Count;
            invStiffness += 1.0f / coeff.z;
            middle += CellPosIn[cells[slot]].xyz;
        }
    }

    const bool isDiagonal = isWhole && shape.Count == 2u && shape.Slots[1] - shape.Slots[0] == 2u;

    if (shape.Count < 2u || isDiagonal)
    {
        shape.Count = 0u;
        return shape;
    }

    BuildTangentBasis(normalize(middle), shape.T1, shape.T2);
    float2 place[4];

    [unroll]
    for (uint n = 0u; n < 4u; ++n)
    {
        const float3 pos = CellPosIn[cells[shape.Slots[min(n, shape.Count - 1u)]]].xyz;
        place[n] = Uniforms.PlanetRadiusKm * float2(dot(shape.T1, pos), dot(shape.T2, pos));
    }

    const float stiffness = (float(shape.Count) / invStiffness) * Uniforms.InvCellAreaKm2;

    if (shape.Count == 2u)
    {
        const float2 span = place[1] - place[0];
        const float2 slope = span / dot(span, span);
        shape.IsBar = true;
        shape.Points = 1u;
        shape.Slope[0][0] = -slope;
        shape.Slope[0][1] = slope;
        shape.Weight[0] = 0.5f * Uniforms.CellAreaKm2 * stiffness;
        return shape;
    }

    if (shape.Count == 3u)
    {
        const float2 a = place[1] - place[0];
        const float2 b = place[2] - place[0];
        const float det = (a.x * b.y) - (a.y * b.x);
        shape.Points = 1u;
        shape.Slope[0][1] = float2(b.y, -b.x) / det;
        shape.Slope[0][2] = float2(-a.y, a.x) / det;
        shape.Slope[0][0] = -(shape.Slope[0][1] + shape.Slope[0][2]);
        // At a coast the triangle covers two of the three quarter cells. Where only three cells meet it covers all.
        const float cover = isWhole ? 0.75f : 0.5f;
        shape.Weight[0] = cover * abs(det) * stiffness;
        return shape;
    }

    shape.Points = 4u;

    [unroll]
    for (uint p = 0u; p < 4u; ++p)
    {
        const float x = (p == 1u || p == 2u) ? k_GaussPlace : -k_GaussPlace;
        const float y = (p >= 2u) ? k_GaussPlace : -k_GaussPlace;
        const float2 local[4] =
        {
            0.25f * float2(-(1.0f - y), -(1.0f - x)),
            0.25f * float2(1.0f - y, -(1.0f + x)),
            0.25f * float2(1.0f + y, 1.0f + x),
            0.25f * float2(-(1.0f + y), 1.0f - x),
        };
        // From differences to node 0, so that the large part of the places cancels first
        const float2 e1 = place[1] - place[0];
        const float2 e2 = place[2] - place[0];
        const float2 e3 = place[3] - place[0];
        const float2 dx = (local[1].x * e1) + (local[2].x * e2) + (local[3].x * e3);
        const float2 dy = (local[1].y * e1) + (local[2].y * e2) + (local[3].y * e3);
        const float det = (dx.x * dy.y) - (dx.y * dy.x);

        [unroll]
        for (uint n = 0u; n < 4u; ++n)
        {
            shape.Slope[p][n] = float2((dy.y * local[n].x) - (dx.y * local[n].y), (dx.x * local[n].y) - (dy.x * local[n].x)) / det;
        }

        shape.Weight[p] = abs(det) * stiffness;
    }

    return shape;
}

// The velocity of each node relative to node 0, in the plane of the corner
internal void CornerVelocities(CornerShape shape, uint4 cells, out float2 velocity[4])
{
    const float3 first = VelIn[cells[shape.Slots[0]]].xyz;

    [unroll]
    for (uint n = 0u; n < 4u; ++n)
    {
        const float3 change = (n < shape.Count) ? VelIn[cells[shape.Slots[n]]].xyz - first : float3(0.0f, 0.0f, 0.0f);
        velocity[n] = float2(dot(shape.T1, change), dot(shape.T2, change));
    }
}

// How the velocity changes at one point: x = d vx / dx, y = d vx / dy, z = d vy / dx, w = d vy / dy
internal float4 CornerGradient(CornerShape shape, uint point, float2 velocity[4])
{
    float4 grad = float4(0.0f, 0.0f, 0.0f, 0.0f);

    [unroll]
    for (uint n = 1u; n < 4u; ++n)
    {
        const float2 slope = shape.Slope[point][n];
        grad += float4(velocity[n].x * slope, velocity[n].y * slope);
    }

    return grad;
}

// England & McKenzie (1982): tau = 2 C (eps + tr(eps) I), without C
internal CornerStress StressOf(float4 grad)
{
    CornerStress stress;
    stress.XX = 2.0f * ((2.0f * grad.x) + grad.w);
    stress.YY = 2.0f * ((2.0f * grad.w) + grad.x);
    stress.XY = grad.y + grad.z;
    return stress;
}

// The force of the element on each of its cells, one float2 per slot in the frame of the cell, over the area of a cell
[shader("compute")]
[numthreads(256, 1, 1)]
void CornerForceCS(uint3 tid : SV_DispatchThreadID)
{
    const uint corner = tid.x;

    if (corner >= Uniforms.CellCount + 2u)
    {
        return;
    }

    const uint4 cells = CornerCellsIn[corner];

    // Only land cells read the forces of their corners.
    if (!IsLand(cells.x) && !IsLand(cells.y) && !IsLand(cells.z) && !IsLand(cells.w))
    {
        return;
    }

    const CornerShape shape = MakeCornerShape(cells);
    float2 force[4] = { float2(0.0f, 0.0f), float2(0.0f, 0.0f), float2(0.0f, 0.0f), float2(0.0f, 0.0f) };

    if (shape.Count > 0u)
    {
        float2 velocity[4];
        CornerVelocities(shape, cells, velocity);

        for (uint n = 0u; n < shape.Count; ++n)
        {
            float2 push = float2(0.0f, 0.0f);

            for (uint p = 0u; p < shape.Points; ++p)
            {
                const float2 slope = shape.Slope[p][n];

                if (shape.IsBar)
                {
                    // A free strip gets thinner across as it stretches (3 C), and turns without force.
                    push += (3.0f * shape.Weight[p] * dot(shape.Slope[0][1], velocity[1])) * slope;
                }
                else
                {
                    const CornerStress stress = StressOf(CornerGradient(shape, p, velocity));
                    push += shape.Weight[p] * float2((stress.XX * slope.x) + (stress.XY * slope.y), (stress.XY * slope.x) + (stress.YY * slope.y));
                }
            }

            const uint slot = shape.Slots[n];
            float3 b1;
            float3 b2;
            BuildTangentBasis(CellPosIn[cells[slot]].xyz, b1, b2);
            const float3 push3 = (push.x * shape.T1) + (push.y * shape.T2);
            force[slot] = float2(dot(b1, push3), dot(b2, push3));
        }
    }

    CornerForceOut[corner * 2u] = float4(force[0], force[1]);
    CornerForceOut[(corner * 2u) + 1u] = float4(force[2], force[3]);
}

// What the flow of an element turns into heat, over the area of a cell and per crust cell of the corner. A sum of squares,
// from the strain and not from the forces, so that it checks them (GmresStartCS).
[shader("compute")]
[numthreads(256, 1, 1)]
void CornerPowerCS(uint3 tid : SV_DispatchThreadID)
{
    const uint corner = tid.x;

    if (corner >= Uniforms.CellCount + 2u)
    {
        return;
    }

    const uint4 cells = CornerCellsIn[corner];
    const CornerShape shape = MakeCornerShape(cells);
    float power = 0.0f;

    if (shape.Count > 0u)
    {
        float2 velocity[4];
        CornerVelocities(shape, cells, velocity);

        if (shape.IsBar)
        {
            const float strain = dot(shape.Slope[0][1], velocity[1]);
            power = 3.0f * shape.Weight[0] * strain * strain;
        }
        else
        {
            for (uint p = 0u; p < shape.Points; ++p)
            {
                const float4 grad = CornerGradient(shape, p, velocity);
                const float shear = 0.5f * (grad.y + grad.z);
                const float spread = grad.x + grad.w;
                power += 2.0f * shape.Weight[p]
                    * ((grad.x * grad.x) + (grad.w * grad.w) + (2.0f * shear * shear) + (spread * spread));
            }
        }

        power /= float(shape.Count);
    }

    CornerPowerOut[corner] = power;
}

// The force of the elements on a cell, in its own frame. The forces come from CornerForceCS.
internal float2 CornerForceOn(uint idx)
{
    const uint4 corners = CellCornersIn[idx];
    float2 force = float2(0.0f, 0.0f);

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint slot = corners[k] >> k_CornerSlotShift;
        const float4 pair = CornerForceIn[((corners[k] & k_CornerIndexMask) * 2u) + (slot / 2u)];
        force += ((slot & 1u) == 0u) ? pair.xy : pair.zw;
    }

    return force;
}

internal float CornerPowerOf(uint idx)
{
    const uint4 corners = CellCornersIn[idx];
    float power = 0.0f;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        power += CornerPowerIn[corners[k] & k_CornerIndexMask];
    }

    return power;
}

// The blocks of one row from its four corners, one thread per row. The same elements as CornerForceCS.
[shader("compute")]
[numthreads(256, 1, 1)]
void GalAssembleCornersCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float4 coeff = CellCoeffIn[idx];

    // No pass reads the row of an ocean cell, so the set-up leaves old numbers there.
    if (coeff.x <= 0.0f)
    {
        return;
    }

    const uint begin = GalRowStartIn[idx];
    const uint end = GalRowStartIn[idx + 1u];

    // The diagonal is the first block of a row
    for (uint s = begin; s < end; ++s)
    {
        const float drag = (s == begin) ? coeff.y : 0.0f;
        GalBlocksRW[s] = float4(drag, 0.0f, 0.0f, drag);
    }

    float3 rowB1;
    float3 rowB2;
    BuildTangentBasis(CellPosIn[idx].xyz, rowB1, rowB2);
    const uint4 corners = CellCornersIn[idx];

    for (uint k = 0u; k < 4u; ++k)
    {
        const uint4 cells = CornerCellsIn[corners[k] & k_CornerIndexMask];
        const uint ownSlot = corners[k] >> k_CornerSlotShift;
        const CornerShape shape = MakeCornerShape(cells);
        uint own = 0u;

        for (uint n = 0u; n < shape.Count; ++n)
        {
            own = (shape.Slots[n] == ownSlot) ? n : own;
        }

        const float2 rowT1 = float2(dot(rowB1, shape.T1), dot(rowB2, shape.T1));
        const float2 rowT2 = float2(dot(rowB1, shape.T2), dot(rowB2, shape.T2));

        for (uint m = 0u; m < shape.Count; ++m)
        {
            // Rows: the force on this cell along T1 and T2. Columns: the velocity of node m along T1 and T2.
            float4 k4 = float4(0.0f, 0.0f, 0.0f, 0.0f);

            for (uint p = 0u; p < shape.Points; ++p)
            {
                const float2 g = shape.Slope[p][own];
                const float2 h = shape.Slope[p][m];
                k4 += shape.IsBar
                    ? (3.0f * shape.Weight[p]) * float4(g.x * h.x, g.x * h.y, g.y * h.x, g.y * h.y)
                    : shape.Weight[p] * float4((4.0f * g.x * h.x) + (g.y * h.y), (2.0f * g.x * h.y) + (g.y * h.x),
                                               (2.0f * g.y * h.x) + (g.x * h.y), (4.0f * g.y * h.y) + (g.x * h.x));
            }

            const uint col = cells[shape.Slots[m]];
            float3 b1;
            float3 b2;
            BuildTangentBasis(CellPosIn[col].xyz, b1, b2);
            const float2 c1 = float2(dot(shape.T1, b1), dot(shape.T2, b1));
            const float2 c2 = float2(dot(shape.T1, b2), dot(shape.T2, b2));
            const float2 f1 = (((k4.x * c1.x) + (k4.y * c1.y)) * rowT1) + (((k4.z * c1.x) + (k4.w * c1.y)) * rowT2);
            const float2 f2 = (((k4.x * c2.x) + (k4.y * c2.y)) * rowT1) + (((k4.z * c2.x) + (k4.w * c2.y)) * rowT2);

            for (uint s = begin; s < end; ++s)
            {
                if (GalColsIn[s] == col)
                {
                    GalBlocksRW[s] += float4(f1.x, f2.x, f1.y, f2.y);
                    break;
                }
            }
        }
    }
}
