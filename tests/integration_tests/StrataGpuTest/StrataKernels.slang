module StrataKernels;
import LodestoneAttributes;
import ddStrata;

// StrataGpuTest evaluates ddStrata at each point and compares the outputs with geo::EvaluateStrata (main.cpp).

StructuredBuffer<StrataModel> Models;
// xyz = u.x, u.y, z (m); w = the model index, as uint bits
StructuredBuffer<float4> Points;

// datum_m, depth_m, layer (uint bits), contact distance_m
RWStructuredBuffer<float4> SampleOut;
// noise at u * 0.001 with the model's seed (a multiply, as main.cpp does it), fault distance_m, 0, 0
RWStructuredBuffer<float4> NoiseOut;
// the bedding normal, 0
RWStructuredBuffer<float4> NormalOut;

[shader("compute")]
[numthreads(64, 1, 1)]
void StrataCS(uint3 threadId : SV_DispatchThreadID)
{
    uint count = 0;
    uint stride = 0;
    Points.GetDimensions(count, stride);

    if (threadId.x >= count)
    {
        return;
    }

    const uint index = threadId.x;
    const float4 point = Points[index];
    const StrataModel model = Models[asuint(point.w)];
    const StrataSample sample = EvaluateStrata(model, point.xy, point.z);

    SampleOut[index] = float4(sample.DatumElevation_m, sample.Depth_m, asfloat(sample.Layer), sample.ContactDistance_m);
    NoiseOut[index] = float4(StrataNoise(point.xy * 0.001, model.Counts.x), sample.FaultDistance_m, 0.0, 0.0);
    NormalOut[index] = float4(sample.BeddingNormal, 0.0);
}
