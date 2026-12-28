module LoomFrameValues;
import LoomFrame;

// Writes LoomFrame's values as words, beside a value from the pass's own params, so the test sees both blocks of one
// pass. Two passes with different params run it in one Tick.

RWStructuredBuffer<uint> FrameValues;

[shader("compute")]
[numthreads(1, 1, 1)]
void FrameValuesCS(uniform uint seed)
{
    FrameValues[0] = g_LoomFrame.FrameIndex;
    FrameValues[1] = asuint(g_LoomFrame.Time);
    FrameValues[2] = asuint(g_LoomFrame.DeltaTime);
    FrameValues[3] = g_LoomFrame.TargetCount;
    FrameValues[4] = seed;
}
