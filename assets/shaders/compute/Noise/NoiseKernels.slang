// One octave of a basis over a PlaneGrid, with the value in x and the gradient in yzw. The fractals have a module for
// each octave rule (NoiseFractalFbmKernels and its siblings), because each rule has other parameters, and Lodestone
// wants one layout of a struct in all variants of a module.
module NoiseKernels;
import LodestoneAttributes;
import NoiseBases;
import NoiseGrids;

[ls_axis_interface]
public extern struct BASIS : IBasis3 = Simplex3;

struct BasisNodeParameters
{
    PlaneGrid grid;
    float frequency;
    uint seed;
}

ParameterBlock<BasisNodeParameters> gBasisNode;
RWStructuredBuffer<float4> gNodeOutput;

[shader("compute")]
[numthreads(8, 8, 1)]
void NoiseBasisCS(uint3 id : SV_DispatchThreadID)
{
    const int2 element = int2(id.xy);

    if (!gBasisNode.grid.contains(element))
    {
        return;
    }

    const BASIS basis = {};
    const float3 position = gBasisNode.grid.position(element) * gBasisNode.frequency;
    const float4 noise = basis.evalGrad(MakeLatticePoint(position), gBasisNode.seed);
    gNodeOutput[gBasisNode.grid.linearIndex(element)] = float4(noise.x, noise.yzw * gBasisNode.frequency);
}
