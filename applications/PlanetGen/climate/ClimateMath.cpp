#include "ClimateMath.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <cmath>

namespace planet::climate
{
namespace
{
    constexpr double k_ArrheniusRefK = 288.0;
    constexpr double k_ArrheniusSlopeK = 5419.0;
    constexpr double k_BetaMin = 0.5;
    constexpr double k_BetaMax = 80.0;
    constexpr double k_EarthPressurePa = 101325.0;
    constexpr double k_EarthWaterAirRatio = 18.01528 / 28.97;
    constexpr double k_Lv = 2.5e6;
    constexpr double k_Rv = 461.5;
    constexpr double k_KelvinOffset = 273.15;
    constexpr int32_t k_FloatLanes = 8;
    constexpr int32_t k_DoubleLanes = 4;

    math::Double3 EastAxis(const SphereMeshFV& mesh, size_t cell) noexcept;
    math::Double3 NorthAxis(const SphereMeshFV& mesh, size_t cell) noexcept;
    math::Double3 CenterChord(const SphereMeshFV& mesh, size_t cell, size_t neighbor) noexcept;
    double HorizontalSum(math::DoubleVector value) noexcept;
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

double SaturationSpecificHumidity(double temp_c, double pressure_pa) noexcept
{
    return SaturationSpecificHumidity(temp_c, pressure_pa, k_EarthWaterAirRatio);
}

double DqStarDT(double temp_k, double pressure_pa, double water_air_molar_ratio) noexcept
{
    const double qStar = water_air_molar_ratio
        * SaturationVaporPressurePa(temp_k - k_KelvinOffset)
        / std::max(pressure_pa, 100.0);
    return qStar * k_Lv / (k_Rv * temp_k * temp_k);
}

double DqStarDT(double temp_k) noexcept
{
    return DqStarDT(temp_k, k_EarthPressurePa, k_EarthWaterAirRatio);
}

double ComputeBeta(double t_surf_c, double beta0) noexcept
{
    const double tK = t_surf_c + k_KelvinOffset;
    const double exponent = k_ArrheniusSlopeK * (tK - k_ArrheniusRefK) / (k_ArrheniusRefK * k_ArrheniusRefK);
    return std::clamp(beta0 * std::exp(exponent), k_BetaMin, k_BetaMax);
}

EdgeTangent ProjectChordToTangent(const SphereMeshFV& mesh, int32_t cell, int32_t neighbor) noexcept
{
    const size_t sc = static_cast<size_t>(cell);
    const math::Double3 chord = CenterChord(mesh, sc, static_cast<size_t>(neighbor));

    return EdgeTangent{ chord.Dot(EastAxis(mesh, sc)), chord.Dot(NorthAxis(mesh, sc)) };
}

EdgeOutwardUnit ComputeEdgeOutwardUnit(const SphereMeshFV& mesh, int32_t cell, int32_t neighbor) noexcept
{
    const EdgeTangent tangent = ProjectChordToTangent(mesh, cell, neighbor);
    const double length = std::hypot(tangent.East, tangent.North);

    if (length <= 1e-12)
    {
        return EdgeOutwardUnit{ 0.0, 0.0, mesh.DxM };
    }

    return EdgeOutwardUnit{ tangent.East / length, tangent.North / length, length * mesh.RadiusM };
}

void ProjectTangentToCartesian(const SphereMeshFV& mesh,
                               std::span<const float> east,
                               std::span<const float> north,
                               std::span<double> out_x,
                               std::span<double> out_y,
                               std::span<double> out_z) noexcept
{
    const size_t n = static_cast<size_t>(mesh.CellCount);
    const std::array<const std::vector<float>*, 3> eastAxes{ &mesh.EastX, &mesh.EastY, &mesh.EastZ };
    const std::array<const std::vector<float>*, 3> northAxes{ &mesh.NorthX, &mesh.NorthY, &mesh.NorthZ };
    const std::array<std::span<double>, 3> outs{ out_x, out_y, out_z };

    for (size_t axis = 0; axis < 3; ++axis)
    {
        const float* eastAxis = eastAxes[axis]->data();
        const float* northAxis = northAxes[axis]->data();
        double* out = outs[axis].data();
        size_t i = 0;

        for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
        {
            const math::DoubleVector ue = math::DoubleVector::LoadFloat(east.data() + i);
            const math::DoubleVector un = math::DoubleVector::LoadFloat(north.data() + i);
            const math::DoubleVector ae = math::DoubleVector::LoadFloat(eastAxis + i);
            const math::DoubleVector an = math::DoubleVector::LoadFloat(northAxis + i);

            ue.MultiplyAdd(ae, un * an).Store(out + i);
        }

        for (; i < n; ++i)
        {
            out[i] = static_cast<double>(east[i]) * eastAxis[i]
                + static_cast<double>(north[i]) * northAxis[i];
        }
    }
}

void ProjectTangentToCartesian(const SphereMeshFV& mesh,
                               std::span<const float> east,
                               std::span<const float> north,
                               std::span<float> out_x,
                               std::span<float> out_y,
                               std::span<float> out_z) noexcept
{
    const size_t n = static_cast<size_t>(mesh.CellCount);
    const std::array<const std::vector<float>*, 3> eastAxes{ &mesh.EastX, &mesh.EastY, &mesh.EastZ };
    const std::array<const std::vector<float>*, 3> northAxes{ &mesh.NorthX, &mesh.NorthY, &mesh.NorthZ };
    const std::array<std::span<float>, 3> outs{ out_x, out_y, out_z };

    for (size_t axis = 0; axis < 3; ++axis)
    {
        const float* eastAxis = eastAxes[axis]->data();
        const float* northAxis = northAxes[axis]->data();
        float* out = outs[axis].data();
        size_t i = 0;

        for (; i + k_FloatLanes <= n; i += k_FloatLanes)
        {
            const math::FloatVector8 ue = math::FloatVector8::Load(east.data() + i);
            const math::FloatVector8 un = math::FloatVector8::Load(north.data() + i);
            const math::FloatVector8 ae = math::FloatVector8::Load(eastAxis + i);
            const math::FloatVector8 an = math::FloatVector8::Load(northAxis + i);

            ue.MultiplyAdd(ae, un * an).Store(out + i);
        }

        for (; i < n; ++i)
        {
            out[i] = east[i] * eastAxis[i] + north[i] * northAxis[i];
        }
    }
}

double DotDouble(std::span<const float> a, std::span<const float> b) noexcept
{
    const size_t n = a.size();
    math::DoubleVector sum = math::DoubleVector::Zero();
    size_t i = 0;

    for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
    {
        const math::DoubleVector va = math::DoubleVector::LoadFloat(a.data() + i);
        const math::DoubleVector vb = math::DoubleVector::LoadFloat(b.data() + i);
        sum = va.MultiplyAdd(vb, sum);
    }

    double total = HorizontalSum(sum);

    for (; i < n; ++i)
    {
        total += static_cast<double>(a[i]) * static_cast<double>(b[i]);
    }

    return total;
}

double DotDouble(std::span<const double> a, std::span<const double> b) noexcept
{
    const size_t n = a.size();
    math::DoubleVector sum = math::DoubleVector::Zero();
    size_t i = 0;

    for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
    {
        sum = math::DoubleVector::Load(a.data() + i).MultiplyAdd(math::DoubleVector::Load(b.data() + i), sum);
    }

    double total = HorizontalSum(sum);

    for (; i < n; ++i)
    {
        total += a[i] * b[i];
    }

    return total;
}

double Norm2Double(std::span<const double> a) noexcept
{
    return std::sqrt(DotDouble(a, a));
}

void AxpyDouble(std::span<double> y, double alpha, std::span<const double> x) noexcept
{
    const size_t n = y.size();
    const math::DoubleVector vAlpha = math::DoubleVector::Replicate(alpha);
    size_t i = 0;

    for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
    {
        vAlpha.MultiplyAdd(math::DoubleVector::Load(x.data() + i), math::DoubleVector::Load(y.data() + i))
            .Store(y.data() + i);
    }

    for (; i < n; ++i)
    {
        y[i] += alpha * x[i];
    }
}

void ScaleAddDouble(std::span<double> y, double scale, std::span<const double> x) noexcept
{
    const size_t n = y.size();
    const math::DoubleVector vScale = math::DoubleVector::Replicate(scale);
    size_t i = 0;

    for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
    {
        math::DoubleVector::Load(y.data() + i)
            .MultiplyAdd(vScale, math::DoubleVector::Load(x.data() + i))
            .Store(y.data() + i);
    }

    for (; i < n; ++i)
    {
        y[i] = scale * y[i] + x[i];
    }
}

void WidenToDouble(std::span<const float> src, std::span<double> dst) noexcept
{
    const size_t n = src.size();
    size_t i = 0;

    for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
    {
        math::DoubleVector::LoadFloat(src.data() + i).Store(dst.data() + i);
    }

    for (; i < n; ++i)
    {
        dst[i] = static_cast<double>(src[i]);
    }
}

void NarrowToFloat(std::span<const double> src, std::span<float> dst) noexcept
{
    const size_t n = src.size();
    size_t i = 0;

    for (; i + k_DoubleLanes <= n; i += k_DoubleLanes)
    {
        math::DoubleVector::Load(src.data() + i).StoreFloat(dst.data() + i);
    }

    for (; i < n; ++i)
    {
        dst[i] = static_cast<float>(src[i]);
    }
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
    math::Double3 EastAxis(const SphereMeshFV& mesh, size_t cell) noexcept
    {
        return math::Double3{ mesh.EastX[cell], mesh.EastY[cell], mesh.EastZ[cell] };
    }

    math::Double3 NorthAxis(const SphereMeshFV& mesh, size_t cell) noexcept
    {
        return math::Double3{ mesh.NorthX[cell], mesh.NorthY[cell], mesh.NorthZ[cell] };
    }

    math::Double3 CenterChord(const SphereMeshFV& mesh, size_t cell, size_t neighbor) noexcept
    {
        return math::Double3{ static_cast<double>(mesh.DirX[neighbor] - mesh.DirX[cell]),
                              static_cast<double>(mesh.DirY[neighbor] - mesh.DirY[cell]),
                              static_cast<double>(mesh.DirZ[neighbor] - mesh.DirZ[cell]) };
    }

    double HorizontalSum(math::DoubleVector value) noexcept
    {
        std::array<double, k_DoubleLanes> lanes{};
        value.Store(lanes.data());

        return (lanes[0] + lanes[1]) + (lanes[2] + lanes[3]);
    }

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
