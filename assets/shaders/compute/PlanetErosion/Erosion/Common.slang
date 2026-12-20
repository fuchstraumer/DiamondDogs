implementing ErosionPatch;

static const float k_LandSentinel = -1.0e20;
static const float k_Sqrt2 = 1.41421356237310;
static const float k_InvSqrt2 = 0.70710678118655;
static const float k_DegToRad = 0.017453292519943;

// D8 neighbor offsets: E, NE, N, NW, W, SW, S, SE
static const int2 k_D8Offset[8] =
{
    int2( 1,  0),
    int2( 1, -1),
    int2( 0, -1),
    int2(-1, -1),
    int2(-1,  0),
    int2(-1,  1),
    int2( 0,  1),
    int2( 1,  1),
};

static const float k_D8DistScale[8] =
{
    1.0, k_Sqrt2, 1.0, k_Sqrt2, 1.0, k_Sqrt2, 1.0, k_Sqrt2,
};

static const float k_D8InvDistScale[8] =
{
    1.0, k_InvSqrt2, 1.0, k_InvSqrt2, 1.0, k_InvSqrt2, 1.0, k_InvSqrt2,
};

// Sea level of the current step: the base offset plus a sine swing driven by the GPU step counter.
internal float CurrentSeaLevelM()
{
    const float stepsDone = float(max(StepStateIn[0], 1u) - 1u);
    return Uniforms.SeaLevelOffsetM + Uniforms.SeaSwingM * sin(6.28318530718 * stepsDone * Uniforms.StepDtYr / max(Uniforms.SeaPeriodYr, 1.0));
}

// OceanBaseIn holds the marine spill height: the lowest sea level that floods the cell through cells connected to the
// open ocean (host Priority-Flood at load). A cell is ocean while the current sea level is above it, so the shore moves
// with the sea-level swing. Cells that the ocean never reaches hold a very large value.
internal bool IsOceanCell(float ocean_base)
{
    return ocean_base < CurrentSeaLevelM();
}

internal bool IsBorderCell(uint x, uint y, uint width, uint height)
{
    return (x == 0u) || (y == 0u) || (x + 1u >= width) || (y + 1u >= height);
}

internal uint CellIndex(uint x, uint y, uint width)
{
    return (y * width) + x;
}

internal uint HashCell2D(uint x, uint y)
{
    uint h = x * 0x9E3779B1u ^ y * 0x85EBCA77u;
    h ^= h >> 16u;
    h *= 0x7FEB352Du;
    h ^= h >> 15u;
    h *= 0x846CA68Bu;
    h ^= h >> 16u;
    return h;
}

// Height from the pass's source buffers. Diffuse and Talus write TotalH, so they must not read neighbours from it.
internal float SourceTotalH(uint idx)
{
    return BedrockSrcIn[idx] + SedimentSrcIn[idx] + IceHIn[idx];
}

// Ground height (bed + sediment) from the pass's source buffers. Hillslope creep and talus act on the ground: under a
// glacier the ice surface must not move bed material, or the ice pattern prints into the bed.
internal float SourceGroundH(uint idx)
{
    return BedrockSrcIn[idx] + SedimentSrcIn[idx];
}

internal uint UnpackMfdByte(uint2 packed, uint dir)
{
    const uint word = (dir < 4u) ? packed.x : packed.y;
    const uint shift = (dir & 3u) * 8u;
    return (word >> shift) & 0xFFu;
}

internal float UnpackMfdWeight(uint2 packed, uint dir)
{
    return float(UnpackMfdByte(packed, dir)) * (1.0 / 255.0);
}
