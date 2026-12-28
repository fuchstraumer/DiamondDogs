#include "Insolation.hpp"
#include "ClimateTypes.hpp"
#include "ClimateConstants.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <numbers>
#include <vector>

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
