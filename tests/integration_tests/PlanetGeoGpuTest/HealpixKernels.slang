module HealpixKernels;
import LodestoneAttributes;
import ddHealpix;

// PlanetGeoGpuTest applies ddHealpix to the samples in Faces and Coords, and compares the outputs with planet_geo's
// double precision map (main.cpp).

// x = face
StructuredBuffer<uint4> Faces;
// xy = the reference point, zw = the delta from it
StructuredBuffer<float4> Coords;

RWStructuredBuffer<float4> OffsetOut;
RWStructuredBuffer<float4> DirectionOut;

[shader("compute")]
[numthreads(64, 1, 1)]
void HealpixCS(uint3 threadId : SV_DispatchThreadID)
{
    uint count = 0;
    uint stride = 0;
    Faces.GetDimensions(count, stride);

    if (threadId.x >= count)
    {
        return;
    }

    const uint index = threadId.x;
    const uint face = Faces[index].x;
    const float4 coords = Coords[index];

    OffsetOut[index] = float4(HealpixFaceOffset(face, coords.xy, coords.zw), 0.0);
    DirectionOut[index] = float4(HealpixFaceToDirection(face, coords.xy + coords.zw), 0.0);
}
