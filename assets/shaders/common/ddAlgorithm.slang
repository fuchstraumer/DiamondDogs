// Defines common compute algorithms (think of this sorta like a GPU-side version of <algorithm>),
// covering various operations like reductions, scans, sums, etc. Uses slang interfaces and generics
// to offer baseline groupshared versions + wave optimized versions, which can be selected between
// by generic code using Lodestone permutation axes.

namespace algorithm
{

    public interface IWorkgroupSum256
    {
        static float Reduce(float value, uint threadIdx);
    }

    internal groupshared float s_WavePartials[16]; // handles Wave16, Wave32, Wave64

    public struct WaveWorkgroupSum256 : IWorkgroupSum256
    {
        public static float Reduce(float value, uint threadIdx)
        {
            const float waveSum = WaveActiveSum(value);
            const uint laneCount = WaveGetLaneCount();
            const uint waveIdx = threadIdx / laneCount;

            if (WaveIsFirstLane())
            {
                s_WavePartials[waveIdx] = waveSum;
            }

            GroupMemoryBarrierWithGroupSync();

            // Only wave 0 participates in the final reduction
            const uint waveCount = 256u / laneCount;
            const float partial = (threadIdx < waveCount) ? s_WavePartials[threadIdx] : 0.0f;
            return (threadIdx < laneCount) ? WaveActiveSum(partial) : 0.0f;
        }
    }

    // Portable fallback: WebGPU without subgroups
    internal groupshared float s_SharedPartials[256];

    public struct SharedMemWorkgroupSum256 : IWorkgroupSum256
    {
        public static float Reduce(float value, uint threadIdx)
        {
            s_SharedPartials[threadIdx] = value;
            GroupMemoryBarrierWithGroupSync();

            [unroll]
            for (uint stride = 128u; stride > 0u; stride >>= 1u)
            {
                if (threadIdx < stride)
                {
                    s_SharedPartials[threadIdx] += s_SharedPartials[threadIdx + stride];
                }
                GroupMemoryBarrierWithGroupSync();
            }

            return s_SharedPartials[0];
        }
    }

} // namespace algorithm
