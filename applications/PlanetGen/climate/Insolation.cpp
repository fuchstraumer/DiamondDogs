#include "Insolation.hpp"
#include "ClimateMath.hpp"
#include "ClimateTypes.hpp"
#include "ClimateConstants.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <numbers>
#include <span>
#include <vector>

namespace planet::climate
{
namespace
{
    constexpr double k_DegToRad = std::numbers::pi / 180.0;
    constexpr int32_t k_KeplerIterations = 8;
    constexpr int32_t k_MonthCount = 12;
    constexpr int32_t k_DoubleLanes = 4;
    constexpr int32_t k_MonthVecCount = k_MonthCount / k_DoubleLanes;
    constexpr int32_t k_CellsPerChunk = 2048;

    struct RingProjectionTable
    {
        std::array<math::DoubleVector, k_MonthVecCount> W0;
        std::array<math::DoubleVector, k_MonthVecCount> W1Re;
        std::array<math::DoubleVector, k_MonthVecCount> W1Im;
        std::array<math::DoubleVector, k_MonthVecCount> W2Re;
        std::array<math::DoubleVector, k_MonthVecCount> W2Im;
    };

    double SolveEccentricAnomaly(double mean_anomaly, double ecc) noexcept;
    double DailyMeanInsolation(double sin_lat,
                               double cos_lat,
                               double sin_decl,
                               double cos_decl,
                               double inv_dist_sq,
                               double s0) noexcept;
    double SumDoubleLanes(math::DoubleVector value) noexcept;
    math::DoubleVector DotMonthBlocks(const std::array<math::DoubleVector, k_MonthVecCount>& weights,
                                      const std::array<math::DoubleVector, k_MonthVecCount>& coalbedo) noexcept;
    std::vector<RingProjectionTable> BuildRingProjectionTables(const InsolationHarmonics& harmonics,
                                                               std::span<const double> cos1,
                                                               std::span<const double> sin1,
                                                               std::span<const double> cos2,
                                                               std::span<const double> sin2,
                                                               std::span<const int32_t> m0_idx,
                                                               std::span<const int32_t> m1_idx,
                                                               std::span<const double> m_frac);
    void ProjectCellExactFallback(size_t cell,
                                  size_t n_cells,
                                  size_t row_base,
                                  const InsolationHarmonics& harmonics,
                                  std::span<const float> cell_albedo_12months,
                                  std::span<const double> cos1,
                                  std::span<const double> sin1,
                                  std::span<const double> cos2,
                                  std::span<const double> sin2,
                                  std::span<const int32_t> m0_idx,
                                  std::span<const int32_t> m1_idx,
                                  std::span<const double> m_frac,
                                  double inv_n,
                                  double two_inv_n,
                                  std::span<float> out_f0,
                                  std::span<float> out_f1_re,
                                  std::span<float> out_f1_im,
                                  std::span<float> out_f2_re,
                                  std::span<float> out_f2_im) noexcept;
}

ClimateResult<InsolationHarmonics> ComputeInsolationHarmonics(const SphereMeshFV& mesh,
                                                              const GenotypeParams& params,
                                                              int32_t samples_per_year)
{
    if (mesh.CellCount <= 0 || mesh.RingCount <= 0)
    {
        return std::unexpected(ClimateError::InvalidMesh);
    }

    if (samples_per_year < 8 || !std::isfinite(params.S0) || params.S0 < 0.0)
    {
        return std::unexpected(ClimateError::InvalidArguments);
    }

    if (!std::isfinite(params.Eccentricity) || params.Eccentricity < 0.0 || params.Eccentricity >= 0.99)
    {
        return std::unexpected(ClimateError::InvalidArguments);
    }

    if (!std::isfinite(params.YearDays) || params.YearDays <= 0.0)
    {
        return std::unexpected(ClimateError::InvalidArguments);
    }

    const ClimateConstants pc = MakeClimateConstants(params);
    const double qMean = pc.MeanInsolationQ;
    const size_t ringCount = static_cast<size_t>(mesh.RingCount);
    const size_t sampleCount = static_cast<size_t>(samples_per_year);

    InsolationHarmonics out{};
    out.RingCount = mesh.RingCount;
    out.SamplesPerYear = samples_per_year;
    out.MeanInsolationQ = qMean;
    out.YearSeconds = pc.YearSeconds;
    out.OmegaOrbRadS = pc.OmegaOrbRadS;
    out.S0.assign(ringCount, 0.0f);
    out.S1Re.assign(ringCount, 0.0f);
    out.S1Im.assign(ringCount, 0.0f);
    out.S2Re.assign(ringCount, 0.0f);
    out.S2Im.assign(ringCount, 0.0f);

    if (IsLockedToStar(params.Spin, params.TidalLock))
    {
        const double lonRad = params.SubstellarLonDeg * k_DegToRad;
        const double latRad = params.SubstellarLatDeg * k_DegToRad;
        const double cosSubLat = std::cos(latRad);
        const double sx = cosSubLat * std::cos(lonRad);
        const double sy = cosSubLat * std::sin(lonRad);
        const double sz = std::sin(latRad);

        const size_t cellCount = static_cast<size_t>(mesh.CellCount);
        out.TidalQ.resize(cellCount);
        const double peakQ = 4.0 * qMean;

        for (size_t i = 0; i < cellCount; ++i)
        {
            const double cosTheta = static_cast<double>(mesh.DirX[i]) * sx
                + static_cast<double>(mesh.DirY[i]) * sy
                + static_cast<double>(mesh.DirZ[i]) * sz;
            out.TidalQ[i] = static_cast<float>(peakQ * std::max(0.0, cosTheta));
        }

        return out;
    }

    out.DailyQ.resize(ringCount * sampleCount);

    const double obliqRad = params.ObliquityDeg * k_DegToRad;
    const double sinObliq = std::sin(obliqRad);
    const double periRad = params.PerihelionDeg * k_DegToRad;
    const double ecc = params.Eccentricity;
    const double eccScale = std::sqrt((1.0 + ecc) / (1.0 - ecc));
    const double twoPi = 2.0 * std::numbers::pi;
    const double invN = 1.0 / static_cast<double>(samples_per_year);
    const double twoInvN = 2.0 * invN;

    std::vector<double> sinDecl(sampleCount);
    std::vector<double> cosDecl(sampleCount);
    std::vector<double> invDistSq(sampleCount);
    std::vector<double> cos1(sampleCount);
    std::vector<double> sin1(sampleCount);
    std::vector<double> cos2(sampleCount);
    std::vector<double> sin2(sampleCount);

    for (size_t n = 0; n < sampleCount; ++n)
    {
        // t = 0 is NH winter solstice (lambda_s = -pi/2) so s11 = -2 sin(eps) < 0 matches North (1981).
        const double phase = twoPi * static_cast<double>(n) * invN;
        double solarLon = phase - 0.5 * std::numbers::pi;
        double invR2 = 1.0;

        if (ecc > 0.0)
        {
            const double meanAnomaly = phase - periRad;
            const double eccAnomaly = SolveEccentricAnomaly(meanAnomaly, ecc);
            const double radiusRatio = 1.0 - ecc * std::cos(eccAnomaly);
            invR2 = 1.0 / (radiusRatio * radiusRatio);
            const double trueAnomaly = 2.0 * std::atan(eccScale * std::tan(0.5 * eccAnomaly));
            solarLon = trueAnomaly + periRad - 0.5 * std::numbers::pi;
        }

        const double sd = std::clamp(sinObliq * std::sin(solarLon), -1.0, 1.0);
        sinDecl[n] = sd;
        cosDecl[n] = std::sqrt(std::max(0.0, 1.0 - sd * sd));
        invDistSq[n] = invR2;

        cos1[n] = std::cos(phase);
        sin1[n] = std::sin(phase);
        cos2[n] = std::cos(2.0 * phase);
        sin2[n] = std::sin(2.0 * phase);
    }

    for (size_t r = 0; r < ringCount; ++r)
    {
        const double sinLat = std::clamp(static_cast<double>(mesh.RingSinLat[r]), -1.0, 1.0);
        const double cosLat = std::sqrt(std::max(0.0, 1.0 - sinLat * sinLat));
        const size_t rowBase = r * sampleCount;

        double sum0 = 0.0;
        double sum1Re = 0.0;
        double sum1Im = 0.0;
        double sum2Re = 0.0;
        double sum2Im = 0.0;

        for (size_t n = 0; n < sampleCount; ++n)
        {
            const double qDay = DailyMeanInsolation(sinLat,
                                                    cosLat,
                                                    sinDecl[n],
                                                    cosDecl[n],
                                                    invDistSq[n],
                                                    params.S0);
            out.DailyQ[rowBase + n] = static_cast<float>(qDay);
            sum0 += qDay;
            sum1Re += qDay * cos1[n];
            sum1Im -= qDay * sin1[n];
            sum2Re += qDay * cos2[n];
            sum2Im -= qDay * sin2[n];
        }

        out.S0[r] = static_cast<float>(sum0 * invN);

        if (sinObliq == 0.0 && ecc == 0.0)
        {
            out.S1Re[r] = 0.0f;
            out.S1Im[r] = 0.0f;
            out.S2Re[r] = 0.0f;
            out.S2Im[r] = 0.0f;
        }
        else
        {
            out.S1Re[r] = static_cast<float>(sum1Re * twoInvN);
            out.S1Im[r] = static_cast<float>(sum1Im * twoInvN);
            out.S2Re[r] = static_cast<float>(sum2Re * twoInvN);
            out.S2Im[r] = static_cast<float>(sum2Im * twoInvN);
        }
    }

    return out;
}

ClimateError ProjectSeasonalForcing(const SphereMeshFV& mesh,
                                    const InsolationHarmonics& harmonics,
                                    std::span<const float> cell_albedo_12months,
                                    std::span<float> out_f0,
                                    std::span<float> out_f1_re,
                                    std::span<float> out_f1_im,
                                    std::span<float> out_f2_re,
                                    std::span<float> out_f2_im)
{
    const int32_t cellCount = mesh.CellCount;
    const int32_t samplesPerYear = harmonics.SamplesPerYear;

    if (cellCount <= 0 || harmonics.RingCount != mesh.RingCount)
    {
        return ClimateError::InvalidMesh;
    }

    const size_t nCells = static_cast<size_t>(cellCount);

    if (cell_albedo_12months.size() != nCells * 12u
        || out_f0.size() != nCells
        || out_f1_re.size() != nCells
        || out_f1_im.size() != nCells
        || out_f2_re.size() != nCells
        || out_f2_im.size() != nCells)
    {
        return ClimateError::InvalidDimensions;
    }

    if (!harmonics.TidalQ.empty())
    {
        for (size_t i = 0; i < nCells; ++i)
        {
            double meanAlbedo = 0.0;

            for (size_t m = 0; m < 12u; ++m)
            {
                meanAlbedo += static_cast<double>(cell_albedo_12months[m * nCells + i]);
            }

            meanAlbedo /= 12.0;
            const double coalbedo = std::clamp(1.0 - meanAlbedo, 0.0, 1.0);
            out_f0[i] = static_cast<float>(static_cast<double>(harmonics.TidalQ[i]) * coalbedo);
            out_f1_re[i] = 0.0f;
            out_f1_im[i] = 0.0f;
            out_f2_re[i] = 0.0f;
            out_f2_im[i] = 0.0f;
        }

        return ClimateError::Success;
    }

    const size_t expectedDaily = static_cast<size_t>(harmonics.RingCount)
        * static_cast<size_t>(samplesPerYear);

    if (samplesPerYear <= 0 || harmonics.DailyQ.size() != expectedDaily)
    {
        return ClimateError::InvalidDimensions;
    }

    const size_t nSamples = static_cast<size_t>(samplesPerYear);
    const double twoPi = 2.0 * std::numbers::pi;
    const double invN = 1.0 / static_cast<double>(samplesPerYear);
    const double twoInvN = 2.0 * invN;

    std::vector<double> cos1(nSamples);
    std::vector<double> sin1(nSamples);
    std::vector<double> cos2(nSamples);
    std::vector<double> sin2(nSamples);
    std::vector<int32_t> m0Idx(nSamples);
    std::vector<int32_t> m1Idx(nSamples);
    std::vector<double> mFrac(nSamples);

    for (size_t n = 0; n < nSamples; ++n)
    {
        const double u = static_cast<double>(n) * invN;
        const double phase = twoPi * u;
        cos1[n] = std::cos(phase);
        sin1[n] = std::sin(phase);
        cos2[n] = std::cos(2.0 * phase);
        sin2[n] = std::sin(2.0 * phase);

        const double mf = u * 12.0;
        const int32_t m0 = static_cast<int32_t>(std::floor(mf)) % 12;
        m0Idx[n] = m0;
        m1Idx[n] = (m0 + 1) % 12;
        mFrac[n] = mf - std::floor(mf);
    }

    const std::vector<RingProjectionTable> ringTables =
        BuildRingProjectionTables(harmonics, cos1, sin1, cos2, sin2, m0Idx, m1Idx, mFrac);

    const int32_t chunkCount = (cellCount + k_CellsPerChunk - 1) / k_CellsPerChunk;
    const math::DoubleVector vZero = math::DoubleVector::Zero();
    const math::DoubleVector vOne = math::DoubleVector::Replicate(1.0);

    const auto projectChunk = [&](int32_t /*worker_idx*/, int32_t chunk_idx)
    {
        const size_t begin = static_cast<size_t>(chunk_idx) * static_cast<size_t>(k_CellsPerChunk);
        const size_t end = std::min(begin + static_cast<size_t>(k_CellsPerChunk), nCells);

        for (size_t i = begin; i < end; ++i)
        {
            std::array<math::DoubleVector, k_MonthVecCount> coalbedo{};
            bool outOfRange = false;

            for (int32_t blk = 0; blk < k_MonthVecCount; ++blk)
            {
                const size_t mBase = static_cast<size_t>(blk * k_DoubleLanes);
                const math::DoubleVector aVec(
                    static_cast<double>(cell_albedo_12months[(mBase + 0u) * nCells + i]),
                    static_cast<double>(cell_albedo_12months[(mBase + 1u) * nCells + i]),
                    static_cast<double>(cell_albedo_12months[(mBase + 2u) * nCells + i]),
                    static_cast<double>(cell_albedo_12months[(mBase + 3u) * nCells + i]));
                const math::VectorMaskD badMask = aVec.CompareLess(vZero) | aVec.CompareGreater(vOne);

                if (badMask.AnyTrue())
                {
                    outOfRange = true;
                    break;
                }

                coalbedo[static_cast<size_t>(blk)] = vOne - aVec;
            }

            if (outOfRange)
            {
                const size_t rowBase = static_cast<size_t>(mesh.RingIndex[i]) * nSamples;
                ProjectCellExactFallback(i,
                                         nCells,
                                         rowBase,
                                         harmonics,
                                         cell_albedo_12months,
                                         cos1,
                                         sin1,
                                         cos2,
                                         sin2,
                                         m0Idx,
                                         m1Idx,
                                         mFrac,
                                         invN,
                                         twoInvN,
                                         out_f0,
                                         out_f1_re,
                                         out_f1_im,
                                         out_f2_re,
                                         out_f2_im);
                continue;
            }

            const RingProjectionTable& tbl = ringTables[static_cast<size_t>(mesh.RingIndex[i])];
            out_f0[i] = static_cast<float>(SumDoubleLanes(DotMonthBlocks(tbl.W0, coalbedo)));
            out_f1_re[i] = static_cast<float>(SumDoubleLanes(DotMonthBlocks(tbl.W1Re, coalbedo)));
            out_f1_im[i] = static_cast<float>(SumDoubleLanes(DotMonthBlocks(tbl.W1Im, coalbedo)));
            out_f2_re[i] = static_cast<float>(SumDoubleLanes(DotMonthBlocks(tbl.W2Re, coalbedo)));
            out_f2_im[i] = static_cast<float>(SumDoubleLanes(DotMonthBlocks(tbl.W2Im, coalbedo)));
        }
    };

    ParallelFor(chunkCount, 0, projectChunk);

    return ClimateError::Success;
}

namespace
{
    double SolveEccentricAnomaly(double mean_anomaly, double ecc) noexcept
    {
        double eccAnomaly = mean_anomaly;

        for (int32_t iter = 0; iter < k_KeplerIterations; ++iter)
        {
            const double f = eccAnomaly - ecc * std::sin(eccAnomaly) - mean_anomaly;
            const double fp = 1.0 - ecc * std::cos(eccAnomaly);
            eccAnomaly -= f / fp;
        }

        return eccAnomaly;
    }

    double DailyMeanInsolation(double sin_lat,
                               double cos_lat,
                               double sin_decl,
                               double cos_decl,
                               double inv_dist_sq,
                               double s0) noexcept
    {
        const double denom = cos_lat * cos_decl;
        double cosH0 = 0.0;

        if (denom > 1e-12)
        {
            cosH0 = std::clamp(-(sin_lat * sin_decl) / denom, -1.0, 1.0);
        }
        else
        {
            cosH0 = (sin_lat * sin_decl >= 0.0) ? -1.0 : 1.0;
        }

        const double h0 = std::acos(cosH0);
        const double sinH0 = std::sin(h0);
        const double insol = (s0 / std::numbers::pi) * inv_dist_sq
            * (h0 * sin_lat * sin_decl + cos_lat * cos_decl * sinH0);
        return std::max(0.0, insol);
    }

    double SumDoubleLanes(math::DoubleVector value) noexcept
    {
        std::array<double, k_DoubleLanes> lanes{};
        value.Store(lanes.data());
        return lanes[0] + lanes[1] + lanes[2] + lanes[3];
    }

    math::DoubleVector DotMonthBlocks(const std::array<math::DoubleVector, k_MonthVecCount>& weights,
                                      const std::array<math::DoubleVector, k_MonthVecCount>& coalbedo) noexcept
    {
        math::DoubleVector acc = weights[0] * coalbedo[0];
        acc = weights[1].MultiplyAdd(coalbedo[1], acc);
        return weights[2].MultiplyAdd(coalbedo[2], acc);
    }

    std::vector<RingProjectionTable> BuildRingProjectionTables(const InsolationHarmonics& harmonics,
                                                               std::span<const double> cos1,
                                                               std::span<const double> sin1,
                                                               std::span<const double> cos2,
                                                               std::span<const double> sin2,
                                                               std::span<const int32_t> m0_idx,
                                                               std::span<const int32_t> m1_idx,
                                                               std::span<const double> m_frac)
    {
        const size_t ringCount = static_cast<size_t>(harmonics.RingCount);
        const size_t nSamples = static_cast<size_t>(harmonics.SamplesPerYear);
        const double invN = 1.0 / static_cast<double>(harmonics.SamplesPerYear);
        const double twoInvN = 2.0 * invN;

        std::vector<RingProjectionTable> tables(ringCount);

        for (size_t r = 0u; r < ringCount; ++r)
        {
            const size_t rowBase = r * nSamples;
            std::array<double, k_MonthCount> w0{};
            std::array<double, k_MonthCount> w1Re{};
            std::array<double, k_MonthCount> w1Im{};
            std::array<double, k_MonthCount> w2Re{};
            std::array<double, k_MonthCount> w2Im{};

            for (size_t n = 0u; n < nSamples; ++n)
            {
                const double q = static_cast<double>(harmonics.DailyQ[rowBase + n]);
                const size_t m0 = static_cast<size_t>(m0_idx[n]);
                const size_t m1 = static_cast<size_t>(m1_idx[n]);
                const double f1 = m_frac[n];
                const double f0 = 1.0 - f1;
                const double q0 = q * f0;
                const double q1 = q * f1;

                w0[m0] += q0 * invN;
                w1Re[m0] += q0 * cos1[n] * twoInvN;
                w1Im[m0] -= q0 * sin1[n] * twoInvN;
                w2Re[m0] += q0 * cos2[n] * twoInvN;
                w2Im[m0] -= q0 * sin2[n] * twoInvN;

                w0[m1] += q1 * invN;
                w1Re[m1] += q1 * cos1[n] * twoInvN;
                w1Im[m1] -= q1 * sin1[n] * twoInvN;
                w2Re[m1] += q1 * cos2[n] * twoInvN;
                w2Im[m1] -= q1 * sin2[n] * twoInvN;
            }

            RingProjectionTable& tbl = tables[r];

            for (int32_t blk = 0; blk < k_MonthVecCount; ++blk)
            {
                const size_t bs = static_cast<size_t>(blk);
                const size_t mBase = bs * static_cast<size_t>(k_DoubleLanes);
                tbl.W0[bs] = math::DoubleVector::Load(w0.data() + mBase);
                tbl.W1Re[bs] = math::DoubleVector::Load(w1Re.data() + mBase);
                tbl.W1Im[bs] = math::DoubleVector::Load(w1Im.data() + mBase);
                tbl.W2Re[bs] = math::DoubleVector::Load(w2Re.data() + mBase);
                tbl.W2Im[bs] = math::DoubleVector::Load(w2Im.data() + mBase);
            }
        }

        return tables;
    }

    void ProjectCellExactFallback(size_t cell,
                                  size_t n_cells,
                                  size_t row_base,
                                  const InsolationHarmonics& harmonics,
                                  std::span<const float> cell_albedo_12months,
                                  std::span<const double> cos1,
                                  std::span<const double> sin1,
                                  std::span<const double> cos2,
                                  std::span<const double> sin2,
                                  std::span<const int32_t> m0_idx,
                                  std::span<const int32_t> m1_idx,
                                  std::span<const double> m_frac,
                                  double inv_n,
                                  double two_inv_n,
                                  std::span<float> out_f0,
                                  std::span<float> out_f1_re,
                                  std::span<float> out_f1_im,
                                  std::span<float> out_f2_re,
                                  std::span<float> out_f2_im) noexcept
    {
        const size_t nSamples = static_cast<size_t>(harmonics.SamplesPerYear);
        double sum0 = 0.0;
        double sum1Re = 0.0;
        double sum1Im = 0.0;
        double sum2Re = 0.0;
        double sum2Im = 0.0;

        for (size_t n = 0u; n < nSamples; ++n)
        {
            const size_t m0 = static_cast<size_t>(m0_idx[n]);
            const size_t m1 = static_cast<size_t>(m1_idx[n]);
            const double w = m_frac[n];
            const double a0 = static_cast<double>(cell_albedo_12months[m0 * n_cells + cell]);
            const double a1 = static_cast<double>(cell_albedo_12months[m1 * n_cells + cell]);
            const double albedo = a0 + w * (a1 - a0);
            const double coalbedo = std::clamp(1.0 - albedo, 0.0, 1.0);
            const double absorbed = static_cast<double>(harmonics.DailyQ[row_base + n]) * coalbedo;

            sum0 += absorbed;
            sum1Re += absorbed * cos1[n];
            sum1Im -= absorbed * sin1[n];
            sum2Re += absorbed * cos2[n];
            sum2Im -= absorbed * sin2[n];
        }

        out_f0[cell] = static_cast<float>(sum0 * inv_n);
        out_f1_re[cell] = static_cast<float>(sum1Re * two_inv_n);
        out_f1_im[cell] = static_cast<float>(sum1Im * two_inv_n);
        out_f2_re[cell] = static_cast<float>(sum2Re * two_inv_n);
        out_f2_im[cell] = static_cast<float>(sum2Im * two_inv_n);
    }

}

}
