#include "ClimateMath.hpp"
#include "ClimateConstants.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <cmath>

namespace planet::climate
{
namespace
{
    constexpr double k_Lv = 2.5e6;
    constexpr double k_Rv = 461.5;
    constexpr double k_KelvinOffset = 273.15;
    constexpr int32_t k_FloatLanes = 8;

    std::vector<float> BuildGaussianKernel(double sigma_px, int32_t max_radius);
    void BlurRows(int32_t pad_w,
                  int32_t pad_h,
                  std::span<const float> kernel,
                  std::span<const float> src,
                  std::span<float> dst);
    void BlurColumns(int32_t pad_w,
                     int32_t pad_h,
                     std::span<const float> kernel,
                     std::span<const float> src,
                     std::span<float> dst);
}

double SaturationVaporPressurePa(double temp_c) noexcept
{
    return 611.2 * std::exp((17.67 * temp_c) / (temp_c + 243.5));
}

std::span<const uint32_t> GetPerformanceCoreIds() noexcept
{
    static const foundation::threading::CpuTopology s_Topology =
        foundation::threading::CpuTopology::Query(foundation::threading::CpuTopology::PhysicalCoresOnly::True);
    const std::span<const uint32_t> pCores = s_Topology.PerformanceCores();

    if (!pCores.empty())
    {
        return pCores;
    }

    return s_Topology.AllCores();
}

double SaturationSpecificHumidity(double temp_c,
                                  double pressure_pa,
                                  double water_air_molar_ratio) noexcept
{
    const double tClamped = std::clamp(temp_c, -80.0, 60.0);
    return water_air_molar_ratio * SaturationVaporPressurePa(tClamped) / std::max(pressure_pa, 100.0);
}

double DqStarDT(double temp_k, double pressure_pa, double water_air_molar_ratio) noexcept
{
    const double qStar = water_air_molar_ratio
        * SaturationVaporPressurePa(temp_k - k_KelvinOffset)
        / std::max(pressure_pa, 100.0);
    return qStar * k_Lv / (k_Rv * temp_k * temp_k);
}

double ComputeBeta(double t_surf_c, double beta0) noexcept
{
    const double tK = t_surf_c + k_KelvinOffset;
    const double exponent = LfpmPhysicsConstants::k_ArrheniusSlopeOverRefSq
        * (tK - LfpmPhysicsConstants::k_ArrheniusRefK);
    return std::clamp(beta0 * std::exp(exponent),
                      LfpmPhysicsConstants::k_BetaMin,
                      LfpmPhysicsConstants::k_BetaMax);
}

void GaussianBlur2D(int32_t pad_w,
                    int32_t pad_h,
                    double sigma_px,
                    std::span<const float> src,
                    std::vector<float>& dst,
                    std::vector<float>& scratch)
{
    const size_t count = static_cast<size_t>(pad_w) * static_cast<size_t>(pad_h);
    dst.resize(count);
    scratch.resize(count);

    const std::vector<float> kernel = BuildGaussianKernel(sigma_px, std::max(pad_w, pad_h));

    BlurRows(pad_w, pad_h, kernel, src, scratch);
    BlurColumns(pad_w, pad_h, kernel, scratch, dst);
}

namespace
{
    std::vector<float> BuildGaussianKernel(double sigma_px, int32_t max_radius)
    {
        const double sigma = std::max(sigma_px, 0.5);
        const int32_t radius = std::min(static_cast<int32_t>(std::ceil(3.0 * sigma)), max_radius);
        std::vector<double> weights(static_cast<size_t>(2 * radius + 1), 0.0);
        double weightSum = 0.0;

        for (int32_t k = -radius; k <= radius; ++k)
        {
            const double normalized = static_cast<double>(k) / sigma;
            const double weight = std::exp(-0.5 * normalized * normalized);
            weights[static_cast<size_t>(k + radius)] = weight;
            weightSum += weight;
        }

        std::vector<float> kernel(weights.size());

        for (size_t k = 0; k < weights.size(); ++k)
        {
            kernel[k] = static_cast<float>(weights[k] / weightSum);
        }

        return kernel;
    }

    void BlurRows(int32_t pad_w,
                  int32_t pad_h,
                  std::span<const float> kernel,
                  std::span<const float> src,
                  std::span<float> dst)
    {
        const int32_t radius = (static_cast<int32_t>(kernel.size()) - 1) / 2;
        const size_t width = static_cast<size_t>(pad_w);
        const size_t radiusSize = static_cast<size_t>(radius);
        std::vector<float> row(width + 2 * radiusSize);

        for (int32_t iy = 0; iy < pad_h; ++iy)
        {
            const size_t rowBase = static_cast<size_t>(iy) * width;
            std::fill_n(row.begin(), radiusSize, src[rowBase]);
            std::copy_n(src.begin() + static_cast<std::ptrdiff_t>(rowBase), width, row.begin() + radius);
            std::fill_n(row.begin() + radius + pad_w, radiusSize, src[rowBase + width - 1]);

            int32_t ix = 0;

            for (; ix + k_FloatLanes <= pad_w; ix += k_FloatLanes)
            {
                math::FloatVector8 sum = math::FloatVector8::Zero();

                for (int32_t k = 0; k < 2 * radius + 1; ++k)
                {
                    const math::FloatVector8 tap = math::FloatVector8::Load(row.data() + ix + k);
                    sum = tap.MultiplyAdd(math::FloatVector8::Replicate(kernel[static_cast<size_t>(k)]), sum);
                }

                sum.Store(dst.data() + rowBase + static_cast<size_t>(ix));
            }

            for (; ix < pad_w; ++ix)
            {
                float sum = 0.0f;

                for (int32_t k = 0; k < 2 * radius + 1; ++k)
                {
                    sum += kernel[static_cast<size_t>(k)] * row[static_cast<size_t>(ix + k)];
                }

                dst[rowBase + static_cast<size_t>(ix)] = sum;
            }
        }
    }

    void BlurColumns(int32_t pad_w,
                     int32_t pad_h,
                     std::span<const float> kernel,
                     std::span<const float> src,
                     std::span<float> dst)
    {
        const int32_t radius = (static_cast<int32_t>(kernel.size()) - 1) / 2;
        const size_t width = static_cast<size_t>(pad_w);
        const int32_t kernelSize = static_cast<int32_t>(kernel.size());
        std::vector<const float*> rowPtrs(static_cast<size_t>(kernelSize));

        for (int32_t iy = 0; iy < pad_h; ++iy)
        {
            const size_t rowBase = static_cast<size_t>(iy) * width;

            for (int32_t k = -radius; k <= radius; ++k)
            {
                const size_t sampleRow = static_cast<size_t>(std::clamp(iy + k, 0, pad_h - 1));
                rowPtrs[static_cast<size_t>(k + radius)] = src.data() + sampleRow * width;
            }

            int32_t ix = 0;

            for (; ix + k_FloatLanes <= pad_w; ix += k_FloatLanes)
            {
                math::FloatVector8 sum = math::FloatVector8::Zero();

                for (int32_t k = 0; k < kernelSize; ++k)
                {
                    const size_t ks = static_cast<size_t>(k);
                    const math::FloatVector8 tap = math::FloatVector8::Load(rowPtrs[ks] + ix);
                    sum = tap.MultiplyAdd(math::FloatVector8::Replicate(kernel[ks]), sum);
                }

                sum.Store(dst.data() + rowBase + static_cast<size_t>(ix));
            }

            for (; ix < pad_w; ++ix)
            {
                float sum = 0.0f;

                for (int32_t k = 0; k < kernelSize; ++k)
                {
                    const size_t ks = static_cast<size_t>(k);
                    sum += kernel[ks] * rowPtrs[ks][static_cast<size_t>(ix)];
                }

                dst[rowBase + static_cast<size_t>(ix)] = sum;
            }
        }
    }
}
}
