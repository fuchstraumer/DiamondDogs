#include "ErosionAmplifyPrep.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace planet::erosion
{
    void PrepareAmplifyInputs(const RunOptions& options,
                              const PatchData& patch,
                              AmpUniformsHost& out_uniforms)
    {
        const int32_t width = patch.Width;
        const int32_t height = patch.Height;
        const int32_t cellCount = width * height;
        const float landThreshold = k_LandSentinel * 0.5f;

        std::vector<float> landEdot;
        landEdot.reserve(static_cast<size_t>(cellCount));

        for (int32_t i = 0; i < cellCount; ++i)
        {
            if (patch.OceanBase[static_cast<size_t>(i)] <= landThreshold)
            {
                landEdot.push_back(patch.EdotPerMy[static_cast<size_t>(i)]);
            }
        }

        const auto percentileOf = [](std::vector<float>& vals, double pct) -> float
        {
            if (vals.empty())
            {
                return 0.0f;
            }

            const size_t idx = static_cast<size_t>(std::clamp(pct * 0.01 * static_cast<double>(vals.size() - 1u),
                                                              0.0,
                                                              static_cast<double>(vals.size() - 1u)));
            std::ranges::nth_element(vals, vals.begin() + static_cast<ptrdiff_t>(idx));
            return vals[idx];
        };

        const float edotP50 = percentileOf(landEdot, 50.0);
        const float edotP90 = percentileOf(landEdot, 90.0);
        const float edotDenom = std::max(edotP90 - edotP50, 1.0e-6f);

        double foldU2Sum = 0.0;
        int32_t foldUCnt = 0;
        double plainsU2Sum = 0.0;
        int32_t plainsUCnt = 0;

        for (int32_t i = 0; i < cellCount; ++i)
        {
            const size_t idx = static_cast<size_t>(i);

            if (patch.OceanBase[idx] > landThreshold)
            {
                continue;
            }

            const float t = std::clamp((patch.EdotPerMy[idx] - edotP50) / edotDenom, 0.0f, 1.0f);
            const float activity = t * t * (3.0f - (2.0f * t));
            const float gate = patch.BandStrength[idx] * (0.35f + (0.65f * activity));
            const double uVal = static_cast<double>(patch.UpliftRate[idx]);

            if (gate > 0.2f)
            {
                foldU2Sum += uVal * uVal;
                ++foldUCnt;
            }

            if (patch.BandStrength[idx] <= 0.15f)
            {
                plainsU2Sum += uVal * uVal;
                ++plainsUCnt;
            }
        }

        // Cap the reference fold uplift rate so amplified folds stay bounded on active orogens.
        const double foldURefRaw = (foldUCnt > 0) ? std::sqrt(foldU2Sum / static_cast<double>(foldUCnt)) : 0.0;
        const float foldURefMYr = static_cast<float>(std::clamp(foldURefRaw, 0.05e-3, 1.0e-3));
        const float plainsURefMYr = static_cast<float>(std::max((plainsUCnt > 0) ? std::sqrt(plainsU2Sum / static_cast<double>(plainsUCnt)) : 0.0, 0.01e-3));

        const double blockPx = std::max(4.0, std::round(25000.0 / patch.DxM));
        const float blurSigmaPx = static_cast<float>(0.45 * blockPx);
        const uint32_t blurRadiusPx = static_cast<uint32_t>(std::clamp(static_cast<int32_t>(std::ceil(2.5 * static_cast<double>(blurSigmaPx))), 1, 32));

        out_uniforms = AmpUniformsHost
        {
            .Seed = static_cast<uint32_t>(options.AmpSeed),
            .AmpPad0 = 0u,
            .BlurRadiusPx = blurRadiusPx,
            .AmpFlags = 0u,
            .Aspect = 2.5f,
            .WarpKm = 10.0f,
            .WarpWavelengthKm = 45.0f,
            .KContrast = 0.75f,
            .UContrast = 0.25f,
            .FoldURel = static_cast<float>(options.AmpFoldURel),
            .FoldURefMYr = foldURefMYr,
            .SegmentKm = static_cast<float>(options.AmpSegmentKm),
            .OldBeltKBoost = static_cast<float>(options.AmpOldBeltKBoost),
            .OldBeltExhumLo = static_cast<float>(options.AmpOldBeltExhumLo),
            .OldBeltExhumHi = static_cast<float>(options.AmpOldBeltExhumHi),
            .EdotP50 = edotP50,
            .EdotP90 = edotP90,
            .PlainsURel = static_cast<float>(options.AmpPlainsURel),
            .PlainsURefMYr = plainsURefMYr,
            .BlurSigmaPx = blurSigmaPx,
        };
    }
}
