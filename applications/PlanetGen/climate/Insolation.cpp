#include "Insolation.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

namespace planet::climate
{
    namespace
    {
    constexpr double k_DegToRad = std::numbers::pi / 180.0;
    constexpr int32_t k_KeplerIterations = 8;

    double SolveEccentricAnomaly(double mean_anomaly, double ecc) noexcept;
    double DailyMeanInsolation(double sin_lat,
                               double cos_lat,
                               double sin_decl,
                               double cos_decl,
                               double inv_dist_sq,
                               double s0) noexcept;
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

    const double qMean = 0.25 * params.S0;
    const size_t ringCount = static_cast<size_t>(mesh.RingCount);
    const size_t sampleCount = static_cast<size_t>(samples_per_year);

    InsolationHarmonics out{};
    out.RingCount = mesh.RingCount;
    out.SamplesPerYear = samples_per_year;
    out.MeanInsolationQ = qMean;
    out.S0.assign(ringCount, 0.0f);
    out.S1Re.assign(ringCount, 0.0f);
    out.S1Im.assign(ringCount, 0.0f);
    out.S2Re.assign(ringCount, 0.0f);
    out.S2Im.assign(ringCount, 0.0f);

    if (params.TidalLock)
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

    for (size_t i = 0; i < nCells; ++i)
    {
        const size_t ring = static_cast<size_t>(mesh.RingIndex[i]);
        const size_t rowBase = ring * nSamples;

        double sum0 = 0.0;
        double sum1Re = 0.0;
        double sum1Im = 0.0;
        double sum2Re = 0.0;
        double sum2Im = 0.0;

        for (size_t n = 0; n < nSamples; ++n)
        {
            const size_t m0 = static_cast<size_t>(m0Idx[n]);
            const size_t m1 = static_cast<size_t>(m1Idx[n]);
            const double w = mFrac[n];
            const double a0 = static_cast<double>(cell_albedo_12months[m0 * nCells + i]);
            const double a1 = static_cast<double>(cell_albedo_12months[m1 * nCells + i]);
            const double albedo = a0 + w * (a1 - a0);
            const double coalbedo = std::clamp(1.0 - albedo, 0.0, 1.0);
            const double absorbed = static_cast<double>(harmonics.DailyQ[rowBase + n]) * coalbedo;

            sum0 += absorbed;
            sum1Re += absorbed * cos1[n];
            sum1Im -= absorbed * sin1[n];
            sum2Re += absorbed * cos2[n];
            sum2Im -= absorbed * sin2[n];
        }

        out_f0[i] = static_cast<float>(sum0 * invN);
        out_f1_re[i] = static_cast<float>(sum1Re * twoInvN);
        out_f1_im[i] = static_cast<float>(sum1Im * twoInvN);
        out_f2_re[i] = static_cast<float>(sum2Re * twoInvN);
        out_f2_im[i] = static_cast<float>(sum2Im * twoInvN);
    }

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
    }
}
