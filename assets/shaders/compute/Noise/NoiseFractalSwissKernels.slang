// The Swiss fractal over a PlaneGrid, with the value in x and the gradient in yzw, and the study of its warp.
module NoiseFractalSwissKernels;
import LodestoneAttributes;
import NoiseBases;
import NoiseFractal;
import NoiseRules;
import NoiseGrids;
import NoiseWarpStudy;

[ls_axis_interface]
public extern struct BASIS : IBasis3 = Simplex3;

struct SwissNodeParameters
{
    PlaneGrid grid;
    Fractal<BASIS, Swiss> fractal;
}

ParameterBlock<SwissNodeParameters> gFractalNode;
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

[shader("compute")]
[numthreads(8, 8, 1)]
void WarpJacobianCS(uint3 id : SV_DispatchThreadID)
{
    const int2 element = int2(id.xy);

    if (!gFractalNode.grid.contains(element))
    {
        return;
    }

    const float3 position = gFractalNode.grid.position(element);
    gNodeOutput[gFractalNode.grid.linearIndex(element)] = WarpJacobian(gFractalNode.fractal, position);
}
