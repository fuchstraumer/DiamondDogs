// The Fbm fractal over a PlaneGrid, with the value in x and the gradient in yzw.
module NoiseFractalFbmKernels;
import LodestoneAttributes;
import NoiseBases;
import NoiseFractal;
import NoiseRules;
import NoiseGrids;

[ls_axis_interface]
public extern struct BASIS : IBasis3 = Simplex3;

struct FbmNodeParameters
{
    PlaneGrid grid;
    Fractal<BASIS, Fbm> fractal;
}

ParameterBlock<FbmNodeParameters> gFractalNode;
RWStructuredBuffer<float4> gNodeOutput;

[shader("compute")]
[numthreads(8, 8, 1)]
void NoiseFractalCS(uint3 id : SV_DispatchThreadID)
{
    const int2 element = int2(id.xy);

    if (!gFractalNode.grid.contains(element))
    {
        return;
    }

    const float3 position = gFractalNode.grid.position(element);
    gNodeOutput[gFractalNode.grid.linearIndex(element)] = gFractalNode.fractal.evalGrad(position);
}
