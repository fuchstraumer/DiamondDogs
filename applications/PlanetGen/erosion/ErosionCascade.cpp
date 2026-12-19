#include "ErosionCascade.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>
#include <vector>

namespace
{
    void Edt1D(std::span<const float> f, std::span<float> d, std::vector<int32_t>& v, std::vector<float>& z);
    std::vector<float> ComputeSignedDistanceField(std::span<const float> ocean_base, int32_t width, int32_t height);
    std::array<float, 4> CubicBSplineWeights(double t) noexcept;
    float SampleCubicBSpline(std::span<const float> field, int32_t width, int32_t height, double sx, double sy) noexcept;
}

namespace planet::erosion
{
    PatchData UpsampleCascadeLevel(const PatchData& coarse_patch,
                                   const LevelOutputs& coarse_out,
                                   double roi_center_x,
                                   double roi_center_y,
                                   int32_t zoom_factor,
                                   int32_t fine_width,
                                   int32_t fine_height,
                                   int32_t fine_level,
                                   double fine_u_octave)
    {
        const int32_t cw = coarse_patch.Width;
        const int32_t ch = coarse_patch.Height;
        const double invZoom = 1.0 / static_cast<double>(zoom_factor);
        const double spanX = static_cast<double>(fine_width) * invZoom;
        const double spanY = static_cast<double>(fine_height) * invZoom;

        const double maxOriginX = std::max(2.0, static_cast<double>(cw) - 2.0 - spanX);
        const double maxOriginY = std::max(2.0, static_cast<double>(ch) - 2.0 - spanY);
        const double x0 = std::clamp((roi_center_x * static_cast<double>(cw)) - (0.5 * spanX), 2.0, maxOriginX);
        const double y0 = std::clamp((roi_center_y * static_cast<double>(ch)) - (0.5 * spanY), 2.0, maxOriginY);

        const std::vector<float> coarseSdf = ComputeSignedDistanceField(coarse_patch.OceanBase, cw, ch);
        const size_t fineCount = static_cast<size_t>(fine_width) * static_cast<size_t>(fine_height);

        PatchData fine{};
        fine.Width = fine_width;
        fine.Height = fine_height;
        fine.DxM = coarse_patch.DxM * invZoom;
        fine.OriginXM = coarse_patch.OriginXM + (x0 * coarse_patch.DxM);
        fine.OriginYM = coarse_patch.OriginYM + (y0 * coarse_patch.DxM);
        fine.WindX = coarse_patch.WindX;
        fine.WindY = coarse_patch.WindY;
        fine.StartH.resize(fineCount, 0.0f);
        fine.InitialSediment.resize(fineCount, 0.0f);
        fine.InitialWear.resize(fineCount, 0.0f);
        fine.CoarseRefH.resize(fineCount, 0.0f);
        fine.SeafloorH.resize(fineCount, 0.0f);
        fine.UpliftRate.resize(fineCount, 0.0f);
        fine.KMult.resize(fineCount, 1.0f);
        fine.Precip.resize(fineCount, 1.0f);
        fine.OceanBase.resize(fineCount, k_LandSentinel);
        fine.EdgeInflow.resize(fineCount, 0.0f);
        fine.HasStrata = coarse_patch.HasStrata;
        fine.StrataGpu = coarse_patch.StrataGpu;
        fine.FoldStrikeEast.resize(fineCount, 1.0f);
        fine.FoldStrikeNorth.resize(fineCount, 0.0f);
        fine.BandStrength.resize(fineCount, 0.0f);
        fine.FoldWavelengthKm.resize(fineCount, 18.0f);
        fine.OctaveWave.resize(fineCount, 0.0f);

        for (int32_t fy = 0; fy < fine_height; ++fy)
        {
            const double sy = y0 + ((static_cast<double>(fy) + 0.5) * invZoom) - 0.5;

            for (int32_t fx = 0; fx < fine_width; ++fx)
            {
                const double sx = x0 + ((static_cast<double>(fx) + 0.5) * invZoom) - 0.5;
                const size_t idx = (static_cast<size_t>(fy) * static_cast<size_t>(fine_width)) + static_cast<size_t>(fx);

                const float sdfVal = SampleCubicBSpline(coarseSdf, cw, ch, sx, sy);
                const float bedVal = SampleCubicBSpline(coarse_out.BedrockH, cw, ch, sx, sy);
                const float sedVal = std::max(0.0f, SampleCubicBSpline(coarse_out.SedimentH, cw, ch, sx, sy));
                const float wearVal = std::max(0.0f, SampleCubicBSpline(coarse_out.WearH, cw, ch, sx, sy));
                const float seaVal = SampleCubicBSpline(coarse_patch.SeafloorH, cw, ch, sx, sy);
                const float upliftVal = SampleCubicBSpline(coarse_patch.UpliftRate, cw, ch, sx, sy);
                const float kMultVal = std::max(0.05f, SampleCubicBSpline(coarse_patch.KMult, cw, ch, sx, sy));
                const float precipVal = std::max(0.0f, SampleCubicBSpline(coarse_patch.Precip, cw, ch, sx, sy));

                fine.UpliftRate[idx] = upliftVal;
                fine.KMult[idx] = kMultVal;
                fine.Precip[idx] = precipVal;
                fine.InitialWear[idx] = wearVal;

                const float strikeEastVal = SampleCubicBSpline(coarse_patch.FoldStrikeEast, cw, ch, sx, sy);
                const float strikeNorthVal = SampleCubicBSpline(coarse_patch.FoldStrikeNorth, cw, ch, sx, sy);
                const float strikeNormVal = std::hypot(strikeEastVal, strikeNorthVal);
                const float strikeE = (strikeNormVal > 1.0e-6f) ? (strikeEastVal / strikeNormVal) : 1.0f;
                const float strikeN = (strikeNormVal > 1.0e-6f) ? (strikeNorthVal / strikeNormVal) : 0.0f;
                const float bandVal = std::max(0.0f, SampleCubicBSpline(coarse_patch.BandStrength, cw, ch, sx, sy));
                const float wavelengthKm = std::max(1.0f, SampleCubicBSpline(coarse_patch.FoldWavelengthKm, cw, ch, sx, sy));
                fine.FoldStrikeEast[idx] = strikeE;
                fine.FoldStrikeNorth[idx] = strikeN;
                fine.BandStrength[idx] = bandVal;
                fine.FoldWavelengthKm[idx] = wavelengthKm;

                const double xM = fine.OriginXM + (static_cast<double>(fx) * fine.DxM);
                const double yM = fine.OriginYM + (static_cast<double>(fy) * fine.DxM);
                const double acrossM = (-xM * static_cast<double>(strikeN)) + (yM * static_cast<double>(strikeE));
                const double fineWavelengthM = static_cast<double>(wavelengthKm) * 1000.0 / std::pow(2.0, fine_level);
                const double phase = 2.0 * std::numbers::pi * acrossM / fineWavelengthM;
                const float octaveWaveVal = bandVal * static_cast<float>(std::cos(phase));
                fine.OctaveWave[idx] = octaveWaveVal;

                if (fine_u_octave > 0.0)
                {
                    fine.UpliftRate[idx] += static_cast<float>(fine_u_octave * 1.0e-3 * static_cast<double>(octaveWaveVal));
                }

                if (sdfVal < 0.0f)
                {
                    fine.OceanBase[idx] = 0.0f;
                    fine.StartH[idx] = 0.0f;
                    fine.InitialSediment[idx] = 0.0f;
                    fine.CoarseRefH[idx] = 0.0f;
                    fine.SeafloorH[idx] = std::min(seaVal, -1.0f);
                }
                else
                {
                    fine.OceanBase[idx] = k_LandSentinel;
                    fine.StartH[idx] = std::max(bedVal, 0.5f);
                    fine.InitialSediment[idx] = sedVal;
                    fine.CoarseRefH[idx] = fine.StartH[idx] + fine.InitialSediment[idx];
                    fine.SeafloorH[idx] = 0.0f;
                }
            }
        }

        // Inject coarse drainage area along the 4 inner-border rings where upstream coarse cells
        // sit higher than the ROI interior, so rivers crossing into the fine window keep full flow.
        const float coarseCellArea = static_cast<float>(coarse_patch.DxM * coarse_patch.DxM);

        const auto injectBorderInflow = [&](int32_t fx, int32_t fy, int32_t out_dx, int32_t out_dy)
        {
            const size_t fineIdx = (static_cast<size_t>(fy) * static_cast<size_t>(fine_width)) + static_cast<size_t>(fx);

            if (fine.OceanBase[fineIdx] > k_LandSentinel * 0.5f)
            {
                return;
            }

            const double sx = x0 + ((static_cast<double>(fx) + 0.5) * invZoom) - 0.5;
            const double sy = y0 + ((static_cast<double>(fy) + 0.5) * invZoom) - 0.5;
            const int32_t cxIn = std::clamp(static_cast<int32_t>(std::lround(sx)), 0, cw - 1);
            const int32_t cyIn = std::clamp(static_cast<int32_t>(std::lround(sy)), 0, ch - 1);
            const int32_t cxOut = std::clamp(cxIn + out_dx, 0, cw - 1);
            const int32_t cyOut = std::clamp(cyIn + out_dy, 0, ch - 1);

            const size_t idxIn = (static_cast<size_t>(cyIn) * static_cast<size_t>(cw)) + static_cast<size_t>(cxIn);
            const size_t idxOut = (static_cast<size_t>(cyOut) * static_cast<size_t>(cw)) + static_cast<size_t>(cxOut);

            if (coarse_patch.OceanBase[idxOut] > k_LandSentinel * 0.5f)
            {
                return;
            }

            const float hIn = coarse_out.BedrockH[idxIn] + coarse_out.SedimentH[idxIn];
            const float hOut = coarse_out.BedrockH[idxOut] + coarse_out.SedimentH[idxOut];

            if (hOut > hIn)
            {
                const float excessArea = std::max(0.0f, coarse_out.DrainArea[idxOut] - coarseCellArea);
                fine.EdgeInflow[fineIdx] += excessArea * static_cast<float>(invZoom);
            }
        };

        for (int32_t fx = 1; fx + 1 < fine_width; ++fx)
        {
            injectBorderInflow(fx, 1, 0, -1);
            injectBorderInflow(fx, fine_height - 2, 0, 1);
        }

        for (int32_t fy = 1; fy + 1 < fine_height; ++fy)
        {
            injectBorderInflow(1, fy, -1, 0);
            injectBorderInflow(fine_width - 2, fy, 1, 0);
        }

        return fine;
    }
}

namespace
{
    // Exact O(N) 1D squared Euclidean distance transform (Felzenszwalb & Huttenlocher 2012).
    void Edt1D(std::span<const float> f, std::span<float> d, std::vector<int32_t>& v, std::vector<float>& z)
    {
        const int32_t n = static_cast<int32_t>(f.size());
        v.resize(static_cast<size_t>(n));
        z.resize(static_cast<size_t>(n + 1));

        int32_t k = 0;
        v[0] = 0;
        z[0] = -std::numeric_limits<float>::infinity();
        z[1] = std::numeric_limits<float>::infinity();

        for (int32_t q = 1; q < n; ++q)
        {
            float s = 0.0f;

            while (true)
            {
                const int32_t vk = v[static_cast<size_t>(k)];
                const float fq = f[static_cast<size_t>(q)];
                const float fv = f[static_cast<size_t>(vk)];
                s = ((fq + static_cast<float>(q * q)) - (fv + static_cast<float>(vk * vk)))
                    / static_cast<float>(2 * (q - vk));

                if (s > z[static_cast<size_t>(k)] || k == 0)
                {
                    if (s <= z[static_cast<size_t>(k)] && k == 0)
                    {
                        break;
                    }

                    break;
                }

                --k;
            }

            ++k;
            v[static_cast<size_t>(k)] = q;
            z[static_cast<size_t>(k)] = s;
            z[static_cast<size_t>(k + 1)] = std::numeric_limits<float>::infinity();
        }

        k = 0;

        for (int32_t q = 0; q < n; ++q)
        {
            while (z[static_cast<size_t>(k + 1)] < static_cast<float>(q))
            {
                ++k;
            }

            const int32_t vk = v[static_cast<size_t>(k)];
            const float diff = static_cast<float>(q - vk);
            d[static_cast<size_t>(q)] = (diff * diff) + f[static_cast<size_t>(vk)];
        }
    }

    std::vector<float> ComputeSignedDistanceField(std::span<const float> ocean_base, int32_t width, int32_t height)
    {
        const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
        constexpr float k_Inf = 1.0e20f;

        const auto runEdt2D = [&](bool target_ocean) -> std::vector<float>
        {
            std::vector<float> grid(count, k_Inf);

            for (size_t i = 0u; i < count; ++i)
            {
                const bool isOcean = ocean_base[i] > (planet::erosion::k_LandSentinel * 0.5f);

                if (isOcean == target_ocean)
                {
                    grid[i] = 0.0f;
                }
            }

            std::vector<float> tmp(count, 0.0f);
            std::vector<float> lineIn(static_cast<size_t>(std::max(width, height)), 0.0f);
            std::vector<float> lineOut(static_cast<size_t>(std::max(width, height)), 0.0f);
            std::vector<int32_t> v;
            std::vector<float> z;

            for (int32_t x = 0; x < width; ++x)
            {
                for (int32_t y = 0; y < height; ++y)
                {
                    lineIn[static_cast<size_t>(y)] = grid[(static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x)];
                }

                Edt1D(std::span{ lineIn.data(), static_cast<size_t>(height) },
                      std::span{ lineOut.data(), static_cast<size_t>(height) },
                      v,
                      z);

                for (int32_t y = 0; y < height; ++y)
                {
                    tmp[(static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x)] = lineOut[static_cast<size_t>(y)];
                }
            }

            for (int32_t y = 0; y < height; ++y)
            {
                const size_t rowBase = static_cast<size_t>(y) * static_cast<size_t>(width);
                Edt1D(std::span{ tmp.data() + rowBase, static_cast<size_t>(width) },
                      std::span{ grid.data() + rowBase, static_cast<size_t>(width) },
                      v,
                      z);
            }

            return grid;
        };

        const std::vector<float> distToOceanSq = runEdt2D(true);
        const std::vector<float> distToLandSq = runEdt2D(false);
        std::vector<float> sdf(count, 0.0f);

        for (size_t i = 0u; i < count; ++i)
        {
            const bool isOcean = ocean_base[i] > (planet::erosion::k_LandSentinel * 0.5f);
            sdf[i] = isOcean ? -std::sqrt(distToLandSq[i]) : std::sqrt(distToOceanSq[i]);
        }

        return sdf;
    }

    std::array<float, 4> CubicBSplineWeights(double t) noexcept
    {
        const double omt = 1.0 - t;
        const double t2 = t * t;
        const double t3 = t2 * t;
        return std::array<float, 4>
        {
            static_cast<float>((omt * omt * omt) / 6.0),
            static_cast<float>(((3.0 * t3) - (6.0 * t2) + 4.0) / 6.0),
            static_cast<float>(((-3.0 * t3) + (3.0 * t2) + (3.0 * t) + 1.0) / 6.0),
            static_cast<float>(t3 / 6.0),
        };
    }

    float SampleCubicBSpline(std::span<const float> field, int32_t width, int32_t height, double sx, double sy) noexcept
    {
        const int32_t ix = static_cast<int32_t>(std::floor(sx));
        const int32_t iy = static_cast<int32_t>(std::floor(sy));
        const std::array<float, 4> wx = CubicBSplineWeights(sx - static_cast<double>(ix));
        const std::array<float, 4> wy = CubicBSplineWeights(sy - static_cast<double>(iy));

        float sum = 0.0f;

        for (int32_t ky = 0; ky < 4; ++ky)
        {
            const int32_t cy = std::clamp(iy + ky - 1, 0, height - 1);
            const size_t rowBase = static_cast<size_t>(cy) * static_cast<size_t>(width);
            float rowSum = 0.0f;

            for (int32_t kx = 0; kx < 4; ++kx)
            {
                const int32_t cx = std::clamp(ix + kx - 1, 0, width - 1);
                rowSum += wx[static_cast<size_t>(kx)] * field[rowBase + static_cast<size_t>(cx)];
            }

            sum += wy[static_cast<size_t>(ky)] * rowSum;
        }

        return sum;
    }
}
