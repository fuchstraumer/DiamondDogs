module LoomFrameWords;
import LoomFrame;

// Writes LoomFrame's frame index, so that the test sees the graph's frame-start work on the queue it runs on.

RWStructuredBuffer<uint> FrameWords;

[shader("compute")]
[numthreads(64, 1, 1)]
void FrameWordsCS(uint3 threadId : SV_DispatchThreadID)
{
    FrameWords[threadId.x] = g_LoomFrame.FrameIndex + threadId.x;
}
