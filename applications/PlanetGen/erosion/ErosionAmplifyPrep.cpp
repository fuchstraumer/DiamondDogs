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
                              AmpUniformsHost& out_uniforms,
                              std::vector<VolcanoSiteHost>& out_sites,
                              int32_t& out_strato_count,
                              int32_t& out_scoria_count)
    {
        const int32_t width = patch.Width;
        const int32_t height = patch.Height;
        const int32_t cellCount = width * height;
        const float landThreshold = k_LandSentinel * 0.5f;

        std::vector<float> landEdot;
        landEdot.reserve(static_cast<size_t>(cellCount));
        std::vector<float> landGrowth;
        landGrowth.reserve(static_cast<size_t>(cellCount));

        for (int32_t i = 0; i < cellCount; ++i)
        {
            if (patch.OceanBase[static_cast<size_t>(i)] <= landThreshold)
            {
                landEdot.push_back(patch.EdotPerMy[static_cast<size_t>(i)]);
                landGrowth.push_back(patch.VolcGrowthKmMy[static_cast<size_t>(i)]);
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

        out_sites.clear();
        out_strato_count = 0;
        out_scoria_count = 0;

        if (options.AmpVolcanoes && !landGrowth.empty())
        {
            const float p90 = percentileOf(landGrowth, 90.0);
            const float p92 = percentileOf(landGrowth, 92.0);
            const float p98 = percentileOf(landGrowth, 98.0);

            if (p98 > 1.0e-6f)
            {
                constexpr int32_t k_CoastGuardPx = 4;
                std::vector<uint8_t> interior(static_cast<size_t>(cellCount), 0u);

                for (int32_t y = k_CoastGuardPx; y < height - k_CoastGuardPx; ++y)
                {
                    for (int32_t x = k_CoastGuardPx; x < width - k_CoastGuardPx; ++x)
                    {
                        bool ok = true;

                        for (int32_t dy = -k_CoastGuardPx; dy <= k_CoastGuardPx && ok; ++dy)
                        {
                            for (int32_t dx = -k_CoastGuardPx; dx <= k_CoastGuardPx; ++dx)
                            {
                                const size_t nIdx = (static_cast<size_t>(y + dy) * static_cast<size_t>(width)) + static_cast<size_t>(x + dx);

                                if (patch.OceanBase[nIdx] > landThreshold)
                                {
                                    ok = false;
                                    break;
                                }
                            }
                        }

                        if (ok)
                        {
                            interior[(static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x)] = 1u;
                        }
                    }
                }

                // Stratovolcanoes: local maxima within 30 km above p90, at least 30 km apart
                const int32_t stratoWinPx = std::max(3, static_cast<int32_t>(std::lround(30000.0 / patch.DxM)));
                const int32_t stratoHalf = stratoWinPx / 2;
                struct Cand
                {
                    int32_t X;
                    int32_t Y;
                    float Growth;
                };
                std::vector<Cand> stratoCands;

                for (int32_t y = k_CoastGuardPx; y < height - k_CoastGuardPx; ++y)
                {
                    for (int32_t x = k_CoastGuardPx; x < width - k_CoastGuardPx; ++x)
                    {
                        const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x);

                        if (interior[idx] == 0u || patch.VolcGrowthKmMy[idx] <= p90)
                        {
                            continue;
                        }

                        const float g = patch.VolcGrowthKmMy[idx];
                        bool isMax = true;
                        const int32_t y0 = std::max(0, y - stratoHalf);
                        const int32_t y1 = std::min(height - 1, y + stratoHalf);
                        const int32_t x0 = std::max(0, x - stratoHalf);
                        const int32_t x1 = std::min(width - 1, x + stratoHalf);

                        for (int32_t ny = y0; ny <= y1 && isMax; ++ny)
                        {
                            for (int32_t nx = x0; nx <= x1; ++nx)
                            {
                                if (patch.VolcGrowthKmMy[(static_cast<size_t>(ny) * static_cast<size_t>(width)) + static_cast<size_t>(nx)] > g)
                                {
                                    isMax = false;
                                    break;
                                }
                            }
                        }

                        if (isMax)
                        {
                            stratoCands.push_back(Cand{ .X = x, .Y = y, .Growth = g });
                        }
                    }
                }

                const auto sortDesc = [](const Cand& a, const Cand& b) -> bool
                {
                    return a.Growth > b.Growth;
                };
                std::ranges::sort(stratoCands, sortDesc);

                const int64_t stratoDist2 = static_cast<int64_t>(stratoWinPx) * static_cast<int64_t>(stratoWinPx);
                std::vector<std::pair<int32_t, int32_t>> stratoAccepted;

                for (const Cand& c : stratoCands)
                {
                    bool clear = true;

                    for (const auto& [ax, ay] : stratoAccepted)
                    {
                        const int64_t dx = static_cast<int64_t>(c.X - ax);
                        const int64_t dy = static_cast<int64_t>(c.Y - ay);

                        if ((dx * dx) + (dy * dy) < stratoDist2)
                        {
                            clear = false;
                            break;
                        }
                    }

                    if (clear)
                    {
                        stratoAccepted.emplace_back(c.X, c.Y);
                        const size_t idx = (static_cast<size_t>(c.Y) * static_cast<size_t>(width)) + static_cast<size_t>(c.X);
                        const float hM = std::min(2500.0f, 150.0f * patch.VolcKm[idx]);
                        out_sites.push_back(VolcanoSiteHost
                        {
                            .PosXM = static_cast<float>(patch.OriginXM + (static_cast<double>(c.X) * patch.DxM)),
                            .PosYM = static_cast<float>(patch.OriginYM + (static_cast<double>(c.Y) * patch.DxM)),
                            .HeightM = hM,
                            .RadiusM = 10000.0f,
                            .CraterRadiusM = 500.0f,
                            .CraterDepthM = 150.0f,
                            .IsStrato = 1u,
                            .Pad = 0u,
                        });
                        ++out_strato_count;
                    }
                }

                // Scoria cones: p92..p98, 12 km Poisson thinning
                std::vector<std::pair<int32_t, int32_t>> scoriaCands;

                for (int32_t y = k_CoastGuardPx; y < height - k_CoastGuardPx; ++y)
                {
                    for (int32_t x = k_CoastGuardPx; x < width - k_CoastGuardPx; ++x)
                    {
                        const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x);
                        const float g = patch.VolcGrowthKmMy[idx];

                        if (interior[idx] != 0u && g > p92 && g <= p98)
                        {
                            scoriaCands.emplace_back(x, y);
                        }
                    }
                }

                uint64_t rngState = static_cast<uint64_t>(static_cast<uint32_t>(options.AmpSeed)) * 6364136223846793005ull + 1442695040888963407ull;

                for (size_t i = scoriaCands.size(); i > 1u; --i)
                {
                    rngState = (rngState * 6364136223846793005ull) + 1442695040888963407ull;
                    const size_t j = static_cast<size_t>((rngState >> 32u) % i);
                    std::swap(scoriaCands[i - 1u], scoriaCands[j]);
                }

                const double scoriaSpacePx = 12000.0 / patch.DxM;
                const double scoriaDist2 = scoriaSpacePx * scoriaSpacePx;
                std::vector<std::pair<int32_t, int32_t>> scoriaAccepted;

                for (const auto& [cx, cy] : scoriaCands)
                {
                    bool clear = true;

                    for (const auto& [ax, ay] : scoriaAccepted)
                    {
                        const double dx = static_cast<double>(cx - ax);
                        const double dy = static_cast<double>(cy - ay);

                        if ((dx * dx) + (dy * dy) < scoriaDist2)
                        {
                            clear = false;
                            break;
                        }
                    }

                    if (clear)
                    {
                        scoriaAccepted.emplace_back(cx, cy);
                        const size_t idx = (static_cast<size_t>(cy) * static_cast<size_t>(width)) + static_cast<size_t>(cx);
                        const float frac = std::clamp((patch.VolcGrowthKmMy[idx] - p92) / 0.2f, 0.0f, 1.0f);
                        out_sites.push_back(VolcanoSiteHost
                        {
                            .PosXM = static_cast<float>(patch.OriginXM + (static_cast<double>(cx) * patch.DxM)),
                            .PosYM = static_cast<float>(patch.OriginYM + (static_cast<double>(cy) * patch.DxM)),
                            .HeightM = 100.0f + (150.0f * frac),
                            .RadiusM = 1000.0f,
                            .CraterRadiusM = 0.0f,
                            .CraterDepthM = 0.0f,
                            .IsStrato = 0u,
                            .Pad = 0u,
                        });
                        ++out_scoria_count;
                    }
                }
            }
        }

        const double blockPx = std::max(4.0, std::round(25000.0 / patch.DxM));
        const float blurSigmaPx = static_cast<float>(0.45 * blockPx);
        const uint32_t blurRadiusPx = static_cast<uint32_t>(std::clamp(static_cast<int32_t>(std::ceil(2.5 * static_cast<double>(blurSigmaPx))), 1, 32));

        out_uniforms = AmpUniformsHost
        {
            .Seed = static_cast<uint32_t>(options.AmpSeed),
            .VolcanoCount = static_cast<uint32_t>(out_sites.size()),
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
            .VolcanoKMult = static_cast<float>(options.AmpVolcanoKMult),
            .AmpPad0 = 0.0f,
            .AmpPad1 = 0.0f,
            .AmpPad2 = 0.0f,
        };
    }
}
