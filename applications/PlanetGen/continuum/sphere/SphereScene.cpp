#include "SphereScene.hpp"
#include "SphereConstants.hpp"
#include "SphereMesh.hpp"
#include "SphereTypes.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <numbers>
#include <queue>
#include <span>
#include <utility>
#include <vector>

namespace continuum::sphere
{
    namespace
    {
        uint64_t MixSeed64(uint64_t state) noexcept;
        double ValueNoise3D(double x, double y, double z, uint32_t seed) noexcept;
        double Fbm3D(Vec3d p, uint32_t seed, int32_t octaves) noexcept;
        void SeedNoiseContinents(const SphereMeshData& mesh,
                                 uint32_t seed,
                                 double land_fraction,
                                 bool traits_enabled,
                                 SphereSceneData& scene);
        std::vector<int32_t> BuildCaptureSteps(int32_t total_steps, double dt_my, double capture_every_my);
    }

    SphereSceneData BuildSphereScene(SphereSceneKind kind,
                                     const SphereMeshData& mesh,
                                     bool traits_enabled,
                                     double span_my_override,
                                     double capture_every_my,
                                     uint32_t seed,
                                     double land_fraction)
    {
        SphereSceneData scene{};
        const size_t nCells = static_cast<size_t>(mesh.CellCount);
        scene.T0.assign(nCells, 0.0f);
        scene.Trait0.assign(nCells, 0.0f);
        scene.DriveA.assign(nCells * 4u, 0.0f);
        scene.DriveB.assign(nCells * 4u, 0.0f);

        // CFL-based dt: Courant ~ 0.35 at 50 km/My for clean SSP-RK2 stability across skewed cells
        scene.DtMy = 0.35 * mesh.DxKm / k_DriveSpeedKmPerMy;

        if (kind == SphereSceneKind::SpinPole)
        {
            scene.Name = "spin_pole";
            const double spanMy = (span_my_override > 0.0) ? span_my_override : 150.0;
            scene.Steps = std::max(1, static_cast<int32_t>(std::round(spanMy / scene.DtMy)));
            scene.DriveBlendStartMy = 0.0;
            scene.DriveBlendEndMy = 0.0;

            // Place an asymmetric continent (main disc + attached peninsula) across a polar seam and 7-neighbor corner
            const Vec3d cMain = Norm3({ 0.55, 0.55, 0.63 });
            const Vec3d cPen = Norm3({ 0.25, 0.72, 0.65 });
            const double rMainKm = 2100.0;
            const double rPenKm = 950.0;
            const double rampKm = 180.0;

            // Rigid-body rotation axis tilted so the continent sweeps directly across the North Pole and seams
            const Vec3d omegaDir = Norm3({ 0.82, -0.57, 0.0 });
            const double omegaRadPerMy = k_DriveSpeedKmPerMy / k_PlanetRadiusKm;
            const Vec3d omega = Scale3(omegaDir, omegaRadPerMy);

            for (size_t i = 0u; i < nCells; ++i)
            {
                const Vec3d r = mesh.CellDirs[i];
                const double dMain = GeodesicKm(r, cMain);
                const double dPen = GeodesicKm(r, cPen);

                const double tMain = k_T0Km * std::clamp((rMainKm - dMain) / rampKm, 0.0, 1.0);
                const double tPen = k_T0Km * std::clamp((rPenKm - dPen) / rampKm, 0.0, 1.0);
                const double tVal = std::max(tMain, tPen);
                scene.T0[i] = static_cast<float>(tVal);

                if (traits_enabled && tVal > 0.0)
                {
                    const double traitVal = (dMain < 1400.0) ? 0.85 : -0.65;
                    scene.Trait0[i] = static_cast<float>(tVal * traitVal);
                }

                // Pure rigid rotation v = omega x (R * r)
                const Vec3d v = Cross3(omega, Scale3(r, k_PlanetRadiusKm));
                scene.DriveA[i * 4u + 0u] = static_cast<float>(v.X);
                scene.DriveA[i * 4u + 1u] = static_cast<float>(v.Y);
                scene.DriveA[i * 4u + 2u] = static_cast<float>(v.Z);
                scene.DriveB[i * 4u + 0u] = static_cast<float>(v.X);
                scene.DriveB[i * 4u + 1u] = static_cast<float>(v.Y);
                scene.DriveB[i * 4u + 2u] = static_cast<float>(v.Z);
            }

            scene.CaptureSteps = BuildCaptureSteps(scene.Steps, scene.DtMy, capture_every_my);

            return scene;
        }

        // G2 Earth-like 300 My scene: 5 continents (craton cores + soft margins),
        // D4 smooth spherical-harmonic poloidal + toroidal drive with supercontinent assembly -> breakup,
        // and 2 pulsed mantle plumes.
        // noise_earth has the same drive and plumes; only the continents and their traits come from noise.
        const bool noiseContinents = kind == SphereSceneKind::NoiseEarth;
        scene.Name = noiseContinents ? "noise_earth" : "g2_earth";
        const double spanMy = (span_my_override > 0.0) ? span_my_override : 300.0;
        scene.Steps = std::max(1, static_cast<int32_t>(std::round(spanMy / scene.DtMy)));
        scene.DriveBlendStartMy = 0.45 * spanMy;
        scene.DriveBlendEndMy = 0.60 * spanMy;

        // Smooth low-degree spherical-harmonic continent seed (independent of HEALPix order -> exact G2b invariance)
        struct ContLobe
        {
            Vec3d Center;
            double RadiusKm;
            double Trait;
        };

        const std::array<ContLobe, 7> lobes
        {{
            { Norm3({  0.85,  0.35,  0.38 }), 3100.0,  0.85 }, // Northern craton A
            { Norm3({  0.65,  0.68,  0.33 }), 1650.0, -0.75 }, // Soft peninsula on A
            { Norm3({ -0.30,  0.88,  0.37 }), 2850.0,  0.75 }, // Eastern craton B
            { Norm3({ -0.82,  0.22, -0.52 }), 3200.0,  0.80 }, // Southern craton C
            { Norm3({ -0.55, -0.72, -0.42 }), 1750.0, -0.70 }, // Soft belt on C
            { Norm3({  0.42, -0.84, -0.34 }), 2650.0,  0.65 }, // Western continent D
            { Norm3({  0.15, -0.25,  0.95 }), 1500.0, -0.85 }, // Polar terrane E (tests pole crossing!)
        }};

        const double rampKm = 260.0;
        const std::span<const ContLobe> activeLobes = noiseContinents
            ? std::span<const ContLobe>{}
            : std::span<const ContLobe>{ lobes };

        // D4 smooth poloidal (Phi) + toroidal (Psi) potentials evaluated analytically from low-degree harmonics
        // (zero toroidal l=1, pure l=2..4 spherical harmonics -> completely resolution-independent).
        const auto evalDrive = [](Vec3d r, bool breakupPhase) -> Vec3d
        {
            const double x = r.X;
            const double y = r.Y;
            const double z = r.Z;

            // Analytic gradients of smooth l=2,3 spherical harmonics on the unit sphere (grad_s f = ProjectTangent(grad f, r))
            Vec3d gradPhi{};
            Vec3d gradPsi{};

            if (!breakupPhase)
            {
                // Assembly: downwelling near (+0.2, +0.9, +0.2) and (-0.2, -0.9, -0.2) + toroidal shear/spin
                // Phi1 = x*y + 0.6*y*z + 0.4*(3*z^2 - 1)/2 + 0.5*(x^2 - y^2)
                gradPhi =
                {
                    y + 1.0 * x - 0.8 * z,
                    x + 0.6 * z - 1.0 * y + 0.9 * (1.0 - 2.0 * y * y),
                    0.6 * y + 1.2 * z - 0.8 * x,
                };
                // Toroidal Psi (l=2,3 only, zero l=1): gives continent rotation and oblique collision
                gradPsi =
                {
                    0.7 * z - 0.5 * y,
                    0.7 * z - 0.5 * x,
                    0.7 * (x + y) + 0.6 * (x * x - y * y),
                };
            }
            else
            {
                // Breakup: upwelling under assembled supercontinent + new orthogonal convergence
                gradPhi =
                {
                    -0.9 * x - 0.7 * y + 0.6 * z,
                    -0.7 * x + 1.1 * y - 0.8 * z,
                    0.6 * x - 0.8 * y - 0.9 * z,
                };
                gradPsi =
                {
                    -0.6 * z + 0.8 * y,
                    0.8 * x + 0.5 * z,
                    -0.6 * x + 0.5 * y - 0.5 * (x * x - y * y),
                };
            }

            const Vec3d uPol = ProjectTangent3(gradPhi, r);
            const Vec3d uTor = Cross3(r, ProjectTangent3(gradPsi, r));
            return Add3(Scale3(uPol, 28.0), Scale3(uTor, 22.0));
        };

        // Normalize peak drive speed to 50 km/My so CFL is exact
        double maxSpeedA = 1.0;
        double maxSpeedB = 1.0;

        for (size_t i = 0u; i < nCells; ++i)
        {
            maxSpeedA = std::max(maxSpeedA, Len3(evalDrive(mesh.CellDirs[i], false)));
            maxSpeedB = std::max(maxSpeedB, Len3(evalDrive(mesh.CellDirs[i], true)));
        }

        const double scaleA = k_DriveSpeedKmPerMy / maxSpeedA;
        const double scaleB = k_DriveSpeedKmPerMy / maxSpeedB;

        for (size_t i = 0u; i < nCells; ++i)
        {
            const Vec3d r = mesh.CellDirs[i];

            // Perturb radius slightly with smooth l=3,4 harmonics so coastlines are organic (not circles)
            const double coastWarpKm = 280.0 * (r.X * r.Y * r.Z * 3.0 + 0.35 * (r.X * r.X - r.Y * r.Y) * r.Z);

            double tBest = 0.0;
            double traitWeighted = 0.0;
            double weightSum = 0.0;

            for (const ContLobe& lobe : activeLobes)
            {
                const double d = GeodesicKm(r, lobe.Center) + coastWarpKm;
                const double tLobe = k_T0Km * std::clamp((lobe.RadiusKm - d) / rampKm, 0.0, 1.0);

                if (tLobe > 0.0)
                {
                    tBest = std::max(tBest, tLobe);
                    const double w = tLobe * tLobe;
                    traitWeighted += w * lobe.Trait;
                    weightSum += w;
                }
            }

            scene.T0[i] = static_cast<float>(tBest);

            if (traits_enabled && tBest > 0.0 && weightSum > 0.0)
            {
                const double tr = std::clamp(traitWeighted / weightSum, -1.0, 1.0);
                scene.Trait0[i] = static_cast<float>(tBest * tr);
            }

            const Vec3d vA = Scale3(evalDrive(r, false), scaleA);
            const Vec3d vB = Scale3(evalDrive(r, true), scaleB);
            scene.DriveA[i * 4u + 0u] = static_cast<float>(vA.X);
            scene.DriveA[i * 4u + 1u] = static_cast<float>(vA.Y);
            scene.DriveA[i * 4u + 2u] = static_cast<float>(vA.Z);
            scene.DriveB[i * 4u + 0u] = static_cast<float>(vB.X);
            scene.DriveB[i * 4u + 1u] = static_cast<float>(vB.Y);
            scene.DriveB[i * 4u + 2u] = static_cast<float>(vB.Z);
        }

        if (noiseContinents)
        {
            SeedNoiseContinents(mesh, seed, land_fraction, traits_enabled, scene);
        }

        // Two pulsed mantle plumes
        scene.Plumes.push_back(SpherePlumeSpec
        {
            .Dir = Norm3({ 0.45, 0.78, 0.42 }),
            .SigmaKm = 220.0,
            .PeakRateKmPerMy = 0.70,
            .PeriodMy = 40.0,
            .OnMy = 12.0,
        });
        scene.Plumes.push_back(SpherePlumeSpec
        {
            .Dir = Norm3({ -0.60, -0.55, -0.58 }),
            .SigmaKm = 240.0,
            .PeakRateKmPerMy = 0.65,
            .PeriodMy = 45.0,
            .OnMy = 14.0,
        });

        scene.CaptureSteps = BuildCaptureSteps(scene.Steps, scene.DtMy, capture_every_my);

        return scene;
    }


    double ComputeWaterVolumeForSeaLevel(std::span<const float> thickness, double cell_area_km2, double sea_level_km) noexcept
    {
        double vol = 0.0;

        for (const float tVal : thickness)
        {
            const double elev = (tVal > static_cast<float>(k_EpsKm))
                ? (static_cast<double>(tVal) - k_T0Km) * k_ElevPerT
                : k_OceanFloorKm;

            if (sea_level_km > elev)
            {
                vol += (sea_level_km - elev);
            }
        }

        return vol * cell_area_km2;
    }

    double SolveSeaLevelForWaterVolume(std::span<const float> thickness, double cell_area_km2, double target_water_vol) noexcept
    {
        double lo = -6.0;
        double hi = 10.0;

        for (int32_t it = 0; it < 40; ++it)
        {
            const double mid = 0.5 * (lo + hi);
            const double vol = ComputeWaterVolumeForSeaLevel(thickness, cell_area_km2, mid);

            if (vol < target_water_vol)
            {
                lo = mid;
            }
            else
            {
                hi = mid;
            }
        }

        return 0.5 * (lo + hi);
    }

    double SolveInitialSeaLevelForLandFraction(std::span<const float> thickness, double target_land_frac) noexcept
    {
        std::vector<double> elevs;
        elevs.reserve(thickness.size());

        for (const float tVal : thickness)
        {
            const double elev = (tVal > static_cast<float>(k_EpsKm))
                ? (static_cast<double>(tVal) - k_T0Km) * k_ElevPerT
                : k_OceanFloorKm;
            elevs.push_back(elev);
        }

        std::ranges::sort(elevs);
        const size_t idx = std::min(
            elevs.size() - 1u,
            static_cast<size_t>(std::round((1.0 - target_land_frac) * static_cast<double>(elevs.size()))));
        return std::max(elevs[idx], -0.8);
    }

    double PlumeOnTime(double t0, double t1, double period_my, double on_my) noexcept
    {
        if (period_my <= 0.0 || on_my <= 0.0)
        {
            return 0.0;
        }

        const int64_t kStart = static_cast<int64_t>(std::floor(t0 / period_my));
        const int64_t kEnd = static_cast<int64_t>(std::floor(t1 / period_my));
        double total = 0.0;

        for (int64_t k = kStart; k <= kEnd; ++k)
        {
            const double winStart = static_cast<double>(k) * period_my;
            const double winEnd = winStart + on_my;
            const double lo = std::max(t0, winStart);
            const double hi = std::min(t1, winEnd);

            if (hi > lo)
            {
                total += (hi - lo);
            }
        }

        return total;
    }

    UniformsHost MakeUniforms(const SphereMeshData& mesh,
                              const SphereSceneData& scene,
                              const RunOptions& options,
                              int32_t smooth_sweeps,
                              int32_t channel_substeps)
    {
        // Physical Airy GPE: KgOverA0 = g * rho_c * (1 - rho_c / rho_m) / (2 * a0_eff) * sec_per_My
        const double basalDrag = std::max(options.BasalDragPaSPerM, 1e10);
        const double kgOverA0 = k_GravityMPerS2 * k_RhoCrustKgPerM3 * k_ElevPerT
            / (2.0 * basalDrag) * k_SecondsPerMy;
        const double lcKm = std::sqrt(
            2.0 * kgOverA0 * k_LithosphereKm * k_LithosphereKm * k_LithosphereKm / (k_Argand * k_ArgandU0));

        const double edotDecayW = std::exp(-scene.DtMy / k_TauEMy);
        const double smoothK = (k_LwKm * k_LwKm) / (2.0 * static_cast<double>(smooth_sweeps));

        const double hMeters = k_ChannelHMaxKm * 1000.0;
        const double kappaPerS = (k_RhoCrustKgPerM3 * k_GravityMPerS2) * (hMeters * hMeters * hMeters)
            / (12.0 * k_ChannelMuPaS);
        const double kFull = kappaPerS * 1e-6 * k_SecondsPerMy * k_ElevPerT;
        const double channelKSub = (scene.DtMy / static_cast<double>(channel_substeps)) * kFull;

        UniformsHost u{};
        u.CellCount = static_cast<uint32_t>(mesh.CellCount);
        u.EdgeCount = static_cast<uint32_t>(mesh.EdgeCount);
        u.Order = mesh.Order;
        u.PlanetRadiusKm = static_cast<float>(k_PlanetRadiusKm);

        u.CellAreaKm2 = static_cast<float>(mesh.CellAreaKm2);
        u.InvCellAreaKm2 = static_cast<float>(1.0 / mesh.CellAreaKm2);
        u.DxKm = static_cast<float>(mesh.DxKm);
        u.DtMy = static_cast<float>(scene.DtMy);

        u.T0Km = static_cast<float>(k_T0Km);
        u.EpsKm = static_cast<float>(k_EpsKm);
        u.ExWKm = static_cast<float>(k_ExWKm);
        u.LcKm = static_cast<float>(lcKm);

        u.LminKm = static_cast<float>(k_LminKm);
        u.KgOverA0 = static_cast<float>(kgOverA0);
        u.EdotYPerMy = static_cast<float>(k_EdotYPerMy);
        u.AFloor = static_cast<float>(k_AFloor);

        u.EdotDecayW = static_cast<float>(edotDecayW);
        u.SmoothK = static_cast<float>(smoothK);
        u.ThincBeta = static_cast<float>(k_ThincBeta);
        // A sea level below every thickness turns THINC off: no coast cell passes the test in AdvectEdgeFluxCS.
        u.ThincSeaKm = options.ThincEnabled ? static_cast<float>(k_ThincSeaKm) : -1.0f;

        u.ChannelKSub = static_cast<float>(channelKSub);
        u.ChannelOnsetKm = static_cast<float>(k_ChannelOnsetKm);
        u.ChannelHMaxKm = static_cast<float>(k_ChannelHMaxKm);
        u.ChannelRecvLoKm = static_cast<float>(k_ChannelRecvLoKm);

        u.ChannelRecvHiKm = static_cast<float>(k_ChannelRecvHiKm);
        u.PtCfl = options.PtCfl;
        u.PtDamp = options.PtDamp;
        u.TraitLog2Span = options.TraitsEnabled ? 2.0f : 0.0f;

        u.PlumeRampLoKm = static_cast<float>(k_PlumeRampLoKm);
        u.PlumeRampWidthKm = static_cast<float>(k_PlumeRampWidthKm);
        u.PlumeCount = static_cast<uint32_t>(std::min<size_t>(scene.Plumes.size(), 4u));
        u.Flags = 0u;

        for (size_t p = 0u; p < scene.Plumes.size() && p < 4u; ++p)
        {
            const SpherePlumeSpec& pl = scene.Plumes[p];
            u.Plumes[p].x = static_cast<float>(pl.Dir.X);
            u.Plumes[p].y = static_cast<float>(pl.Dir.Y);
            u.Plumes[p].z = static_cast<float>(pl.Dir.Z);
            u.Plumes[p].w = static_cast<float>(1.0 / (2.0 * pl.SigmaKm * pl.SigmaKm));
        }

        u.RuptureKm = static_cast<float>(k_T0Km / k_RuptureStretchFactor);

        return u;
    }


    namespace
    {
    uint64_t MixSeed64(uint64_t state) noexcept
    {
        state += 0x9e3779b97f4a7c15ull;
        state = (state ^ (state >> 30u)) * 0xbf58476d1ce4e5b9ull;
        state = (state ^ (state >> 27u)) * 0x94d049bb133111ebull;
        return state ^ (state >> 31u);
    }

    double ValueNoise3D(double x, double y, double z, uint32_t seed) noexcept
    {
        const double fx = std::floor(x);
        const double fy = std::floor(y);
        const double fz = std::floor(z);
        const int32_t ix = static_cast<int32_t>(fx);
        const int32_t iy = static_cast<int32_t>(fy);
        const int32_t iz = static_cast<int32_t>(fz);

        const double tx = x - fx;
        const double ty = y - fy;
        const double tz = z - fz;
        const double ux = tx * tx * tx * (tx * (tx * 6.0 - 15.0) + 10.0);
        const double uy = ty * ty * ty * (ty * (ty * 6.0 - 15.0) + 10.0);
        const double uz = tz * tz * tz * (tz * (tz * 6.0 - 15.0) + 10.0);

        const auto corner = [seed](int32_t cx, int32_t cy, int32_t cz) noexcept -> double
        {
            const uint32_t hx = static_cast<uint32_t>(cx) * 374761393u;
            const uint32_t hy = static_cast<uint32_t>(cy) * 668265263u;
            const uint32_t hz = static_cast<uint32_t>(cz) * 2147483647u;
            uint32_t h = hx ^ hy ^ hz ^ (seed * 1664525u + 1013904223u);
            h = (h ^ (h >> 13u)) * 1274126177u;
            h = h ^ (h >> 16u);
            return static_cast<double>(h & 0x00ffffffu) / 16777215.0;
        };

        const double x00 = corner(ix, iy, iz) + (corner(ix + 1, iy, iz) - corner(ix, iy, iz)) * ux;
        const double x10 = corner(ix, iy + 1, iz) + (corner(ix + 1, iy + 1, iz) - corner(ix, iy + 1, iz)) * ux;
        const double x01 = corner(ix, iy, iz + 1) + (corner(ix + 1, iy, iz + 1) - corner(ix, iy, iz + 1)) * ux;
        const double x11 = corner(ix, iy + 1, iz + 1) + (corner(ix + 1, iy + 1, iz + 1) - corner(ix, iy + 1, iz + 1)) * ux;
        const double y0 = x00 + (x10 - x00) * uy;
        const double y1 = x01 + (x11 - x01) * uy;
        return y0 + (y1 - y0) * uz;
    }

    double Fbm3D(Vec3d p, uint32_t seed, int32_t octaves) noexcept
    {
        double sum = 0.0;
        double norm = 0.0;
        double amp = 1.0;
        double freq = 1.0;

        for (int32_t o = 0; o < octaves; ++o)
        {
            sum += amp * ValueNoise3D(p.X * freq, p.Y * freq, p.Z * freq, seed + static_cast<uint32_t>(o) * 97u);
            norm += amp;
            amp *= k_NoiseGain;
            freq *= k_NoiseLacunarity;
        }

        return (norm > 0.0) ? (sum / norm) : 0.0;
    }

    void SeedNoiseContinents(const SphereMeshData& mesh,
                             uint32_t seed,
                             double land_fraction,
                             bool traits_enabled,
                             SphereSceneData& scene)
    {
        const size_t nCells = static_cast<size_t>(mesh.CellCount);
        const uint32_t noiseSeed = static_cast<uint32_t>(MixSeed64(seed) & 0xffffffffu);
        std::vector<double> score(nCells, 0.0);
        std::vector<double> province(nCells, 0.0);

        // Continent score: domain-warped macro fBm plus unwarped detail. Provinces: an independent warped fBm.
        for (size_t i = 0u; i < nCells; ++i)
        {
            const Vec3d r = mesh.CellDirs[i];
            const Vec3d pw = Scale3(r, k_NoiseWarpFreq);
            const Vec3d warp
            {
                Fbm3D(Add3(pw, Vec3d{ 3.1, -1.7, 0.5 }), noiseSeed + 101u, k_NoiseWarpOctaves) - 0.5,
                Fbm3D(Add3(pw, Vec3d{ -4.3, 2.9, -1.2 }), noiseSeed + 202u, k_NoiseWarpOctaves) - 0.5,
                Fbm3D(Add3(pw, Vec3d{ 1.4, 3.7, 2.3 }), noiseSeed + 303u, k_NoiseWarpOctaves) - 0.5,
            };
            const Vec3d w = Norm3(Add3(r, Scale3(warp, k_NoiseWarpAmp)));

            const double macro = Fbm3D(Scale3(w, k_NoiseMacroFreq), noiseSeed + 707u, k_NoiseMacroOctaves);
            const double detail = Fbm3D(Scale3(r, k_NoiseDetailFreq), noiseSeed + 808u, k_NoiseDetailOctaves);
            score[i] = k_NoiseMacroWeight * macro + (1.0 - k_NoiseMacroWeight) * detail;
            province[i] = Fbm3D(Scale3(w, k_NoiseProvinceFreq), noiseSeed + 909u, k_NoiseProvinceOctaves);
        }

        // Land is the land_fraction of cells with the highest score
        std::vector<double> sorted = score;
        const size_t landCount = static_cast<size_t>(std::clamp(land_fraction, 0.0, 1.0) * static_cast<double>(nCells));
        const size_t threshIdx = nCells - std::max<size_t>(landCount, 1u);
        std::nth_element(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(threshIdx), sorted.end());
        const double threshold = sorted[threshIdx];

        // Distance from each land cell to the nearest ocean cell (Dijkstra over cell centres)
        using QueueEntry = std::pair<double, uint32_t>;
        std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<QueueEntry>> frontier;
        std::vector<double> coastKm(nCells, std::numeric_limits<double>::infinity());

        for (size_t i = 0u; i < nCells; ++i)
        {
            if (score[i] < threshold)
            {
                coastKm[i] = 0.0;
                frontier.emplace(0.0, static_cast<uint32_t>(i));
            }
        }

        while (!frontier.empty())
        {
            const auto [dist, cell] = frontier.top();
            frontier.pop();

            if (dist > coastKm[cell])
            {
                continue;
            }

            for (uint32_t k = 0u; k < 4u; ++k)
            {
                const uint32_t edge = mesh.CellEdges[static_cast<size_t>(cell) * 4u + k] & ~k_EdgeSignMask;
                const uint32_t a = mesh.EdgeCells[static_cast<size_t>(edge) * 2u + 0u];
                const uint32_t b = mesh.EdgeCells[static_cast<size_t>(edge) * 2u + 1u];
                const uint32_t nb = (a == cell) ? b : a;
                const double next = dist + static_cast<double>(mesh.EdgeMidDist[static_cast<size_t>(edge) * 4u + 3u]);

                if (next < coastKm[nb])
                {
                    coastKm[nb] = next;
                    frontier.emplace(next, nb);
                }
            }
        }

        // Province rank among land cells sets the trait: uniform in [-1, 1], independent of the noise amplitude
        std::vector<uint32_t> landCells;
        landCells.reserve(landCount);

        for (size_t i = 0u; i < nCells; ++i)
        {
            const double tVal = k_T0Km * std::clamp(coastKm[i] / k_NoiseCoastRampKm, 0.0, 1.0);
            scene.T0[i] = static_cast<float>(tVal);
            scene.Trait0[i] = 0.0f;

            if (tVal > 0.0)
            {
                landCells.push_back(static_cast<uint32_t>(i));
            }
        }

        if (!traits_enabled || landCells.size() < 2u)
        {
            return;
        }

        const auto byProvince = [&province](uint32_t lhs, uint32_t rhs) noexcept
        {
            return province[lhs] < province[rhs];
        };
        std::sort(landCells.begin(), landCells.end(), byProvince);
        const double rankScale = 2.0 / static_cast<double>(landCells.size() - 1u);

        for (size_t rank = 0u; rank < landCells.size(); ++rank)
        {
            const uint32_t i = landCells[rank];
            const double trait = static_cast<double>(rank) * rankScale - 1.0;
            scene.Trait0[i] = static_cast<float>(static_cast<double>(scene.T0[i]) * trait);
        }
    }


    std::vector<int32_t> BuildCaptureSteps(int32_t total_steps, double dt_my, double capture_every_my)
    {
        std::vector<int32_t> steps;

        if (capture_every_my > 0.0 && dt_my > 0.0)
        {
            const double spanMy = static_cast<double>(total_steps) * dt_my;
            const int32_t count = std::max(1, static_cast<int32_t>(std::floor(spanMy / capture_every_my + 1e-6)));
            steps.reserve(static_cast<size_t>(count) + 2u);

            for (int32_t f = 0; f <= count; ++f)
            {
                const int32_t st = std::clamp(
                    static_cast<int32_t>(std::round(static_cast<double>(f) * capture_every_my / dt_my)),
                    0,
                    total_steps);

                if (steps.empty() || steps.back() != st)
                {
                    steps.push_back(st);
                }
            }

            if (steps.empty() || steps.back() != total_steps)
            {
                steps.push_back(total_steps);
            }

            return steps;
        }

        const int32_t frameCount = 7;
        steps.reserve(static_cast<size_t>(frameCount));

        for (int32_t f = 0; f < frameCount; ++f)
        {
            const int32_t st = static_cast<int32_t>(std::round(
                static_cast<double>(f) * static_cast<double>(total_steps) / static_cast<double>(frameCount - 1)));
            steps.push_back(st);
        }

        return steps;
    }

    }
}
