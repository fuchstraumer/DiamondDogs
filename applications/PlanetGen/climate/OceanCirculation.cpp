#include "OceanCirculation.hpp"
#include "ClimateConstants.hpp"
#include "ClimateTypes.hpp"
#include "math/MathWide.hpp"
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
    constexpr double k_DragCoeff = 1.0e-3;
    constexpr double k_RhoOcean = 1026.0;
    constexpr double k_CpOcean = 3994.0;
    constexpr double k_EkmanEps = 2.0e-5;
    constexpr double k_KappaGm = 2000.0;
    constexpr double k_SigmaMax = 0.002;
    constexpr double k_DOcean = 8000.0;
    constexpr double k_DeepDtMin = 1.0;
    constexpr double k_MaxSvTransportKgMS = 1.0e4;
    constexpr double k_MaxMassFluxKgMS = 2.0e4;
    constexpr double k_MaxHeatFluxWM2 = 180.0;
    constexpr double k_DeepRelaxSeconds = 14.0 * 86400.0;
    constexpr double k_SecondsPerDay = 86400.0;
    constexpr double k_CullumKappa = 1.0e-4;
    constexpr double k_CullumAlpha = 2.0e-4;
    constexpr double k_CullumRefSinLat = 0.573576436; // sin(35 deg)
    constexpr double k_CullumCoeff = 0.50;
    constexpr double k_CullumEarthBasinScale = 0.35;
    constexpr double k_DeepLayerFactor = 3.0;
    constexpr double k_ThermoclineFactor = 1.5;
    constexpr double k_AbyssAnchorMinC = -1.8;
    constexpr double k_AbyssAnchorMaxC = 12.0;
    constexpr int32_t k_EdgeCount = 4;
    constexpr int32_t k_FloatLanes = 8;

    math::VectorMask8 OceanLanes(std::span<const uint8_t> ocean_mask, size_t first) noexcept;
    void ComputeWindStressCurl(const SphereMeshFV& mesh,
                               std::span<const uint8_t> connected_ocean,
                               std::span<const float> tau_east,
                               std::span<const float> tau_north,
                               std::vector<float>& out_curl);
    void ComputeEkmanAndSverdrupFlux(const SphereMeshFV& mesh,
                                     std::span<const uint8_t> connected_ocean,
                                     double rotation_rate,
                                     std::span<const float> curl_tau,
                                     OceanState& state);
    void ComputeTwoLayerFaceFluxesAndHeat(const SphereMeshFV& mesh,
                                          std::span<const uint8_t> connected_ocean,
                                          std::span<const float> surface_temp_c,
                                          std::span<const float> prev_deep_temp_c,
                                          double sea_ice_freeze_c,
                                          double h_s,
                                          double h_d,
                                          OceanState& state);
    void AddCullumMocHeatFlux(const SphereMeshFV& mesh,
                              std::span<const uint8_t> connected_ocean,
                              const ClimateConstants& pc,
                              std::span<const float> surface_temp_c,
                              OceanState& state);
    void RemoveOceanMeanAndClamp(std::span<const uint8_t> connected_ocean,
                                 std::span<float> flux_w_m2,
                                 double& out_mean_w_m2) noexcept;
}

void ComputeWindStress(const SphereMeshFV& mesh,
                       std::span<const uint8_t> connected_ocean,
                       std::span<const float> wind_east,
                       std::span<const float> wind_north,
                       double rho_air_kg_m3,
                       std::vector<float>& out_tau_east,
                       std::vector<float>& out_tau_north)
{
    const size_t n = static_cast<size_t>(mesh.CellCount);
    out_tau_east.assign(n, 0.0f);
    out_tau_north.assign(n, 0.0f);

    const float dragFactor = static_cast<float>(rho_air_kg_m3 * k_DragCoeff);
    const math::FloatVector8 factor = math::FloatVector8::Replicate(dragFactor);
    const math::FloatVector8 zero = math::FloatVector8::Zero();
    size_t i = 0;

    for (; i + k_FloatLanes <= n; i += k_FloatLanes)
    {
        const math::FloatVector8 ue = math::FloatVector8::Load(wind_east.data() + i);
        const math::FloatVector8 un = math::FloatVector8::Load(wind_north.data() + i);
        const math::FloatVector8 speed = ue.MultiplyAdd(ue, un * un).Sqrt();
        const math::FloatVector8 scale = factor * speed;
        const math::VectorMask8 ocean = OceanLanes(connected_ocean, i);

        math::Select(ocean, zero, scale * ue).Store(out_tau_east.data() + i);
        math::Select(ocean, zero, scale * un).Store(out_tau_north.data() + i);
    }

    for (; i < n; ++i)
    {
        if (connected_ocean[i] == 0u)
        {
            continue;
        }

        const double ue = static_cast<double>(wind_east[i]);
        const double un = static_cast<double>(wind_north[i]);
        const double scale = rho_air_kg_m3 * k_DragCoeff * std::hypot(ue, un);
        out_tau_east[i] = static_cast<float>(scale * ue);
        out_tau_north[i] = static_cast<float>(scale * un);
    }
}

double ComputeCullum2014MocPW(const ClimateConstants& constants,
                              double delta_t_k,
                              double basin_width_m) noexcept
{
    const double omega = std::max(std::abs(constants.RotationRateRadS), 1.0e-9);
    const double fRef = 2.0 * omega * k_CullumRefSinLat;
    const double dt = std::clamp(delta_t_k, 1.0, 80.0);
    const double len = std::max(basin_width_m, 1.0e5);
    const double g = std::max(constants.GravityMS2, 0.1);
    const double l2 = len * len;
    const double dt2 = dt * dt;
    const double numer = (k_CullumKappa * k_CullumKappa) * g * k_CullumAlpha * (l2 * l2) * (dt2 * dt2);
    const double watts = k_CullumCoeff * k_RhoOcean * k_CpOcean * std::cbrt(numer / fRef);
    return watts * 1.0e-15;
}

ClimateResult<OceanState> SolveOceanCirculation(const SphereMeshFV& mesh,
                                                const ClimateMask& mask,
                                                std::span<const float> wind_east,
                                                std::span<const float> wind_north,
                                                std::span<const float> surface_temp_c,
                                                const GenotypeParams& params)
{
    const std::vector<float> emptyDeep;
    return SolveOceanCirculation(mesh,
                                 mask,
                                 wind_east,
                                 wind_north,
                                 surface_temp_c,
                                 params,
                                 emptyDeep);
}

ClimateResult<OceanState> SolveOceanCirculation(const SphereMeshFV& mesh,
                                                const ClimateMask& mask,
                                                std::span<const float> wind_east,
                                                std::span<const float> wind_north,
                                                std::span<const float> surface_temp_c,
                                                const GenotypeParams& params,
                                                std::span<const float> prev_deep_temp_c)
{
    const size_t n = static_cast<size_t>(mesh.CellCount);

    if (mesh.CellCount <= 0
        || mask.ConnectedOcean.size() != n
        || wind_east.size() != n
        || wind_north.size() != n
        || surface_temp_c.size() != n)
    {
        return std::unexpected(ClimateError::InvalidDimensions);
    }

    const ClimateConstants pc = MakeClimateConstants(params);
    const double hS = std::max(params.OceanMixedLayerM, 10.0);
    const double hD = k_DeepLayerFactor * hS;

    OceanState state{};
    state.MixedLayerDepthM = hS;
    state.DeepLayerDepthM = hD;

    ComputeWindStress(mesh,
                      mask.ConnectedOcean,
                      wind_east,
                      wind_north,
                      pc.RhoAirKgM3,
                      state.WindStressEast,
                      state.WindStressNorth);

    std::vector<float> curlTau;
    ComputeWindStressCurl(mesh,
                          mask.ConnectedOcean,
                          state.WindStressEast,
                          state.WindStressNorth,
                          curlTau);

    ComputeEkmanAndSverdrupFlux(mesh,
                                mask.ConnectedOcean,
                                params.RotationRateRadS,
                                curlTau,
                                state);

    ComputeTwoLayerFaceFluxesAndHeat(mesh,
                                     mask.ConnectedOcean,
                                     surface_temp_c,
                                     prev_deep_temp_c,
                                     params.SeaIceFreezeC,
                                     hS,
                                     hD,
                                     state);

    AddCullumMocHeatFlux(mesh, mask.ConnectedOcean, pc, surface_temp_c, state);

    RemoveOceanMeanAndClamp(mask.ConnectedOcean, state.OceanHeatFluxWM2, state.HeatFluxMeanWM2);

    ComputeMeridionalOhtProfile(mesh,
                                mask.ConnectedOcean,
                                state.OceanHeatFluxWM2,
                                state.MeridionalOhtPW,
                                state.PeakMeridionalOhtPW);

    return state;
}

void ComputeMeridionalOhtProfile(const SphereMeshFV& mesh,
                                 std::span<const uint8_t> connected_ocean,
                                 std::span<const float> ocean_heat_flux_w_m2,
                                 std::vector<float>& out_oht_pw,
                                 double& out_peak_abs_pw)
{
    const int32_t ringCount = mesh.RingCount;
    const size_t n = static_cast<size_t>(mesh.CellCount);
    out_oht_pw.assign(static_cast<size_t>(ringCount), 0.0f);
    out_peak_abs_pw = 0.0;

    if (ringCount <= 0 || ocean_heat_flux_w_m2.size() != n)
    {
        return;
    }

    std::vector<double> ringFluxW(static_cast<size_t>(ringCount), 0.0);

    for (size_t i = 0; i < n; ++i)
    {
        if (connected_ocean[i] != 0u)
        {
            const size_t r = static_cast<size_t>(mesh.RingIndex[i]);
            ringFluxW[r] += static_cast<double>(ocean_heat_flux_w_m2[i]) * mesh.CellAreaM2;
        }
    }

    // RingIndex 0 is near the North Pole; integrating downward gives northward OHT(lat) = int_{lat}^{NP} F_o dA.
    double cumWatts = 0.0;

    for (int32_t r = 0; r < ringCount; ++r)
    {
        const size_t sr = static_cast<size_t>(r);
        cumWatts += ringFluxW[sr];
        const double pw = cumWatts * 1.0e-15;
        out_oht_pw[sr] = static_cast<float>(pw);
        out_peak_abs_pw = std::max(out_peak_abs_pw, std::abs(pw));
    }
}

namespace
{
    math::VectorMask8 OceanLanes(std::span<const uint8_t> ocean_mask, size_t first) noexcept
    {
        return math::VectorMask8::LoadBytes(ocean_mask.data() + first);
    }

    void ComputeWindStressCurl(const SphereMeshFV& mesh,
                               std::span<const uint8_t> connected_ocean,
                               std::span<const float> tau_east,
                               std::span<const float> tau_north,
                               std::vector<float>& out_curl)
    {
        // Anti-symmetric 3D face evaluation of curl_z(tau) = div_H(tau x n) where tau x n = (tau_north, -tau_east).
        const size_t n = static_cast<size_t>(mesh.CellCount);
        out_curl.assign(n, 0.0f);
        const double invArea = 1.0 / std::max(mesh.CellAreaM2, 1.0);

        for (size_t i = 0; i < n; ++i)
        {
            if (connected_ocean[i] == 0u)
            {
                continue;
            }

            const double cx0 = static_cast<double>(tau_north[i]) * mesh.EastX[i]
                - static_cast<double>(tau_east[i]) * mesh.NorthX[i];
            const double cy0 = static_cast<double>(tau_north[i]) * mesh.EastY[i]
                - static_cast<double>(tau_east[i]) * mesh.NorthY[i];
            const double cz0 = static_cast<double>(tau_north[i]) * mesh.EastZ[i]
                - static_cast<double>(tau_east[i]) * mesh.NorthZ[i];
            double fluxSum = 0.0;

            for (size_t e = 0; e < k_EdgeCount; ++e)
            {
                const size_t nb = static_cast<size_t>(mesh.EdgeNbr[e][i]);

                if (connected_ocean[nb] == 0u)
                {
                    continue;
                }

                const double cx1 = static_cast<double>(tau_north[nb]) * mesh.EastX[nb]
                    - static_cast<double>(tau_east[nb]) * mesh.NorthX[nb];
                const double cy1 = static_cast<double>(tau_north[nb]) * mesh.EastY[nb]
                    - static_cast<double>(tau_east[nb]) * mesh.NorthY[nb];
                const double cz1 = static_cast<double>(tau_north[nb]) * mesh.EastZ[nb]
                    - static_cast<double>(tau_east[nb]) * mesh.NorthZ[nb];

                const double nx = static_cast<double>(mesh.EdgeNormX[e][i]);
                const double ny = static_cast<double>(mesh.EdgeNormY[e][i]);
                const double nz = static_cast<double>(mesh.EdgeNormZ[e][i]);
                const double midDot = 0.5 * (cx0 + cx1) * nx
                    + 0.5 * (cy0 + cy1) * ny
                    + 0.5 * (cz0 + cz1) * nz;
                fluxSum += midDot * static_cast<double>(mesh.EdgeLenM[e][i]);
            }

            out_curl[i] = static_cast<float>(fluxSum * invArea);
        }
    }

    void ComputeEkmanAndSverdrupFlux(const SphereMeshFV& mesh,
                                     std::span<const uint8_t> connected_ocean,
                                     double rotation_rate,
                                     std::span<const float> curl_tau,
                                     OceanState& state)
    {
        // Bhatnagar2026 Eq. 4: M_x = (eps * tau_x + f * tau_y) / (eps^2 + f^2),
        //                      M_y = (eps * tau_y - f * tau_x) / (eps^2 + f^2)  [kg m^-1 s^-1].
        // Blend equatorial Sverdrup M_Sv = curl_z(tau) / beta with weight w = exp(-f^2 / eps^2).
        const size_t n = static_cast<size_t>(mesh.CellCount);
        state.EkmanEast.assign(n, 0.0f);
        state.EkmanNorth.assign(n, 0.0f);
        state.MassFluxEast.assign(n, 0.0f);
        state.MassFluxNorth.assign(n, 0.0f);

        const double twoOmega = 2.0 * rotation_rate;
        const double invRadius = 1.0 / std::max(mesh.RadiusM, 1.0);
        const double epsSq = k_EkmanEps * k_EkmanEps;
        const double invEpsSq = 1.0 / epsSq;
        const double betaFloor = 0.25 * k_EkmanEps * invRadius;
        const double betaFloorSq = betaFloor * betaFloor;
        const double invRho = 1.0 / k_RhoOcean;

        for (size_t i = 0; i < n; ++i)
        {
            if (connected_ocean[i] == 0u)
            {
                continue;
            }

            const double sinLat = static_cast<double>(mesh.SinLat[i]);
            const double cosLat = static_cast<double>(mesh.CosLat[i]);
            const double f = twoOmega * sinLat;
            const double denom = epsSq + f * f;
            const double tx = static_cast<double>(state.WindStressEast[i]);
            const double ty = static_cast<double>(state.WindStressNorth[i]);

            const double mEkX = (k_EkmanEps * tx + f * ty) / denom;
            const double mEkY = (k_EkmanEps * ty - f * tx) / denom;

            const double beta = (twoOmega * invRadius) * cosLat;
            const double curl = static_cast<double>(curl_tau[i]);
            const double mSvRaw = (curl * beta) / (beta * beta + betaFloorSq);
            const double mSv = std::clamp(mSvRaw, -k_MaxSvTransportKgMS, k_MaxSvTransportKgMS);
            const double wSv = std::exp(-(f * f) * invEpsSq);

            const double mX = mEkX;
            const double mY = (1.0 - wSv) * mEkY + wSv * mSv;

            state.EkmanEast[i] = static_cast<float>(mEkX * invRho);
            state.EkmanNorth[i] = static_cast<float>(mEkY * invRho);
            state.MassFluxEast[i] = static_cast<float>(mX);
            state.MassFluxNorth[i] = static_cast<float>(mY);
        }
    }

    void ComputeTwoLayerFaceFluxesAndHeat(const SphereMeshFV& mesh,
                                          std::span<const uint8_t> connected_ocean,
                                          std::span<const float> surface_temp_c,
                                          std::span<const float> prev_deep_temp_c,
                                          double sea_ice_freeze_c,
                                          double h_s,
                                          double h_d,
                                          OceanState& state)
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        state.UpwellingMS.assign(n, 0.0f);
        state.DeepTempC.assign(n, static_cast<float>(sea_ice_freeze_c));
        state.OceanHeatFluxWM2.assign(n, 0.0f);

        double minOceanT = 1.0e9;
        bool hasOcean = false;

        for (size_t i = 0; i < n; ++i)
        {
            if (connected_ocean[i] != 0u)
            {
                minOceanT = std::min(minOceanT, static_cast<double>(surface_temp_c[i]));
                hasOcean = true;
            }
        }

        if (!hasOcean)
        {
            return;
        }

        const double abyssT = std::clamp(minOceanT, k_AbyssAnchorMinC, k_AbyssAnchorMaxC);
        const bool hasPrevDeep = (prev_deep_temp_c.size() == n);

        for (size_t i = 0; i < n; ++i)
        {
            if (connected_ocean[i] == 0u)
            {
                continue;
            }

            const double tS = std::max(static_cast<double>(surface_temp_c[i]), sea_ice_freeze_c);
            const double tTarget = std::clamp(0.45 * tS + 0.55 * abyssT, sea_ice_freeze_c, tS);
            const double tInit = hasPrevDeep
                ? std::clamp(static_cast<double>(prev_deep_temp_c[i]), sea_ice_freeze_c, tS)
                : tTarget;
            state.DeepTempC[i] = static_cast<float>(0.5 * (tInit + tTarget));
        }

        const double invArea = 1.0 / std::max(mesh.CellAreaM2, 1.0);
        const double invRhoArea = invArea / k_RhoOcean;
        const double hTherm = k_ThermoclineFactor * (h_s + h_d);
        const double diffCoeffS = k_RhoOcean * k_CpOcean * h_s * k_DOcean;
        const double diffCoeffD = k_RhoOcean * k_CpOcean * h_d * k_DOcean;
        const double cDeep = k_RhoOcean * k_CpOcean * h_d;
        const double gmScale = k_RhoOcean * k_KappaGm;

        // Add cell-centered isotropic Gent-McWilliams eddy flux vector to MassFlux (no per-edge clamp).
        for (size_t i = 0; i < n; ++i)
        {
            if (connected_ocean[i] == 0u)
            {
                continue;
            }

            const double tS0 = std::max(static_cast<double>(surface_temp_c[i]), sea_ice_freeze_c);
            const double tD0 = static_cast<double>(state.DeepTempC[i]);
            double gx3 = 0.0;
            double gy3 = 0.0;
            double gz3 = 0.0;

            for (size_t e = 0; e < k_EdgeCount; ++e)
            {
                const size_t nb = static_cast<size_t>(mesh.EdgeNbr[e][i]);

                if (connected_ocean[nb] == 0u)
                {
                    continue;
                }

                const double tS1 = std::max(static_cast<double>(surface_temp_c[nb]), sea_ice_freeze_c);
                const double w = 0.5 * (tS1 - tS0) * static_cast<double>(mesh.EdgeLenM[e][i]);
                gx3 += w * static_cast<double>(mesh.EdgeNormX[e][i]);
                gy3 += w * static_cast<double>(mesh.EdgeNormY[e][i]);
                gz3 += w * static_cast<double>(mesh.EdgeNormZ[e][i]);
            }

            gx3 *= invArea;
            gy3 *= invArea;
            gz3 *= invArea;

            const double dTdx = gx3 * mesh.EastX[i] + gy3 * mesh.EastY[i] + gz3 * mesh.EastZ[i];
            const double dTdy = gx3 * mesh.NorthX[i] + gy3 * mesh.NorthY[i] + gz3 * mesh.NorthZ[i];
            const double dTvert = std::max(tS0 - tD0, k_DeepDtMin);
            const double sigScale = -hTherm / dTvert;
            const double sigX = dTdx * sigScale;
            const double sigY = dTdy * sigScale;
            const double sigMag = std::hypot(sigX, sigY);
            const double isoCap = k_SigmaMax / std::sqrt(sigMag * sigMag + k_SigmaMax * k_SigmaMax);
            const double mGmX = gmScale * sigX * isoCap;
            const double mGmY = gmScale * sigY * isoCap;

            state.MassFluxEast[i] = static_cast<float>(static_cast<double>(state.MassFluxEast[i]) + mGmX);
            state.MassFluxNorth[i] = static_cast<float>(static_cast<double>(state.MassFluxNorth[i]) + mGmY);
        }

        std::vector<double> nextDeep(n, 0.0);
        double maxUpwellMS = 0.0;

        for (size_t i = 0; i < n; ++i)
        {
            if (connected_ocean[i] == 0u)
            {
                continue;
            }

            const double tS0 = std::max(static_cast<double>(surface_temp_c[i]), sea_ice_freeze_c);
            const double tD0 = static_cast<double>(state.DeepTempC[i]);
            const double m3x0 = static_cast<double>(state.MassFluxEast[i]) * mesh.EastX[i]
                + static_cast<double>(state.MassFluxNorth[i]) * mesh.NorthX[i];
            const double m3y0 = static_cast<double>(state.MassFluxEast[i]) * mesh.EastY[i]
                + static_cast<double>(state.MassFluxNorth[i]) * mesh.NorthY[i];
            const double m3z0 = static_cast<double>(state.MassFluxEast[i]) * mesh.EastZ[i]
                + static_cast<double>(state.MassFluxNorth[i]) * mesh.NorthZ[i];

            double massDivSum = 0.0;
            double divQNetSum = 0.0;
            double divQdSum = 0.0;
            double coeffSum = 0.0;

            for (size_t e = 0; e < k_EdgeCount; ++e)
            {
                const size_t nb = static_cast<size_t>(mesh.EdgeNbr[e][i]);

                if (connected_ocean[nb] == 0u)
                {
                    continue;
                }

                const double nx = static_cast<double>(mesh.EdgeNormX[e][i]);
                const double ny = static_cast<double>(mesh.EdgeNormY[e][i]);
                const double nz = static_cast<double>(mesh.EdgeNormZ[e][i]);

                const double m3x1 = static_cast<double>(state.MassFluxEast[nb]) * mesh.EastX[nb]
                    + static_cast<double>(state.MassFluxNorth[nb]) * mesh.NorthX[nb];
                const double m3y1 = static_cast<double>(state.MassFluxEast[nb]) * mesh.EastY[nb]
                    + static_cast<double>(state.MassFluxNorth[nb]) * mesh.NorthY[nb];
                const double m3z1 = static_cast<double>(state.MassFluxEast[nb]) * mesh.EastZ[nb]
                    + static_cast<double>(state.MassFluxNorth[nb]) * mesh.NorthZ[nb];

                const double mRawFace = 0.5 * (m3x0 + m3x1) * nx
                    + 0.5 * (m3y0 + m3y1) * ny
                    + 0.5 * (m3z0 + m3z1) * nz;

                const double edgeGeomArea = static_cast<double>(mesh.EdgeGeom[e][i]) * mesh.CellAreaM2;
                const double tS1 = std::max(static_cast<double>(surface_temp_c[nb]), sea_ice_freeze_c);
                const double tD1 = static_cast<double>(state.DeepTempC[nb]);
                const double mFace = std::clamp(mRawFace, -k_MaxMassFluxKgMS, k_MaxMassFluxKgMS);
                const double edgeLen = static_cast<double>(mesh.EdgeLenM[e][i]);

                massDivSum += mFace * edgeLen;

                // Upwind two-layer heat flux: surface carries +M * T_s (upwind i when M>=0),
                // deep return carries -M * T_d (upwind nb when M>=0).
                const double tUpS = (mFace >= 0.0) ? tS0 : tS1;
                const double tUpD = (mFace >= 0.0) ? tD1 : tD0;
                const double qAdvNet = mFace * k_CpOcean * (tUpS - tUpD) * edgeLen;
                const double qAdvD = -mFace * k_CpOcean * tUpD * edgeLen;
                const double qDiffS = -diffCoeffS * edgeGeomArea * (tS1 - tS0);
                const double qDiffD = -diffCoeffD * edgeGeomArea * (tD1 - tD0);

                divQNetSum += qAdvNet + qDiffS + qDiffD;
                divQdSum += qAdvD + qDiffD;
                coeffSum += std::max(-mFace, 0.0) * k_CpOcean * edgeLen + diffCoeffD * edgeGeomArea;
            }

            const double wMS = massDivSum * invRhoArea;
            state.UpwellingMS[i] = static_cast<float>(wMS);
            maxUpwellMS = std::max(maxUpwellMS, wMS);

            // Net surface-plus-deep lateral heat convergence F_o = -(divQ_s + divQ_d) (exact zero global mean).
            state.OceanHeatFluxWM2[i] = static_cast<float>(-(divQNetSum * invArea));

            const double tHat = (wMS >= 0.0) ? tD0 : tS0;
            const double qVert = k_RhoOcean * k_CpOcean * wMS * tHat;
            const double diagDamp = coeffSum * invArea + std::max(k_RhoOcean * k_CpOcean * wMS, 0.0);
            const double deltaDeep = ((-(divQdSum * invArea) - qVert) * k_DeepRelaxSeconds)
                / (cDeep + diagDamp * k_DeepRelaxSeconds);
            const double tDeepUpdated = std::clamp(tD0 + deltaDeep, sea_ice_freeze_c, tS0);
            nextDeep[i] = tDeepUpdated;
        }

        for (size_t i = 0; i < n; ++i)
        {
            if (connected_ocean[i] != 0u)
            {
                state.DeepTempC[i] = static_cast<float>(nextDeep[i]);
            }
        }

        state.UpwellingMaxMDay = maxUpwellMS * k_SecondsPerDay;
    }

    void AddCullumMocHeatFlux(const SphereMeshFV& mesh,
                              std::span<const uint8_t> connected_ocean,
                              const ClimateConstants& pc,
                              std::span<const float> surface_temp_c,
                              OceanState& state)
    {
        const size_t n = static_cast<size_t>(mesh.CellCount);
        size_t oceanCount = 0u;
        double eqTempSum = 0.0;
        size_t eqCount = 0u;
        double poleTempSum = 0.0;
        size_t poleCount = 0u;

        for (size_t i = 0; i < n; ++i)
        {
            if (connected_ocean[i] == 0u)
            {
                continue;
            }

            ++oceanCount;
            const double absSin = std::abs(static_cast<double>(mesh.SinLat[i]));
            const double tS = static_cast<double>(surface_temp_c[i]);

            if (absSin < 0.25)
            {
                eqTempSum += tS;
                ++eqCount;
            }
            else if (absSin > 0.70)
            {
                poleTempSum += tS;
                ++poleCount;
            }
        }

        const double oceanFrac = static_cast<double>(oceanCount) / static_cast<double>(std::max<size_t>(n, 1u));
        const double barrierFactor = std::clamp((1.0 - oceanFrac) / 0.15, 0.0, 1.0);

        if (barrierFactor <= 1.0e-4 || oceanCount == 0u)
        {
            state.MocOhtPW = 0.0;
            return;
        }

        const double tEq = (eqCount > 0u) ? (eqTempSum / static_cast<double>(eqCount)) : 25.0;
        const double tPole = (poleCount > 0u) ? (poleTempSum / static_cast<double>(poleCount)) : 0.0;
        const double deltaT = std::max(tEq - tPole, 0.0);

        if (deltaT <= 0.5)
        {
            state.MocOhtPW = 0.0;
            return;
        }

        const double basinWidthM = 1.0e7 * std::max(mesh.RadiusM / 6371000.0, 0.1);
        const double qMocFullPW = ComputeCullum2014MocPW(pc, deltaT, basinWidthM);
        const double qMocEffPW = qMocFullPW * k_CullumEarthBasinScale * barrierFactor;
        state.MocOhtPW = qMocEffPW;

        // Smooth zero-mean meridional overturning heat convergence matching Q(lat) = Q_moc * sign(lat) * sin^2(2 * lat):
        // dQ/d(lat) = 4 * Q_moc * sin(2 * lat) * cos(2 * lat) * sign(lat) = 2 * Q_moc * sign(lat) * sin(4 * lat).
        const double qMocW = qMocEffPW * 1.0e15;
        const double denomBase = 2.0 * std::numbers::pi * mesh.RadiusM * mesh.RadiusM;

        for (size_t i = 0; i < n; ++i)
        {
            if (connected_ocean[i] == 0u)
            {
                continue;
            }

            const double sinLat = std::clamp(static_cast<double>(mesh.SinLat[i]), -1.0, 1.0);
            const double cosLat = std::max(static_cast<double>(mesh.CosLat[i]), 0.05);
            const double lat = std::asin(sinLat);
            const double sgn = (lat >= 0.0) ? 1.0 : -1.0;
            const double dQdLat = 2.0 * qMocW * sgn * std::sin(4.0 * lat);
            const double fMoc = -dQdLat / (denomBase * cosLat);
            state.OceanHeatFluxWM2[i] += static_cast<float>(fMoc);
        }
    }

    void RemoveOceanMeanAndClamp(std::span<const uint8_t> connected_ocean,
                                 std::span<float> flux_w_m2,
                                 double& out_mean_w_m2) noexcept
    {
        const size_t n = connected_ocean.size();
        double sum = 0.0;
        size_t count = 0u;

        for (size_t i = 0; i < n; ++i)
        {
            if (connected_ocean[i] != 0u)
            {
                const double clamped = std::clamp(static_cast<double>(flux_w_m2[i]),
                                                  -k_MaxHeatFluxWM2,
                                                  k_MaxHeatFluxWM2);
                flux_w_m2[i] = static_cast<float>(clamped);
                sum += clamped;
                ++count;
            }
            else
            {
                flux_w_m2[i] = 0.0f;
            }
        }

        if (count == 0u)
        {
            out_mean_w_m2 = 0.0;
            return;
        }

        const double mean = sum / static_cast<double>(count);
        double residualSum = 0.0;

        for (size_t i = 0; i < n; ++i)
        {
            if (connected_ocean[i] != 0u)
            {
                const double v = static_cast<double>(flux_w_m2[i]) - mean;
                flux_w_m2[i] = static_cast<float>(v);
                residualSum += v;
            }
        }

        out_mean_w_m2 = residualSum / static_cast<double>(n);
    }
}
}
