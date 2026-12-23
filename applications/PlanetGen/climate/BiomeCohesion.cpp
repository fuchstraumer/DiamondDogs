#include "BiomeCohesion.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace planet::climate
{
    namespace
    {
    constexpr double k_TempScaleC = 15.0;
    constexpr double k_MinAi = 1e-3;
    constexpr double k_MinPetMYr = 0.05;
    constexpr double k_MinPrecipForLog = 1e-4;
    constexpr double k_UpwellCoastThresholdMDay = 0.25;
    constexpr double k_PlayaAiThreshold = 0.25;
    constexpr double k_SecondsPerDay = 86400.0;
    constexpr int32_t k_KMeansIters = 16;
    constexpr int32_t k_DoubleLanes = 4;

    struct LandFeatures
    {
        std::vector<size_t> Cells;
        std::vector<double> TempScaled;
        std::vector<double> LogAi;
    };

    struct Centroids
    {
        std::vector<double> TempScaled;
        std::vector<double> LogAi;
    };

    LandFeatures CollectLandFeatures(const ClimateMask& mask, const ClimateStateM3& state);
    Centroids SeedCentroidsFarthestFirst(const LandFeatures& features, int32_t cluster_count);
    std::vector<int32_t> RunKMeans(const LandFeatures& features, Centroids& io_centroids);
    Centroids ResolveTargets(const Centroids& centroids, const BiomeCohesionParams& params);
    void ComputeMicroFaciesFlags(const SphereMeshFV& mesh,
                                 const ClimateMask& mask,
                                 const ClimateStateM3& state,
                                 BiomeCohesionState& io_out);
    double ApplyWaterBudgetRescale(std::span<const size_t> land_cells,
                                   std::span<const float> pet_myr,
                                   double orig_land_p_sum,
                                   double eff_land_p_sum,
                                   BiomeCohesionState& io_out) noexcept;
    void ComputeMinDistSqSimd(const LandFeatures& features,
                              const Centroids& centroids,
                              int32_t active_count,
                              std::vector<double>& out_min_dist_sq);
    }

ClimateResult<BiomeCohesionState> ComputeBiomeCohesion(const SphereMeshFV& mesh,
                                                       const ClimateMask& mask,
                                                       const ClimateStateM3& state,
                                                       const BiomeCohesionParams& params)
{
    const size_t n = static_cast<size_t>(mesh.CellCount);

    if (mesh.CellCount <= 0
        || mask.ConnectedOcean.size() != n
        || mask.ElevKm.size() != n
        || state.Base.TempMeanC.size() != n
        || state.Moisture.PrecipAnnualMYr.size() != n
        || state.Moisture.AridityIndex.size() != n)
    {
        return std::unexpected(ClimateError::InvalidDimensions);
    }

    BiomeCohesionState out{};
    out.TempEffC = state.Base.TempMeanC;
    out.PrecipEffMYr = state.Moisture.PrecipAnnualMYr;
    out.AridityEff = state.Moisture.AridityIndex;
    out.ClusterId.assign(n, -1);
    out.ColdCoastFlag.assign(n, 0u);
    out.PlayaFlag.assign(n, 0u);
    out.RainAnomalyLog.assign(n, 0.0f);
    out.WaterBudgetRelErr = 0.0;

    ComputeMicroFaciesFlags(mesh, mask, state, out);

    const bool hasOverrides = !params.TargetTempC.empty() || !params.TargetLogAi.empty();
    const bool identityMode = (params.ClusterCount <= 0)
        || (params.CohesionGamma >= 1.0 && !hasOverrides);

    if (identityMode)
    {
        return out;
    }

    const LandFeatures features = CollectLandFeatures(mask, state);

    if (features.Cells.empty())
    {
        return out;
    }

    const int32_t k = std::clamp(params.ClusterCount, 1, static_cast<int32_t>(features.Cells.size()));
    const double gamma = std::clamp(params.CohesionGamma, 0.0, 1.0);
    const double sigma = std::max(params.SoftmaxSigma, 0.05);
    const double invTwoSigmaSq = 1.0 / (2.0 * sigma * sigma);
    const double maxLogAi = 6.0;
    const double minLogAi = std::log(k_MinAi);

    Centroids centroids = SeedCentroidsFarthestFirst(features, k);
    const std::vector<int32_t> assign = RunKMeans(features, centroids);
    const Centroids targets = ResolveTargets(centroids, params);

    double origLandPSum = 0.0;
    double effLandPSum = 0.0;
    std::vector<double> weights(static_cast<size_t>(k), 0.0);

    for (size_t li = 0; li < features.Cells.size(); ++li)
    {
        const size_t i = features.Cells[li];
        out.ClusterId[i] = assign[li];

        double maxLogit = -1e30;

        for (int32_t c = 0; c < k; ++c)
        {
            const size_t cs = static_cast<size_t>(c);
            const double dt = features.TempScaled[li] - centroids.TempScaled[cs];
            const double da = features.LogAi[li] - centroids.LogAi[cs];
            const double logit = -(dt * dt + da * da) * invTwoSigmaSq;
            weights[cs] = logit;
            maxLogit = std::max(maxLogit, logit);
        }

        double wSum = 0.0;

        for (int32_t c = 0; c < k; ++c)
        {
            const size_t cs = static_cast<size_t>(c);
            const double w = std::exp(weights[cs] - maxLogit);
            weights[cs] = w;
            wSum += w;
        }

        const double invWSum = 1.0 / std::max(wSum, 1e-12);
        double effT = 0.0;
        double effLogAi = 0.0;

        for (int32_t c = 0; c < k; ++c)
        {
            const size_t cs = static_cast<size_t>(c);
            const double w = weights[cs] * invWSum;
            const double dt = features.TempScaled[li] - centroids.TempScaled[cs];
            effT += w * (targets.TempScaled[cs] + gamma * dt);
            effLogAi += w * (targets.LogAi[cs] + gamma * (features.LogAi[li] - centroids.LogAi[cs]));
        }

        const double pet = std::max(static_cast<double>(state.Moisture.PetAnnualMYr[i]), k_MinPetMYr);
        const double aiEff = std::exp(std::clamp(effLogAi, minLogAi, maxLogAi));
        const double pEff = pet * aiEff;

        out.TempEffC[i] = static_cast<float>(effT * k_TempScaleC);
        out.AridityEff[i] = static_cast<float>(aiEff);
        out.PrecipEffMYr[i] = static_cast<float>(pEff);
        origLandPSum += static_cast<double>(state.Moisture.PrecipAnnualMYr[i]);
        effLandPSum += pEff;
    }

    if (params.PreserveWaterBudget && origLandPSum > 1e-9 && effLandPSum > 1e-9)
    {
        out.WaterBudgetRelErr = ApplyWaterBudgetRescale(features.Cells,
                                                        state.Moisture.PetAnnualMYr,
                                                        origLandPSum,
                                                        effLandPSum,
                                                        out);
    }

    return out;
}

    namespace
    {
    LandFeatures CollectLandFeatures(const ClimateMask& mask, const ClimateStateM3& state)
    {
        const size_t n = mask.ConnectedOcean.size();
        LandFeatures features{};
        features.Cells.reserve(n / 2u);

        for (size_t i = 0; i < n; ++i)
        {
            if (mask.ConnectedOcean[i] == 0u)
            {
                features.Cells.push_back(i);
            }
        }

        const size_t nl = features.Cells.size();
        features.TempScaled.resize(nl);
        features.LogAi.resize(nl);

        const double invTempScale = 1.0 / k_TempScaleC;

        for (size_t li = 0; li < nl; ++li)
        {
            const size_t i = features.Cells[li];
            features.TempScaled[li] = static_cast<double>(state.Base.TempMeanC[i]) * invTempScale;
            const double ai = std::max(static_cast<double>(state.Moisture.AridityIndex[i]), k_MinAi);
            features.LogAi[li] = std::log(ai);
        }

        return features;
    }

    void ComputeMinDistSqSimd(const LandFeatures& features,
                              const Centroids& centroids,
                              int32_t active_count,
                              std::vector<double>& out_min_dist_sq)
    {
        const size_t nl = features.Cells.size();
        out_min_dist_sq.assign(nl, 1e30);
        size_t li = 0;

        for (; li + k_DoubleLanes <= nl; li += k_DoubleLanes)
        {
            const math::DoubleVector ft = math::DoubleVector::Load(features.TempScaled.data() + li);
            const math::DoubleVector fa = math::DoubleVector::Load(features.LogAi.data() + li);
            math::DoubleVector minD = math::DoubleVector::Replicate(1e30);

            for (int32_t prev = 0; prev < active_count; ++prev)
            {
                const size_t ps = static_cast<size_t>(prev);
                const math::DoubleVector dt = ft - math::DoubleVector::Replicate(centroids.TempScaled[ps]);
                const math::DoubleVector da = fa - math::DoubleVector::Replicate(centroids.LogAi[ps]);
                minD = minD.Min(dt.MultiplyAdd(dt, da * da));
            }

            minD.Store(out_min_dist_sq.data() + li);
        }

        for (; li < nl; ++li)
        {
            double minD = 1e30;

            for (int32_t prev = 0; prev < active_count; ++prev)
            {
                const size_t ps = static_cast<size_t>(prev);
                const double dt = features.TempScaled[li] - centroids.TempScaled[ps];
                const double da = features.LogAi[li] - centroids.LogAi[ps];
                minD = std::min(minD, dt * dt + da * da);
            }

            out_min_dist_sq[li] = minD;
        }
    }

    Centroids SeedCentroidsFarthestFirst(const LandFeatures& features, int32_t cluster_count)
    {
        // Deterministic farthest-first centroid seeding (no RNG).
        const size_t nl = features.Cells.size();
        const size_t k = static_cast<size_t>(cluster_count);
        Centroids centroids{};
        centroids.TempScaled.assign(k, 0.0);
        centroids.LogAi.assign(k, 0.0);

        size_t seedIdx = 0u;
        double bestSeedScore = features.TempScaled[0] + features.LogAi[0];

        for (size_t li = 1; li < nl; ++li)
        {
            const double score = features.TempScaled[li] + features.LogAi[li];

            if (score < bestSeedScore)
            {
                bestSeedScore = score;
                seedIdx = li;
            }
        }

        centroids.TempScaled[0] = features.TempScaled[seedIdx];
        centroids.LogAi[0] = features.LogAi[seedIdx];

        std::vector<double> minDistSq;

        for (int32_t c = 1; c < cluster_count; ++c)
        {
            ComputeMinDistSqSimd(features, centroids, c, minDistSq);
            const auto maxIter = std::ranges::max_element(minDistSq);
            const size_t nextSeed = static_cast<size_t>(maxIter - minDistSq.begin());
            const size_t cs = static_cast<size_t>(c);
            centroids.TempScaled[cs] = features.TempScaled[nextSeed];
            centroids.LogAi[cs] = features.LogAi[nextSeed];
        }

        return centroids;
    }

    std::vector<int32_t> RunKMeans(const LandFeatures& features, Centroids& io_centroids)
    {
        const size_t nl = features.Cells.size();
        const size_t k = io_centroids.TempScaled.size();
        std::vector<int32_t> assign(nl, 0);
        std::vector<double> sumT(k, 0.0);
        std::vector<double> sumA(k, 0.0);
        std::vector<int32_t> cnt(k, 0);
        std::array<double, k_DoubleLanes> laneDist{};
        std::array<double, k_DoubleLanes> laneBest{};
        std::array<int32_t, k_DoubleLanes> laneIdx{};

        for (int32_t iter = 0; iter < k_KMeansIters; ++iter)
        {
            std::ranges::fill(sumT, 0.0);
            std::ranges::fill(sumA, 0.0);
            std::ranges::fill(cnt, 0);

            size_t li = 0;

            for (; li + k_DoubleLanes <= nl; li += k_DoubleLanes)
            {
                const math::DoubleVector ft = math::DoubleVector::Load(features.TempScaled.data() + li);
                const math::DoubleVector fa = math::DoubleVector::Load(features.LogAi.data() + li);
                laneBest.fill(1e30);
                laneIdx.fill(0);

                for (size_t c = 0; c < k; ++c)
                {
                    const math::DoubleVector cenT = math::DoubleVector::Replicate(io_centroids.TempScaled[c]);
                    const math::DoubleVector dt = ft - cenT;
                    const math::DoubleVector da = fa - math::DoubleVector::Replicate(io_centroids.LogAi[c]);
                    dt.MultiplyAdd(dt, da * da).Store(laneDist.data());

                    for (size_t lane = 0; lane < static_cast<size_t>(k_DoubleLanes); ++lane)
                    {
                        if (laneDist[lane] < laneBest[lane])
                        {
                            laneBest[lane] = laneDist[lane];
                            laneIdx[lane] = static_cast<int32_t>(c);
                        }
                    }
                }

                for (size_t lane = 0; lane < static_cast<size_t>(k_DoubleLanes); ++lane)
                {
                    const int32_t bestC = laneIdx[lane];
                    const size_t cs = static_cast<size_t>(bestC);
                    assign[li + lane] = bestC;
                    sumT[cs] += features.TempScaled[li + lane];
                    sumA[cs] += features.LogAi[li + lane];
                    ++cnt[cs];
                }
            }

            for (; li < nl; ++li)
            {
                int32_t bestC = 0;
                double bestDistSq = 1e30;

                for (size_t c = 0; c < k; ++c)
                {
                    const double dt = features.TempScaled[li] - io_centroids.TempScaled[c];
                    const double da = features.LogAi[li] - io_centroids.LogAi[c];
                    const double distSq = dt * dt + da * da;

                    if (distSq < bestDistSq)
                    {
                        bestDistSq = distSq;
                        bestC = static_cast<int32_t>(c);
                    }
                }

                const size_t cs = static_cast<size_t>(bestC);
                assign[li] = bestC;
                sumT[cs] += features.TempScaled[li];
                sumA[cs] += features.LogAi[li];
                ++cnt[cs];
            }

            for (size_t c = 0; c < k; ++c)
            {
                if (cnt[c] > 0)
                {
                    io_centroids.TempScaled[c] = sumT[c] / static_cast<double>(cnt[c]);
                    io_centroids.LogAi[c] = sumA[c] / static_cast<double>(cnt[c]);
                }
            }
        }

        return assign;
    }

    Centroids ResolveTargets(const Centroids& centroids, const BiomeCohesionParams& params)
    {
        Centroids targets = centroids;
        const size_t k = centroids.TempScaled.size();

        for (size_t c = 0; c < k; ++c)
        {
            if (c < params.TargetTempC.size())
            {
                targets.TempScaled[c] = static_cast<double>(params.TargetTempC[c]) / k_TempScaleC;
            }

            if (c < params.TargetLogAi.size())
            {
                targets.LogAi[c] = static_cast<double>(params.TargetLogAi[c]);
            }
        }

        return targets;
    }

    double ApplyWaterBudgetRescale(std::span<const size_t> land_cells,
                                   std::span<const float> pet_myr,
                                   double orig_land_p_sum,
                                   double eff_land_p_sum,
                                   BiomeCohesionState& io_out) noexcept
    {
        const double scale = orig_land_p_sum / eff_land_p_sum;
        double finalSum = 0.0;

        for (size_t i : land_cells)
        {
            const double scaledP = static_cast<double>(io_out.PrecipEffMYr[i]) * scale;
            const double pet = std::max(static_cast<double>(pet_myr[i]), k_MinPetMYr);
            io_out.PrecipEffMYr[i] = static_cast<float>(scaledP);
            io_out.AridityEff[i] = static_cast<float>(scaledP / pet);
            finalSum += scaledP;
        }

        return std::abs(finalSum - orig_land_p_sum) / orig_land_p_sum;
    }

    void ComputeMicroFaciesFlags(const SphereMeshFV& mesh,
                                 const ClimateMask& mask,
                                 const ClimateStateM3& state,
                                 BiomeCohesionState& io_out)
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        const bool hasUpwell = (state.Base.Ocean.UpwellingMS.size() == n);

        // Compute uncompressed local rain anomaly against 1-ring + self neighborhood mean.
        for (size_t i = 0; i < n; ++i)
        {
            const double pSelf = static_cast<double>(state.Moisture.PrecipAnnualMYr[i]);
            double pSmooth = pSelf;
            int32_t smoothCnt = 1;

            for (size_t e = 0; e < 8u; ++e)
            {
                const size_t nb = static_cast<size_t>(mesh.LapNbr[e][i]);

                if (nb == i)
                {
                    continue;
                }

                if (e < 4u)
                {
                    pSmooth += static_cast<double>(state.Moisture.PrecipAnnualMYr[nb]);
                    ++smoothCnt;
                }

                if (hasUpwell && mask.ConnectedOcean[i] == 0u && mask.ConnectedOcean[nb] != 0u)
                {
                    const double wEMDay = static_cast<double>(state.Base.Ocean.UpwellingMS[nb])
                        * k_SecondsPerDay;

                    if (wEMDay > k_UpwellCoastThresholdMDay)
                    {
                        io_out.ColdCoastFlag[i] = 1u;
                    }
                }
            }

            pSmooth /= static_cast<double>(smoothCnt);
            const double logSelf = std::log(std::max(pSelf, k_MinPrecipForLog));
            const double logSmooth = std::log(std::max(pSmooth, k_MinPrecipForLog));
            io_out.RainAnomalyLog[i] = static_cast<float>(logSelf - logSmooth);

            const bool isEnclosedBasin = (mask.ConnectedOcean[i] == 0u && mask.ElevKm[i] < 0.05f);

            if (isEnclosedBasin && static_cast<double>(state.Moisture.AridityIndex[i]) < k_PlayaAiThreshold)
            {
                io_out.PlayaFlag[i] = 1u;
            }
        }
    }
    }
}
