#include "ErosionAmplifyPrep.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace planet::erosion
{
    void PrepareAmplifyInputs(const RunOptions& options,
                              const PatchData& patch,
                              AmpUniformsHost& out_uniforms)
    {
        const size_t cellCount = static_cast<size_t>(patch.Width) * static_cast<size_t>(patch.Height);
        const float landThreshold = k_LandSentinel * 0.5f;
        double plainsU2Sum = 0.0;
        int32_t plainsUCnt = 0;

        for (size_t i = 0u; i < cellCount; ++i)
        {
            if (patch.OceanBase[i] <= landThreshold && patch.BandStrength[i] <= 0.15f)
            {
                const double upliftRate = static_cast<double>(patch.UpliftRate[i]);
                plainsU2Sum += upliftRate * upliftRate;
                ++plainsUCnt;
            }
        }

        const double plainsURms = (plainsUCnt > 0) ? std::sqrt(plainsU2Sum / static_cast<double>(plainsUCnt)) : 0.0;
        const double blockPx = std::max(4.0, std::round(25000.0 / patch.DxM));
        const double blurSigmaPx = 0.45 * blockPx;

        out_uniforms = AmpUniformsHost
        {
            .Seed = static_cast<uint32_t>(options.AmpSeed),
            .BlurRadiusPx = static_cast<uint32_t>(std::clamp(static_cast<int32_t>(std::ceil(2.5 * blurSigmaPx)), 1, 32)),
            .BlurSigmaPx = static_cast<float>(blurSigmaPx),
            .FoldShare = static_cast<float>(options.FoldGrowth),
            .PlainsURel = static_cast<float>(options.AmpPlainsURel),
            .PlainsURefMYr = static_cast<float>(std::max(plainsURms, 0.01e-3)),
            .Pad0 = 0.0f,
            .Pad1 = 0.0f,
        };
    }
}
