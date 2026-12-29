// The source nodes of the noise editor (mode A): each kernel evaluates one field over a rectangle of the plane z = 0,
// and writes one float for each texel. modules/NoiseGraph wraps each one as a cc kind.
//
// Every parameter is a push constant, and the basis is one of them. So no kernel has an axis, and Loom needs no variant
// for a node. The three bases are in one shader, and the branch is the same for the whole dispatch.
module NoiseSourceNodes;
import LodestoneAttributes;
import NoiseBases;
import NoiseFractal;
import NoiseRules;
import NoiseCellular;
import NoiseGrids;

static const int k_BasisPerlin = 0;
static const int k_BasisSimplex = 1;

[format("r32f")]
RWTexture2D<float> Output;

struct SourceGrid
{
    float originX;
    float originY;
    /// The distance between two texels, in both directions.
    float spacing;

    /// Returns false for a texel outside of Output. A dispatch covers whole 8 x 8 groups.
    bool find(int2 texel, out float3 position)
    {
        uint width;
        uint height;
        Output.GetDimensions(width, height);

        PlaneGrid grid;
        grid.origin = float2(originX, originY);
        grid.spacing = float2(spacing);
        grid.extent = int2(width, height);
        position = grid.position(texel);
        return grid.contains(texel);
    }
}

struct OctaveSettings
{
    int basis;
    float frequency;
    float lacunarity;
    int octaveCount;
    uint seed;
    int rotateOctaves;
}

float EvaluateWithBasis<B : IBasis3, R : IOctaveRule>(OctaveSettings octaves, R rule, float3 position)
{
    Fractal<B, R> fractal;
    fractal.rule = rule;
    fractal.frequency = octaves.frequency;
    fractal.lacunarity = octaves.lacunarity;
    fractal.octaveCount = octaves.octaveCount;
    fractal.seed = octaves.seed;
    fractal.rotateOctaves = octaves.rotateOctaves;
    return fractal.eval(position);
}

void WriteFractal<R : IOctaveRule>(SourceGrid grid, OctaveSettings octaves, R rule, int2 texel)
{
    float3 position;

    if (!grid.find(texel, position))
    {
        return;
    }

    switch (octaves.basis)
    {
    case k_BasisPerlin:
        Output[texel] = EvaluateWithBasis<Perlin3, R>(octaves, rule, position);
        break;
    case k_BasisSimplex:
        Output[texel] = EvaluateWithBasis<Simplex3, R>(octaves, rule, position);
        break;
    default:
        Output[texel] = EvaluateWithBasis<Value3, R>(octaves, rule, position);
        break;
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void FbmNodeCS(uint3 id : SV_DispatchThreadID,
               uniform SourceGrid grid,
               uniform OctaveSettings octaves,
               uniform Fbm rule)
{
    WriteFractal(grid, octaves, rule, int2(id.xy));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void BillowNodeCS(uint3 id : SV_DispatchThreadID,
                  uniform SourceGrid grid,
                  uniform OctaveSettings octaves,
                  uniform Billow rule)
{
    WriteFractal(grid, octaves, rule, int2(id.xy));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void RidgedMultiNodeCS(uint3 id : SV_DispatchThreadID,
                       uniform SourceGrid grid,
                       uniform OctaveSettings octaves,
                       uniform RidgedMulti rule)
{
    WriteFractal(grid, octaves, rule, int2(id.xy));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void SwissNodeCS(uint3 id : SV_DispatchThreadID,
                 uniform SourceGrid grid,
                 uniform OctaveSettings octaves,
                 uniform Swiss rule)
{
    WriteFractal(grid, octaves, rule, int2(id.xy));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void JordanNodeCS(uint3 id : SV_DispatchThreadID,
                  uniform SourceGrid grid,
                  uniform OctaveSettings octaves,
                  uniform Jordan rule)
{
    WriteFractal(grid, octaves, rule, int2(id.xy));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CellularNodeCS(uint3 id : SV_DispatchThreadID, uniform SourceGrid grid, uniform Cellular3 cellular)
{
    const int2 texel = int2(id.xy);
    float3 position;

    if (grid.find(texel, position))
    {
        Output[texel] = cellular.eval(position);
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void ConstantNodeCS(uint3 id : SV_DispatchThreadID, uniform float value)
{
    const int2 texel = int2(id.xy);
    const SourceGrid grid = {};
    float3 position;

    if (grid.find(texel, position))
    {
        Output[texel] = value;
    }
}
