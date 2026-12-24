#include "SphereScene.hpp"
#include "SphereConstants.hpp"
#include "SphereMesh.hpp"
#include "SphereTypes.hpp"
#include "math/MathDouble.hpp"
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
        // The sample points of one mantle source: First rotated about Axis by k * StepRad, k < Count.
        struct MantleArc
        {
            Vec3d First;
            Vec3d Axis;
            double StepRad;
            int32_t Count;
            double Eps;
        };

        uint64_t MixSeed64(uint64_t state) noexcept;
        double ValueNoise3D(double x, double y, double z, uint32_t seed) noexcept;
        double Fbm3D(Vec3d p, uint32_t seed, int32_t octaves) noexcept;
        double SwissTurbulence3D(Vec3d p, uint32_t seed, int32_t octaves) noexcept;
        void SeedNoiseContinents(const SphereMeshData& mesh,
                                 uint32_t seed,
                                 double land_fraction,
                                 bool traits_enabled,
                                 bool tectonic_v2,
                                 double craton_interior_km,
                                 int32_t terrane_count,
                                 const TraitFieldSpec& trait_field,
                                 SphereSceneData& scene);
        std::vector<int32_t> BuildCaptureSteps(int32_t total_steps, double dt_my, double capture_every_my);
        double SeedUniform(uint64_t& state) noexcept;
        Vec3d SeedDirection(uint64_t& state) noexcept;
        std::vector<MantleSourceSpec> BuildSupercontinentCycle(uint32_t seed,
                                                               double span_my,
                                                               CycleStyleKind cycle_style,
                                                               bool scheduled_rift);
        std::vector<MantleSourceSpec> BuildConvectionCells(uint32_t seed, double span_my);
        std::vector<MantleSourceSpec> SegmentDriveArcs(const std::vector<MantleSourceSpec>& sources, uint32_t seed,
                                                       const DriveShapeSpec& shape);
        std::vector<MantleSourceSpec> BuildPulsedPlume(Vec3d dir, double sigma_km, double peak_rate_km_per_my,
                                                       double period_my, double on_my, double span_my);
        MantleArc MakeMantleArc(const MantleSourceSpec& spec) noexcept;
        void MantleBasis(Vec3d r, const MantleArc& arc, Vec3d& out_toward, Vec3d& out_around) noexcept;
        double MaxProfileSpeed(const MantleArc& arc, bool around) noexcept;
        void PackMantleSources(SphereSceneData& scene);
        double EvaluatePeakDrive(const SphereMeshData& mesh, const SphereSceneData& scene, double span_my);
        math::DoubleVector Dot3x4(const math::DoubleVector3x4& a, const math::DoubleVector3x4& b) noexcept;
        void FinishSceneTiming(const SphereMeshData& mesh,
                               double span_my,
                               double capture_every_my,
                               double dynamic_rift_speed_km_per_my,
                               SphereSceneData& scene);
    }

    SphereSceneData BuildSphereScene(SphereSceneKind kind,
                                     const SphereMeshData& mesh,
                                     bool traits_enabled,
                                     double span_my_override,
                                     double capture_every_my,
                                     uint32_t seed,
                                     double land_fraction,
                                     CycleStyleKind cycle_style,
                                     double craton_interior_km,
                                     int32_t terrane_count,
                                     const TraitFieldSpec& trait_field,
                                     const DriveShapeSpec& drive_shape,
                                     const HeatRiftSpec& heat_rift)
    {
        SphereSceneData scene{};
        const size_t nCells = static_cast<size_t>(mesh.CellCount);
        scene.T0.assign(nCells, 0.0f);
        scene.Trait0.assign(nCells, 0.0f);
        scene.Lip0.assign(nCells, 0.0f);
        scene.DriveA.assign(nCells * 4u, 0.0f);
        scene.DriveB.assign(nCells * 4u, 0.0f);

        if (kind == SphereSceneKind::SpinPole)
        {
            scene.Name = "spin_pole";
            const double spanMy = (span_my_override > 0.0) ? span_my_override : 150.0;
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

            FinishSceneTiming(mesh, spanMy, capture_every_my, 0.0, scene);
            return scene;
        }

        // G2 Earth-like 300 My scene: 5 continents (craton cores + soft margins),
        // D4 smooth spherical-harmonic poloidal + toroidal drive with supercontinent assembly -> breakup,
        // and 2 pulsed mantle plumes.
        // noise_earth: continents and traits from noise, and the whole drive from mantle sources (a seeded
        // supercontinent cycle); its harmonic keyframes stay zero.
        const bool noiseContinents = kind == SphereSceneKind::NoiseEarth;
        scene.Name = noiseContinents ? "noise_earth" : "g2_earth";
        const double spanMy = (span_my_override > 0.0) ? span_my_override : 300.0;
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

            if (noiseContinents)
            {
                continue;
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
            const bool tectonicV2 = cycle_style != CycleStyleKind::Legacy;
            SeedNoiseContinents(mesh, seed, land_fraction, traits_enabled, tectonicV2, craton_interior_km, terrane_count, trait_field, scene);
            scene.MantleSources = BuildSupercontinentCycle(seed, spanMy, cycle_style, !heat_rift.Enabled);
            scene.MantleSourceReserve = heat_rift.Enabled ? heat_rift.Reserve : 0;

            if (drive_shape.SegmentDeg > 0.0)
            {
                scene.MantleSources = SegmentDriveArcs(scene.MantleSources, seed, drive_shape);
            }
        }
        else
        {
            // Two pulsed mantle plumes (the G2 scene's plumes, now as mantle sources with crust deposit only)
            const std::vector<MantleSourceSpec> plumeA = BuildPulsedPlume(Norm3({ 0.45, 0.78, 0.42 }), 220.0, 0.70, 40.0, 12.0, spanMy);
            const std::vector<MantleSourceSpec> plumeB = BuildPulsedPlume(Norm3({ -0.60, -0.55, -0.58 }), 240.0, 0.65, 45.0, 14.0, spanMy);
            scene.MantleSources.insert(scene.MantleSources.end(), plumeA.begin(), plumeA.end());
            scene.MantleSources.insert(scene.MantleSources.end(), plumeB.begin(), plumeB.end());
        }

        const double dynamicRiftSpeed = (noiseContinents && heat_rift.Enabled && !heat_rift.Legacy)
            ? heat_rift.SpeedKmPerMy
            : 0.0;
        FinishSceneTiming(mesh, spanMy, capture_every_my, dynamicRiftSpeed, scene);
        return scene;
    }


    double CellElevationKm(float thickness_km) noexcept
    {
        return (thickness_km > static_cast<float>(k_EpsKm))
            ? (static_cast<double>(thickness_km) - k_T0Km) * k_ElevPerT
            : k_OceanFloorKm;
    }

    double UnifiedElevationKm(float thickness_km,
                              float ocean_elev_km,
                              float ocean_state_y,
                              float flexure_km,
                              float dynamic_topo_km) noexcept
    {
        constexpr double k_OceanBlendKm = 20.0;
        const double tVal = static_cast<double>(thickness_km);
        const double u = std::clamp(tVal / k_OceanBlendKm, 0.0, 1.0);
        const double blend = u * u * (3.0 - 2.0 * u);
        const double airy = (tVal - k_T0Km) * k_ElevPerT;
        const double seamount = static_cast<double>(ocean_elev_km) + tVal * k_ElevPerT;
        const double trenchKm = (tVal <= k_OceanBlendKm) ? static_cast<double>(ocean_state_y) : 0.0;
        return seamount + (airy - seamount) * blend - trenchKm
            + static_cast<double>(flexure_km) + static_cast<double>(dynamic_topo_km);
    }

    void ComputeElevationField(std::span<const float> thickness,
                               std::span<const float> ocean_elev_km,
                               std::span<const float> ocean_state,
                               std::span<const float> flexure_km,
                               std::span<const float> dynamic_topo_km,
                               std::vector<float>& out_elev_km)
    {
        const size_t nCells = thickness.size();
        out_elev_km.resize(nCells);

        for (size_t i = 0u; i < nCells; ++i)
        {
            const float oe = (i < ocean_elev_km.size()) ? ocean_elev_km[i] : static_cast<float>(k_OceanFloorKm);
            const float osY = ((i * 2u + 1u) < ocean_state.size()) ? ocean_state[i * 2u + 1u] : 0.0f;
            const float fl = (i < flexure_km.size()) ? flexure_km[i] : 0.0f;
            const float dt = (i < dynamic_topo_km.size()) ? dynamic_topo_km[i] : 0.0f;
            out_elev_km[i] = static_cast<float>(UnifiedElevationKm(thickness[i], oe, osY, fl, dt));
        }
    }

    ShelfStats MeasureShelf(std::span<const float> thickness,
                            std::span<const float> elev_km,
                            std::span<const uint8_t> connected_ocean,
                            const SphereMeshData& mesh,
                            double sea_level_km,
                            double time_my,
                            double max_cfl)
    {
        std::vector<uint8_t> isLand(thickness.size(), 0u);
        int64_t landCells = 0;
        int64_t crustCells = 0;
        int64_t shelfCells = 0;
        int64_t filmCells = 0;
        int32_t enclosedBasinCells = 0;
        double landThickSum = 0.0;
        const float ruptureKm = static_cast<float>(k_T0Km / k_RuptureStretchFactor);

        for (size_t i = 0; i < thickness.size(); ++i)
        {
            const float tVal = thickness[i];
            const double elev = static_cast<double>(elev_km[i]);
            const bool crust = tVal > static_cast<float>(k_EpsKm);
            const bool oceanCell = (i < connected_ocean.size())
                ? (connected_ocean[i] != 0u)
                : (elev < sea_level_km);

            if (!oceanCell)
            {
                isLand[i] = 1u;
                ++landCells;
                landThickSum += static_cast<double>(tVal);

                if (elev < sea_level_km)
                {
                    ++enclosedBasinCells;
                }
            }
            else if (crust && elev > k_OceanFloorKm)
            {
                ++shelfCells;
            }

            if (crust)
            {
                ++crustCells;

                if (tVal < ruptureKm)
                {
                    ++filmCells;
                }
            }
        }

        double coastKm = 0.0;

        for (int32_t e = 0; e < mesh.EdgeCount; ++e)
        {
            const size_t eBase = static_cast<size_t>(e);
            const uint32_t a = mesh.EdgeCells[eBase * 2u + 0u];
            const uint32_t b = mesh.EdgeCells[eBase * 2u + 1u];

            if (isLand[a] != isLand[b])
            {
                coastKm += static_cast<double>(mesh.EdgeNormalLen[eBase * 4u + 3u]);
            }
        }

        const double cellCount = static_cast<double>(thickness.size());
        const double shelfAreaKm2 = static_cast<double>(shelfCells) * mesh.CellAreaKm2;

        ShelfStats stats{};
        stats.TimeMy = time_my;
        stats.LandFrac = static_cast<double>(landCells) / cellCount;
        stats.CrustFrac = static_cast<double>(crustCells) / cellCount;
        stats.ShelfFrac = static_cast<double>(shelfCells) / cellCount;
        stats.ShelfOfCrustFrac = (crustCells > 0) ? static_cast<double>(shelfCells) / static_cast<double>(crustCells) : 0.0;
        stats.CoastKm = coastKm;
        stats.MeanShelfWidthKm = (coastKm > 0.0) ? shelfAreaKm2 / coastKm : 0.0;
        stats.MeanLandThickKm = (landCells > 0) ? (landThickSum / static_cast<double>(landCells)) : 0.0;
        stats.FilmFrac = static_cast<double>(filmCells) / cellCount;
        stats.MaxCfl = max_cfl;
        stats.EnclosedBasinCells = enclosedBasinCells;
        return stats;
    }

    double ComputeWaterVolumeForSeaLevel(std::span<const float> elev_km,
                                         double cell_area_km2,
                                         double sea_level_km) noexcept
    {
        double vol = 0.0;

        for (const float elevVal : elev_km)
        {
            const double elev = static_cast<double>(elevVal);

            if (sea_level_km > elev)
            {
                vol += (sea_level_km - elev);
            }
        }

        return vol * cell_area_km2;
    }

    int64_t CountBasinCells(std::span<const float> thickness) noexcept
    {
        int64_t count = 0;

        for (const float tVal : thickness)
        {
            if (static_cast<double>(tVal) <= k_SeaBasinThickKm)
            {
                ++count;
            }
        }

        return count;
    }

    double SolveSeaLevelForWaterVolume(std::span<const float> elev_km,
                                       double cell_area_km2,
                                       double target_water_vol) noexcept
    {
        double lo = -10.0;
        double hi = 10.0;

        for (int32_t it = 0; it < 40; ++it)
        {
            const double mid = 0.5 * (lo + hi);
            const double vol = ComputeWaterVolumeForSeaLevel(elev_km, cell_area_km2, mid);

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

    DepressionStats SolveDepressions(const SphereMeshData& mesh,
                         std::span<const float> thickness,
                         std::span<const float> elev_km,
                         double sea_level_km,
                         double min_depth_km,
                         double fill_fraction,
                         std::vector<float>& out_depth_km,
                         std::vector<float>& out_basin_target)
    {
        const size_t nCells = thickness.size();
        std::vector<double> elev(nCells, 0.0);

        for (size_t i = 0u; i < nCells; ++i)
        {
            elev[i] = static_cast<double>(elev_km[i]);
        }

        using QueueEntry = std::pair<double, uint32_t>;
        std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<QueueEntry>> frontier;
        std::vector<double> level(nCells, std::numeric_limits<double>::infinity());

        for (size_t i = 0u; i < nCells; ++i)
        {
            if (static_cast<double>(thickness[i]) <= k_SeaBasinThickKm && elev[i] < sea_level_km)
            {
                level[i] = sea_level_km;
                frontier.emplace(sea_level_km, static_cast<uint32_t>(i));
            }
        }

        while (!frontier.empty())
        {
            const auto [lvl, cell] = frontier.top();
            frontier.pop();

            if (lvl > level[cell])
            {
                continue;
            }

            for (uint32_t k = 0u; k < 4u; ++k)
            {
                const uint32_t edge = mesh.CellEdges[static_cast<size_t>(cell) * 4u + k] & ~k_EdgeSignMask;
                const uint32_t a = mesh.EdgeCells[static_cast<size_t>(edge) * 2u + 0u];
                const uint32_t b = mesh.EdgeCells[static_cast<size_t>(edge) * 2u + 1u];
                const uint32_t nb = (a == cell) ? b : a;
                const double next = std::max(elev[nb], lvl);

                if (next < level[nb])
                {
                    level[nb] = next;
                    frontier.emplace(next, nb);
                }
            }
        }

        out_depth_km.assign(nCells, 0.0f);
        out_basin_target.assign(nCells, k_NoBasinTargetKm);
        DepressionStats stats{ .Count = 0, .CellFrac = 0.0, .MaxDepthKm = 0.0,
                         .HighestSurfaceKm = -std::numeric_limits<double>::infinity(),
                         .LowestSurfaceKm = std::numeric_limits<double>::infinity() };
        int64_t depressionCells = 0;

        for (size_t i = 0u; i < nCells; ++i)
        {
            // A level at the sea is the ocean itself (or land); with no seed at all the level stays infinite.
            const bool reachedAtSea = level[i] <= sea_level_km + 1e-9;
            const double surface = level[i];
            const double depth = surface - elev[i];

            if (!reachedAtSea && std::isfinite(level[i]) && depth > min_depth_km)
            {
                out_depth_km[i] = static_cast<float>(depth);
                ++depressionCells;
                stats.MaxDepthKm = std::max(stats.MaxDepthKm, depth);
                stats.HighestSurfaceKm = std::max(stats.HighestSurfaceKm, surface - sea_level_km);
                stats.LowestSurfaceKm = std::min(stats.LowestSurfaceKm, surface - sea_level_km);
            }
        }

        // Count depressions: connected groups of cells
        std::vector<uint8_t> seen(nCells, 0u);
        std::vector<uint32_t> stack;
        std::vector<uint32_t> members;

        for (size_t i = 0u; i < nCells; ++i)
        {
            if (out_depth_km[i] <= 0.0f || seen[i] != 0u)
            {
                continue;
            }

            ++stats.Count;
            seen[i] = 1u;
            stack.push_back(static_cast<uint32_t>(i));
            members.clear();
            float basinMaxDepth = 0.0f;

            while (!stack.empty())
            {
                const uint32_t cell = stack.back();
                stack.pop_back();
                members.push_back(cell);
                basinMaxDepth = std::max(basinMaxDepth, out_depth_km[cell]);

                for (uint32_t k = 0u; k < 4u; ++k)
                {
                    const uint32_t edge = mesh.CellEdges[static_cast<size_t>(cell) * 4u + k] & ~k_EdgeSignMask;
                    const uint32_t a = mesh.EdgeCells[static_cast<size_t>(edge) * 2u + 0u];
                    const uint32_t b = mesh.EdgeCells[static_cast<size_t>(edge) * 2u + 1u];
                    const uint32_t nb = (a == cell) ? b : a;

                    if (out_depth_km[nb] > 0.0f && seen[nb] == 0u)
                    {
                        seen[nb] = 1u;
                        stack.push_back(nb);
                    }
                }
            }

            // Fill target: a flat floor fill_fraction of the basin's depth up from its deepest point, so the basin
            // keeps (1 - fill_fraction) of its depth. In the unified height measure above sea (Ocean.slang, DenudeHeight).
            for (const uint32_t cell : members)
            {
                const double fillLevel = level[cell] - (1.0 - fill_fraction) * static_cast<double>(basinMaxDepth);
                out_basin_target[cell] = static_cast<float>(fillLevel - sea_level_km);
            }
        }

        stats.CellFrac = static_cast<double>(depressionCells) / static_cast<double>(std::max<size_t>(nCells, 1u));

        if (depressionCells == 0)
        {
            stats.HighestSurfaceKm = 0.0;
            stats.LowestSurfaceKm = 0.0;
        }

        return stats;
    }

    double SolveInitialSeaLevelForLandFraction(std::span<const float> thickness, double target_land_frac) noexcept
    {
        std::vector<double> elevs;
        elevs.reserve(thickness.size());

        for (const float tVal : thickness)
        {
            elevs.push_back(UnifiedElevationKm(tVal, static_cast<float>(k_OceanFloorKm), 0.0f, 0.0f, 0.0f));
        }

        std::ranges::sort(elevs);
        const size_t idx = std::min(
            elevs.size() - 1u,
            static_cast<size_t>(std::round((1.0 - target_land_frac) * static_cast<double>(elevs.size()))));
        return std::max(elevs[idx], -0.8);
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
        const double argand = std::max(options.Argand, 0.2);
        const double lcKm = std::sqrt(
            2.0 * kgOverA0 * k_LithosphereKm * k_LithosphereKm * k_LithosphereKm / (argand * k_ArgandU0));

        const double edotDecayW = std::exp(-scene.DtMy / options.EdotTauMy);
        const double damageHealDecayW = std::exp(-scene.DtMy / k_DamageHealTauMy);
        const double damageGainMy = k_DamageHealTauMy * (1.0 - damageHealDecayW);
        const double smoothK = (k_LwKm * k_LwKm) / (2.0 * static_cast<double>(smooth_sweeps));

        const double hMeters = k_ChannelHMaxKm * 1000.0;
        const double kappaPerS = (k_RhoCrustKgPerM3 * k_GravityMPerS2) * (hMeters * hMeters * hMeters)
            / (12.0 * k_ChannelMuPaS);
        const double kFull = kappaPerS * 1e-6 * k_SecondsPerMy * k_ElevPerT;
        const double channelKSub = (scene.DtMy / static_cast<double>(channel_substeps)) * kFull
            * std::max(options.ChannelScale, 0.0);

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
        u.ExWKm = static_cast<float>(options.ExWKm);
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
        u.TraitLog2Span = options.TraitsEnabled ? static_cast<float>(options.TraitLog2Span) : 0.0f;

        u.RuptureKm = static_cast<float>(k_T0Km / k_RuptureStretchFactor);
        u.MantleSourceCount = static_cast<uint32_t>(scene.MantleSourceRecords.size() / (k_MantleSourceStride * 4u));
        u.Flags = static_cast<uint32_t>(options.Palette);
        u.DamageHealDecayW = static_cast<float>(damageHealDecayW);
        u.DamageGainMy = static_cast<float>(damageGainMy);
        u.DamageW = static_cast<float>(options.RiftOnsetStrain);
        u.DamageMaxFactor = static_cast<float>(k_DamageMaxSoftFactor);
        u.RheologyN = static_cast<float>(options.RheologyN);
        // Cap effective local Argand number in thick crust (Ar_local = Ar_global / scale <= 3.0)
        u.RheologyThickFloor = static_cast<float>(std::clamp(argand / 3.0, 0.20, 1.0));
        u.CollisionStallKm = static_cast<float>(options.CollisionStallKm);
        u.ArcDepositRate = static_cast<float>(options.ArcDepositRate);

        double flexLambdaKm2 = 0.0;

        if (options.FlexureTeKm > 0.0)
        {
            const double teM = options.FlexureTeKm * 1000.0;
            const double rigidity = (k_FlexureYoungsModulusPa * teM * teM * teM)
                / (12.0 * (1.0 - k_FlexurePoisson * k_FlexurePoisson));
            const double restoring = k_RhoMantleKgPerM3 * k_GravityMPerS2;
            flexLambdaKm2 = std::sqrt(rigidity / restoring) * 1.0e-6;
        }

        u.FlexureLambdaKm2 = static_cast<float>(flexLambdaKm2);
        u.FlexureGain = static_cast<float>(options.FlexureGain);
        u.LipScale = static_cast<float>(options.LipScale);

        const int32_t markerTileCount = (mesh.Order >= 3u) ? (mesh.CellCount >> k_MarkerTileShift) : 0;
        const int32_t markerPoolTiles = (mesh.Order <= 7u)
            ? markerTileCount
            : std::max(64, (markerTileCount * 4) / 5);
        const int32_t markerMigrateCap = std::max(16384, mesh.CellCount / 2);
        u.MarkerPoolTiles = static_cast<uint32_t>(markerPoolTiles);
        u.MarkerMigrateCap = static_cast<uint32_t>(markerMigrateCap);
        u.DynamicTopoScale = static_cast<float>(options.DynamicTopoScale);
        u.HotspotScale = static_cast<float>(options.HotspotScale);
        u.EruptionOceanShare = static_cast<float>(options.EruptionOceanShare);
        u.EruptionLandScale = static_cast<float>(options.EruptionLandScale);

        if (options.ArcV2)
        {
            u.ArcSlabDepthKm = static_cast<float>(options.SlabDepthKm);
            u.ArcSlabDipDeg = static_cast<float>(options.SlabDipDeg);
            u.ArcBandWidthKm = static_cast<float>(options.ArcBandWidthKm);
        }
        else
        {
            u.ArcSlabDepthKm = 0.0f;
            u.ArcSlabDipDeg = 0.0f;
            u.ArcBandWidthKm = 0.0f;
        }

        u.ArcPad0 = 0.0f;
        u.ArcPad1 = 0.0f;
        u.ArcPad2 = 0.0f;

        u.ErosionKSub = static_cast<float>((scene.DtMy / static_cast<double>(channel_substeps)) * options.ErosionDKm2PerMy);
        u.ErosionHRefKm = static_cast<float>(k_ErosionHRefKm);
        u.ErosionWMax = static_cast<float>(k_ErosionWMax);
        u.ErosionSeaKm = static_cast<float>(k_ErosionSeaKm);
        u.ArcReturnRatio = static_cast<float>(options.ArcReturnRatio);

        // Freeboard relaxes as exp(-t / tau). Removing dT of crust lowers the surface by dT (rho_m - rho_c) / rho_m,
        // so one step removes (1 - exp(-dt / tau)) * rho_m / (rho_m - rho_c) km of crust per km of freeboard.
        u.DenudeFrac = (options.DenudeTauMy > 0.0)
            ? static_cast<float>(-std::expm1(-scene.DtMy / options.DenudeTauMy) * (3300.0 / (3300.0 - 2800.0)))
            : 0.0f;
        u.DenudeMarginShare = static_cast<float>(options.DenudeMarginShare);
        u.DenudeShelfKm = static_cast<float>(options.DenudeShelfKm);
        u.DenudeFloorKm = static_cast<float>(options.DenudeFloorKm);
        u.DenudeBasinShare = static_cast<float>(options.DenudeBasinShare);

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

    // Swiss turbulence (Giliam de Carpentier, "Scape: 3. Procedural extensions", 2012), the rule in the noise library's
    // NoiseRules.slang (Swiss, original warp, no falloff, hard clamp), on value noise with a central-difference
    // gradient. Ridged octaves; each octave samples at a position moved along the accumulated gradient, and the running
    // sum scales the amplitude, so crests branch and valleys stay smooth. Returns [-1, 1], crests high.
    double SwissTurbulence3D(Vec3d p, uint32_t seed, int32_t octaves) noexcept
    {
        constexpr double gain = 0.5;
        constexpr double warpStrength = 0.15;
        constexpr double lacunarity = 2.0;
        constexpr double h = 1e-3;

        double sum = 0.0;
        double range = 0.0;
        double amplitude = 1.0;
        double envelope = 1.0;
        Vec3d warpSum{ 0.0, 0.0, 0.0 };
        Vec3d offset{ 0.0, 0.0, 0.0 };

        for (int32_t o = 0; o < octaves; ++o)
        {
            const double freq = std::pow(lacunarity, static_cast<double>(o));
            const Vec3d q = Add3(Scale3(p, freq), offset);
            const uint32_t s = seed + static_cast<uint32_t>(o) * 97u;
            const auto noiseAt = [s](double x, double y, double z) noexcept
            {
                return 2.0 * ValueNoise3D(x, y, z, s) - 1.0;
            };
            const double n = noiseAt(q.X, q.Y, q.Z);
            const Vec3d grad
            {
                (noiseAt(q.X + h, q.Y, q.Z) - noiseAt(q.X - h, q.Y, q.Z)) / (2.0 * h),
                (noiseAt(q.X, q.Y + h, q.Z) - noiseAt(q.X, q.Y - h, q.Z)) / (2.0 * h),
                (noiseAt(q.X, q.Y, q.Z + h) - noiseAt(q.X, q.Y, q.Z - h)) / (2.0 * h),
            };

            sum += amplitude * (1.0 - std::abs(n));
            range += envelope;
            warpSum = Add3(warpSum, Scale3(grad, amplitude * -n));
            offset = Scale3(warpSum, warpStrength * freq * lacunarity);
            amplitude *= gain * std::clamp(sum, 0.0, 1.0);
            envelope *= gain;
        }

        return (range > 0.0) ? (2.0 * sum / range - 1.0) : 0.0;
    }

    void SeedNoiseContinents(const SphereMeshData& mesh,
                             uint32_t seed,
                             double land_fraction,
                             bool traits_enabled,
                             bool tectonic_v2,
                             double craton_interior_km,
                             int32_t terrane_count,
                             const TraitFieldSpec& trait_field,
                             SphereSceneData& scene)
    {
        const size_t nCells = static_cast<size_t>(mesh.CellCount);
        const uint32_t noiseSeed = static_cast<uint32_t>(MixSeed64(seed) & 0xffffffffu);
        std::vector<double> score(nCells, 0.0);
        std::vector<double> province(nCells, 0.0);
        const double provinceFreq = tectonic_v2 ? 5.5 : k_NoiseProvinceFreq;
        const double coastRampKm = tectonic_v2 ? 160.0 : k_NoiseCoastRampKm;
        const double initInteriorKm = tectonic_v2 ? craton_interior_km : k_T0Km;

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
            province[i] = Fbm3D(Scale3(w, provinceFreq), noiseSeed + 909u, k_NoiseProvinceOctaves);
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
            const double tVal = initInteriorKm * std::clamp(coastKm[i] / coastRampKm, 0.0, 1.0);
            scene.T0[i] = static_cast<float>(tVal);
            scene.Trait0[i] = 0.0f;

            if (tVal > 0.0)
            {
                landCells.push_back(static_cast<uint32_t>(i));
            }
        }

        if (traits_enabled && trait_field.Kind == TraitFieldKind::Cratons)
        {
            // Round cratons: one unwarped octave, stiff where it is above its middle, with soft edges. Belts: the zero
            // line of a warped two-octave field (ridged), weak, so long sinuous belts wrap around the cratons.
            const double beltFreq = trait_field.BeltFreq;
            const double beltWidth = std::max(trait_field.BeltWidth, 1e-4);

            for (const uint32_t i : landCells)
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

                const double craton = Fbm3D(Scale3(r, trait_field.CratonFreq), noiseSeed + 1111u, 1);
                const double cratonTrait = std::tanh(8.0 * (craton - 0.5));
                const double beltNoise = Fbm3D(Scale3(w, beltFreq), noiseSeed + 2222u, 2) - 0.5;
                const double belt = std::clamp(1.0 - std::abs(beltNoise) / beltWidth, 0.0, 1.0);
                const double trait = cratonTrait + (-0.95 - cratonTrait) * belt;
                scene.Trait0[i] = static_cast<float>(static_cast<double>(scene.T0[i]) * trait);
            }
        }
        else if (traits_enabled && trait_field.Kind == TraitFieldKind::Swiss && landCells.size() >= 2u)
        {
            // Round cratons as above. Weak belts: the highest SwissShare of the land by Swiss crest value, with a
            // soft edge in rank, so the share is exact whatever the noise distribution.
            std::vector<double> crest(nCells, 0.0);

            for (const uint32_t i : landCells)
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
                crest[i] = SwissTurbulence3D(Scale3(w, trait_field.BeltFreq), noiseSeed + 2222u, 4);
            }

            std::vector<uint32_t> byCrest = landCells;
            const auto crestLess = [&crest](uint32_t lhs, uint32_t rhs) noexcept
            {
                return crest[lhs] < crest[rhs];
            };
            std::sort(byCrest.begin(), byCrest.end(), crestLess);

            const double share = trait_field.SwissShare;
            const double softRank = 0.05;
            const double rankScale = 1.0 / static_cast<double>(byCrest.size() - 1u);

            for (size_t rank = 0u; rank < byCrest.size(); ++rank)
            {
                const uint32_t i = byCrest[rank];
                const double q = static_cast<double>(rank) * rankScale;
                const double x = std::clamp((q - (1.0 - share - softRank)) / (2.0 * softRank), 0.0, 1.0);
                const double belt = x * x * (3.0 - 2.0 * x);
                const double craton = Fbm3D(Scale3(mesh.CellDirs[i], trait_field.CratonFreq), noiseSeed + 1111u, 1);
                const double cratonTrait = std::tanh(8.0 * (craton - 0.5));
                const double trait = cratonTrait + (-0.95 - cratonTrait) * belt;
                scene.Trait0[i] = static_cast<float>(static_cast<double>(scene.T0[i]) * trait);
            }
        }
        else if (traits_enabled && trait_field.Kind == TraitFieldKind::Voronoi)
        {
            // Convex cratons: the cells of a spherical Voronoi diagram on noise-warped positions. Weak belts run along
            // the cell edges with a set half-width, so no belt is thinner than that and the belts form a connected
            // network (sutures between cratons). Each craton has its own stiffness; a few are weak mobile blocks.
            uint64_t vstate = MixSeed64(static_cast<uint64_t>(noiseSeed) ^ 0x766f726f6e6f69ull);
            const size_t seedCount = static_cast<size_t>(trait_field.VoronoiCount);
            std::vector<Vec3d> seeds(seedCount);
            std::vector<double> seedTrait(seedCount);
            constexpr double k_VoronoiMobileShare = 0.15;

            for (size_t s = 0u; s < seedCount; ++s)
            {
                seeds[s] = SeedDirection(vstate);
                const bool mobile = SeedUniform(vstate) < k_VoronoiMobileShare;
                seedTrait[s] = mobile ? (-0.35 + 0.2 * SeedUniform(vstate)) : (0.55 + 0.4 * SeedUniform(vstate));
            }

            for (const uint32_t i : landCells)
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
                double best = 4.0;
                double second = 4.0;
                size_t bestSeed = 0u;
                size_t secondSeed = 0u;

                for (size_t s = 0u; s < seedCount; ++s)
                {
                    const double angle = std::acos(std::clamp(Dot3(w, seeds[s]), -1.0, 1.0));

                    if (angle < best)
                    {
                        second = best;
                        secondSeed = bestSeed;
                        best = angle;
                        bestSeed = s;
                    }
                    else if (angle < second)
                    {
                        second = angle;
                        secondSeed = s;
                    }
                }

                // Each edge (seed pair) has its own belt: present or not, and its own width
                const uint64_t pairLo = static_cast<uint64_t>(std::min(bestSeed, secondSeed));
                const uint64_t pairHi = static_cast<uint64_t>(std::max(bestSeed, secondSeed));
                uint64_t edgeState = MixSeed64(vstate ^ (pairLo * 0x9e3779b97f4a7c15ull) ^ (pairHi << 32u));
                const bool hasBelt = SeedUniform(edgeState) < trait_field.VoronoiBeltShare;
                const double edgeWidth = std::exp2(trait_field.VoronoiBeltSpread * (2.0 * SeedUniform(edgeState) - 1.0));

                // Distance to the bisector between the two nearest seeds, about half the angle difference
                const double edgeKm = 0.5 * (second - best) * k_PlanetRadiusKm;
                const double widthJitter = 0.7 + 0.6 * Fbm3D(Scale3(w, trait_field.BeltFreq), noiseSeed + 2222u, 2);
                const double x = std::clamp(1.0 - edgeKm / (trait_field.VoronoiBeltKm * edgeWidth * widthJitter), 0.0, 1.0);
                const double belt = hasBelt ? x * x * (3.0 - 2.0 * x) : 0.0;
                const double cratonTrait = seedTrait[bestSeed];
                const double trait = cratonTrait + (-0.95 - cratonTrait) * belt;
                scene.Trait0[i] = static_cast<float>(static_cast<double>(scene.T0[i]) * trait);
            }
        }
        else if (traits_enabled && landCells.size() >= 2u)
        {
            const auto byProvince = [&province](uint32_t lhs, uint32_t rhs) noexcept
            {
                return province[lhs] < province[rhs];
            };
            std::sort(landCells.begin(), landCells.end(), byProvince);
            const double rankScale = 2.0 / static_cast<double>(landCells.size() - 1u);

            for (size_t rank = 0u; rank < landCells.size(); ++rank)
            {
                const uint32_t i = landCells[rank];
                const double linearTrait = static_cast<double>(rank) * rankScale - 1.0;
                // In tectonic_v2, sharpen into rigid craton cores (+0.9..+1) separated by narrow weak mobile belts (-0.8..-1).
                const double trait = tectonic_v2 ? std::tanh(2.8 * (linearTrait + 0.08)) : linearTrait;
                scene.Trait0[i] = static_cast<float>(static_cast<double>(scene.T0[i]) * trait);
            }
        }

        if (terrane_count <= 0)
        {
            return;
        }

        // Seed Siletzia-style buoyant oceanic plateaus (18-26 km thick, 180-280 km radius) in deep ocean basins.
        std::vector<double> oceanDistKm(nCells, std::numeric_limits<double>::infinity());
        std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<QueueEntry>> oceanFrontier;

        for (size_t i = 0u; i < nCells; ++i)
        {
            if (scene.T0[i] > 0.0f)
            {
                oceanDistKm[i] = 0.0;
                oceanFrontier.emplace(0.0, static_cast<uint32_t>(i));
            }
        }

        while (!oceanFrontier.empty())
        {
            const auto [dist, cell] = oceanFrontier.top();
            oceanFrontier.pop();

            if (dist > oceanDistKm[cell] || dist > 1400.0)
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

                if (next < oceanDistKm[nb])
                {
                    oceanDistKm[nb] = next;
                    oceanFrontier.emplace(next, nb);
                }
            }
        }

        std::vector<uint32_t> deepOcean;
        deepOcean.reserve(nCells / 4u);

        for (size_t i = 0u; i < nCells; ++i)
        {
            if (scene.T0[i] == 0.0f && oceanDistKm[i] >= 300.0)
            {
                deepOcean.push_back(static_cast<uint32_t>(i));
            }
        }

        if (deepOcean.empty())
        {
            for (size_t i = 0u; i < nCells; ++i)
            {
                if (scene.T0[i] == 0.0f && oceanDistKm[i] >= 180.0)
                {
                    deepOcean.push_back(static_cast<uint32_t>(i));
                }
            }
        }

        if (deepOcean.empty())
        {
            return;
        }

        uint64_t rng = MixSeed64(static_cast<uint64_t>(seed) ^ 0x511E721A9B3C4D5Eull);
        std::vector<Vec3d> centers;
        centers.reserve(static_cast<size_t>(terrane_count));

        for (int32_t attempt = 0; attempt < terrane_count * 64 && static_cast<int32_t>(centers.size()) < terrane_count; ++attempt)
        {
            const size_t pickIdx = static_cast<size_t>(MixSeed64(rng) % static_cast<uint64_t>(deepOcean.size()));
            rng = MixSeed64(rng);
            const Vec3d cand = mesh.CellDirs[deepOcean[pickIdx]];
            const double minSepKm = (attempt < terrane_count * 32) ? 950.0 : 600.0;
            bool tooClose = false;

            for (const Vec3d& prev : centers)
            {
                if (GeodesicKm(cand, prev) < minSepKm)
                {
                    tooClose = true;
                    break;
                }
            }

            if (!tooClose)
            {
                centers.push_back(cand);
            }
        }

        for (size_t k = 0u; k < centers.size(); ++k)
        {
            const Vec3d center = centers[k];
            const double tPeak = 27.0 + 7.0 * SeedUniform(rng);
            const double rKm = 320.0 + 180.0 * SeedUniform(rng);
            const double maxKm = rKm * 1.35;
            const uint32_t shapeSeed = noiseSeed + 1500u + static_cast<uint32_t>(k) * 37u;

            for (size_t i = 0u; i < nCells; ++i)
            {
                if (scene.T0[i] > 0.0f)
                {
                    continue;
                }

                const Vec3d r = mesh.CellDirs[i];
                const double d = GeodesicKm(r, center);

                if (d >= maxKm)
                {
                    continue;
                }

                const double warp = 0.82 + 0.36 * Fbm3D(Scale3(r, 12.0), shapeSeed, 2);
                const double u = (d * warp) / rKm;

                if (u >= 1.05)
                {
                    continue;
                }

                const double w = (u <= 0.55)
                    ? 1.0
                    : 0.5 * (1.0 + std::cos(std::numbers::pi * (u - 0.55) / 0.50));
                const double tVal = tPeak * w;

                if (tVal > 0.5)
                {
                    scene.T0[i] = static_cast<float>(tVal);
                    scene.Trait0[i] = traits_enabled ? static_cast<float>(tVal * 0.55) : 0.0f;
                    scene.Lip0[i] = static_cast<float>(tVal * 0.85);
                }
            }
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

    double SeedUniform(uint64_t& state) noexcept
    {
        state = MixSeed64(state);
        return static_cast<double>(state >> 11u) * (1.0 / 9007199254740992.0);
    }

    Vec3d SeedDirection(uint64_t& state) noexcept
    {
        const double z = 2.0 * SeedUniform(state) - 1.0;
        const double phi = 2.0 * std::numbers::pi * SeedUniform(state);
        const double rho = std::sqrt(std::max(0.0, 1.0 - z * z));
        return Vec3d{ rho * std::cos(phi), rho * std::sin(phi), z };
    }

    std::vector<MantleSourceSpec> BuildSupercontinentCycle(uint32_t seed,
                                                           double span_my,
                                                           CycleStyleKind cycle_style,
                                                           bool scheduled_rift)
    {
        if (cycle_style == CycleStyleKind::Cells)
        {
            return BuildConvectionCells(seed, span_my);
        }

        uint64_t state = MixSeed64(static_cast<uint64_t>(seed) ^ 0x6d616e746c65ull);
        Vec3d gather = SeedDirection(state);
        Vec3d along = Norm3(Cross3(gather, SeedDirection(state)));
        const bool tectonicV2 = cycle_style != CycleStyleKind::Legacy;
        const bool dispersed = cycle_style == CycleStyleKind::Dispersed;
        const bool ribbon = cycle_style == CycleStyleKind::Ribbon;
        const double assemblyMy = tectonicV2 ? 110.0 : k_CycleAssemblyMy;
        const double breakupMy = tectonicV2 ? 160.0 : k_CycleBreakupMy;
        const double fadeMy = tectonicV2 ? 45.0 : k_CycleFadeMy;
        const double sutureRadiusKm = tectonicV2 ? 450.0 : k_CycleSutureRadiusKm;
        const double sutureSpeed = dispersed ? 28.0 : (ribbon ? 34.0 : k_CycleSutureKmPerMy);
        const double breakupRadiusKm = tectonicV2 ? 420.0 : k_CycleBreakupRadiusKm;
        const double ringRadiusKm = ribbon ? 550.0 : (dispersed ? 450.0 : k_CycleRingRadiusKm);
        const double ringSpeed = ribbon ? 20.0 : (dispersed ? 15.0 : k_CycleRingKmPerMy);
        const int32_t hotspotCount = tectonicV2 ? k_CycleHotspotV2Count : k_CycleHotspotCount;
        const double halfFade = 0.5 * fadeMy;
        const double afterEnd = span_my + k_CycleSwitchRampMy;
        std::vector<MantleSourceSpec> sources;

        // One source switched on over [start - fade / 2, start + fade / 2] and off over [end - fade / 2, end + fade / 2].
        // The first cycle's assembly is fully on at t = 0.
        const auto addSource = [&](Vec3d start_dir, Vec3d end_dir, double radius_km, double speed_km_per_my,
                                   double swirl_km_per_my, double swell_km, double on_my, double off_my)
        {
            const bool fromStart = on_my <= 0.0;
            sources.push_back(MantleSourceSpec
            {
                .Start = start_dir,
                .End = end_dir,
                .RadiusKm = radius_km,
                .UpwellingKmPerMy = speed_km_per_my,
                .SwirlKmPerMy = swirl_km_per_my,
                .DepositKm3PerYr = 0.0,
                .DepositTrait = 0.0,
                .LipFactor = 0.0,
                .SwellKm = swell_km,
                .StartMy = fromStart ? -k_CycleSwitchRampMy : on_my - halfFade,
                .RampInMy = fromStart ? k_CycleSwitchRampMy : fadeMy,
                .EndMy = std::min(off_my + halfFade, afterEnd),
                .RampOutMy = (off_my + halfFade < afterEnd) ? fadeMy : k_CycleSwitchRampMy,
            });
        };

        const auto addLipTrap = [&](Vec3d center_dir, double radius_km, double thick_km, double start_my)
        {
            const double areaKm2 = std::numbers::pi * std::sqrt(std::numbers::pi) * radius_km * radius_km;
            const double volKm3PerYr = (thick_km / k_CycleLipV2DurationMy) * areaKm2 / k_YearsPerMy;
            sources.push_back(MantleSourceSpec
            {
                .Start = center_dir,
                .End = center_dir,
                .RadiusKm = radius_km,
                .UpwellingKmPerMy = 0.0,
                .SwirlKmPerMy = 0.0,
                .DepositKm3PerYr = volKm3PerYr,
                .DepositTrait = k_CycleLipV2Trait,
                .LipFactor = 1.0,
                .SwellKm = 1.30,
                .StartMy = start_my,
                .RampInMy = k_CycleLipV2RampMy,
                .EndMy = start_my + k_CycleLipV2DurationMy + k_CycleLipV2RampMy,
                .RampOutMy = k_CycleLipV2RampMy,
            });
        };

        const double halfArcRad = 0.5 * k_CycleSutureArcDeg * std::numbers::pi / 180.0;

        for (double cycleStart = 0.0; cycleStart < span_my; cycleStart += assemblyMy + breakupMy)
        {
            const Vec3d across = Cross3(gather, along);
            const Vec3d antipode = Scale3(gather, -1.0);
            const double swirlSign = (SeedUniform(state) < 0.5) ? -1.0 : 1.0;
            const double breakupStart = cycleStart + assemblyMy;
            const double breakupEnd = breakupStart + breakupMy;
            Vec3d secDir = gather;

            // Degree 1 (assembly): a downwelling arc where the continents gather, a broad upwelling at its antipode
            const Vec3d sutureStart = Add3(Scale3(gather, std::cos(halfArcRad)), Scale3(along, -std::sin(halfArcRad)));
            const Vec3d sutureEnd = Add3(Scale3(gather, std::cos(halfArcRad)), Scale3(along, std::sin(halfArcRad)));
            addSource(sutureStart, sutureEnd, sutureRadiusKm, -sutureSpeed,
                      swirlSign * k_CycleSutureSwirlKmPerMy, -1.05, cycleStart, breakupStart);

            if (tectonicV2)
            {
                // Secondary oblique convergence belt offset ~65 deg so multiple distinct orogens form instead of one lump
                const double secAngle = 2.0 * std::numbers::pi * SeedUniform(state);
                secDir = Norm3(Add3(Scale3(gather, 0.42),
                    Add3(Scale3(along, 0.91 * std::cos(secAngle)), Scale3(across, 0.91 * std::sin(secAngle)))));
                const Vec3d secTan = Norm3(Cross3(secDir, gather));
                const double secHalf = 0.35;
                const Vec3d secStart = Add3(Scale3(secDir, std::cos(secHalf)), Scale3(secTan, -std::sin(secHalf)));
                const Vec3d secEnd = Add3(Scale3(secDir, std::cos(secHalf)), Scale3(secTan, std::sin(secHalf)));
                addSource(secStart, secEnd, 400.0, -(dispersed ? 22.0 : 28.0), -swirlSign * 8.0, -0.85, cycleStart, breakupStart);

                // Mid-assembly continental flood basalt trap (Deccan / Siberian Traps scale)
                const Vec3d trapAsmDir = Norm3(Add3(Scale3(secDir, 0.85), Scale3(gather, 0.52)));
                addLipTrap(trapAsmDir, k_CycleLipV2TrapRadiusKm, k_CycleLipV2TrapThickKm, cycleStart + 0.45 * assemblyMy);
            }

            if (tectonicV2)
            {
                // Linear mid-ocean spreading ridge (~100 deg arc, 650 km half-width) at the antipode
                // instead of a 3000 km circular dome, so ocean basins form crisp linear ridges.
                const double halfFarRidgeRad = 0.87;
                const Vec3d farRidgeStart = Add3(Scale3(antipode, std::cos(halfFarRidgeRad)),
                                                 Scale3(across, -std::sin(halfFarRidgeRad)));
                const Vec3d farRidgeEnd = Add3(Scale3(antipode, std::cos(halfFarRidgeRad)),
                                               Scale3(across, std::sin(halfFarRidgeRad)));
                addSource(farRidgeStart, farRidgeEnd, 650.0, k_CycleFarUpwellingKmPerMy, 0.0, 0.75,
                          cycleStart, breakupStart);
            }
            else
            {
                addSource(antipode, antipode, k_CycleFarUpwellingRadiusKm, k_CycleFarUpwellingKmPerMy, 0.0, 0.75,
                          cycleStart, breakupStart);
            }

            if (breakupStart >= span_my)
            {
                break;
            }

            // Degree 2 (breakup): a rift upwelling across the supercontinent, an upwelling at its antipode, and
            // either localized opposing subduction arcs (dispersed) or a closed downwelling ring (legacy / ribbon).
            const double riftAngle = std::numbers::pi * SeedUniform(state);
            const Vec3d riftDir = Add3(Scale3(along, std::cos(riftAngle)), Scale3(across, std::sin(riftAngle)));
            const double halfRiftRad = 0.5 * k_CycleRiftArcDeg * std::numbers::pi / 180.0;
            const Vec3d riftStart = Add3(Scale3(gather, std::cos(halfRiftRad)), Scale3(riftDir, -std::sin(halfRiftRad)));
            const Vec3d riftEnd = Add3(Scale3(gather, std::cos(halfRiftRad)), Scale3(riftDir, std::sin(halfRiftRad)));
            if (scheduled_rift)
            {
                addSource(riftStart, riftEnd, breakupRadiusKm, k_CycleBreakupKmPerMy, 0.0, 1.35, breakupStart, breakupEnd);
            }

            if (tectonicV2)
            {
                const double halfFarRidgeRad = 0.87;
                const Vec3d farRidgeStart = Add3(Scale3(antipode, std::cos(halfFarRidgeRad)),
                                                 Scale3(riftDir, -std::sin(halfFarRidgeRad)));
                const Vec3d farRidgeEnd = Add3(Scale3(antipode, std::cos(halfFarRidgeRad)),
                                               Scale3(riftDir, std::sin(halfFarRidgeRad)));
                addSource(farRidgeStart, farRidgeEnd, 650.0, k_CycleFarUpwellingKmPerMy, 0.0, 0.75,
                          breakupStart, breakupEnd);
            }
            else
            {
                addSource(antipode, antipode, k_CycleFarUpwellingRadiusKm, k_CycleFarUpwellingKmPerMy, 0.0, 0.75,
                          breakupStart, breakupEnd);
            }

            if (dispersed)
            {
                // Two short localized subduction arcs (~60 deg each) instead of a 360-deg vice, so continents disperse
                const double baseAngle = riftAngle + 0.5 * std::numbers::pi;
                const double halfSubArc = 0.52;

                for (int32_t side = 0; side < 2; ++side)
                {
                    const double center = baseAngle + static_cast<double>(side) * std::numbers::pi;
                    const double a0 = center - halfSubArc;
                    const double a1 = center + halfSubArc;
                    const Vec3d arcStart = Add3(Scale3(along, std::cos(a0)), Scale3(across, std::sin(a0)));
                    const Vec3d arcEnd = Add3(Scale3(along, std::cos(a1)), Scale3(across, std::sin(a1)));
                    addSource(arcStart, arcEnd, ringRadiusKm, -ringSpeed, 0.0, -0.80, breakupStart, breakupEnd);
                }
            }
            else
            {
                for (int32_t arc = 0; arc < k_CycleRingArcs; ++arc)
                {
                    const double a0 = 2.0 * std::numbers::pi * static_cast<double>(arc) / static_cast<double>(k_CycleRingArcs);
                    const double a1 = 2.0 * std::numbers::pi * static_cast<double>(arc + 1) / static_cast<double>(k_CycleRingArcs);
                    const Vec3d ringStart = Add3(Scale3(along, std::cos(a0)), Scale3(across, std::sin(a0)));
                    const Vec3d ringEnd = Add3(Scale3(along, std::cos(a1)), Scale3(across, std::sin(a1)));
                    addSource(ringStart, ringEnd, ringRadiusKm, -ringSpeed, 0.0, -0.80, breakupStart, breakupEnd);
                }
            }

            // Breakup flood basalt over the gathering point (tectonicV2 uses flat-top layered basalt trap)
            if (tectonicV2)
            {
                if (scheduled_rift)
                {
                    addLipTrap(gather, k_CycleLipV2BreakupRadiusKm, k_CycleLipV2BreakupThickKm, breakupStart);
                }

                // Mid-dispersal rift-flank flood basalt (Columbia River / Parana-Etendeka style)
                const Vec3d trapDispDir = Norm3(Add3(Scale3(gather, std::cos(0.38)), Scale3(riftDir, std::sin(0.38))));
                addLipTrap(trapDispDir, k_CycleLipV2TrapRadiusKm, k_CycleLipV2TrapThickKm, breakupStart + 0.35 * breakupMy);
            }
            else
            {
                sources.push_back(MantleSourceSpec
                {
                    .Start = gather,
                    .End = gather,
                    .RadiusKm = k_CycleLipRadiusKm,
                    .UpwellingKmPerMy = 0.0,
                    .SwirlKmPerMy = 0.0,
                    .DepositKm3PerYr = k_CycleLipKm3PerYr,
                    .DepositTrait = 0.0,
                    .LipFactor = 0.0,
                    .SwellKm = 1.30,
                    .StartMy = breakupStart,
                    .RampInMy = k_CycleSwitchRampMy,
                    .EndMy = breakupStart + k_CycleLipDurationMy + k_CycleSwitchRampMy,
                    .RampOutMy = k_CycleSwitchRampMy,
                });
            }

            // Orthoversion: the next supercontinent gathers on the ring, 90 degrees from this one
            const double ringAngle = 2.0 * std::numbers::pi * SeedUniform(state);
            const Vec3d nextGather = Add3(Scale3(along, std::cos(ringAngle)), Scale3(across, std::sin(ringAngle)));
            along = Norm3(Cross3(nextGather, SeedDirection(state)));
            gather = nextGather;
        }

        for (int32_t h = 0; h < hotspotCount; ++h)
        {
            const Vec3d dir = SeedDirection(state);
            const Vec3d driftAxis = Norm3(Cross3(dir, SeedDirection(state)));
            const double driftSpeedKmPerMy = tectonicV2 ? (5.0 + 5.0 * SeedUniform(state)) : 0.0;
            const double pulsePeriodMy = tectonicV2 ? (22.0 + 10.0 * SeedUniform(state)) : 0.0;
            const double pulsePhaseMy = tectonicV2 ? (pulsePeriodMy * SeedUniform(state)) : 0.0;
            const double radiusKm = tectonicV2 ? k_CycleHotspotV2RadiusKm : k_CycleHotspotRadiusKm;
            const double fluxKm3PerYr = tectonicV2
                ? (k_CycleHotspotV2Km3PerYr * (0.75 + 0.50 * SeedUniform(state)))
                : k_CycleHotspotKm3PerYr;

            sources.push_back(MantleSourceSpec
            {
                .Start = dir,
                .End = dir,
                .RadiusKm = radiusKm,
                .UpwellingKmPerMy = 0.0,
                .SwirlKmPerMy = 0.0,
                .DepositKm3PerYr = fluxKm3PerYr,
                .DepositTrait = 0.0,
                .LipFactor = 0.0,
                .SwellKm = 0.95,
                .DriftAxis = driftAxis,
                .DriftRadPerMy = driftSpeedKmPerMy / k_PlanetRadiusKm,
                .PulsePeriodMy = pulsePeriodMy,
                .PulsePhaseMy = pulsePhaseMy,
                .StartMy = -k_CycleSwitchRampMy,
                .RampInMy = k_CycleSwitchRampMy,
                .EndMy = afterEnd,
                .RampOutMy = k_CycleSwitchRampMy,
            });
        }

        return sources;
    }

    std::vector<MantleSourceSpec> BuildConvectionCells(uint32_t seed, double span_my)
    {
        uint64_t state = MixSeed64(static_cast<uint64_t>(seed) ^ 0x63656c6c7331ull);
        constexpr int32_t k_CellCount = 6;
        constexpr int32_t k_BisectorSamples = 128;
        constexpr int32_t k_MaxActiveEdgesPerWave = 7;
        constexpr double k_WaveMy = 210.0;
        constexpr double k_FadeMy = 45.0;
        constexpr double k_HalfFade = 0.5 * k_FadeMy;
        constexpr double k_JitterRad = 15.0 * std::numbers::pi / 180.0;
        constexpr double k_MinEdgeRad = 26.0 * std::numbers::pi / 180.0;
        constexpr double k_MaxPolarZ = 0.82; // ~55 deg latitude cap to avoid polar continent crowding
        constexpr double k_GoldenAngle = 2.39996322972865332;
        const double afterEnd = span_my + k_CycleSwitchRampMy;
        std::vector<MantleSourceSpec> sources;

        const auto addSource = [&](Vec3d start_dir, Vec3d end_dir, double radius_km, double speed_km_per_my,
                                   double swirl_km_per_my, double swell_km, double on_my, double off_my)
        {
            const bool fromStart = on_my <= 0.0;
            sources.push_back(MantleSourceSpec
            {
                .Start = start_dir,
                .End = end_dir,
                .RadiusKm = radius_km,
                .UpwellingKmPerMy = speed_km_per_my,
                .SwirlKmPerMy = swirl_km_per_my,
                .DepositKm3PerYr = 0.0,
                .DepositTrait = 0.0,
                .LipFactor = 0.0,
                .SwellKm = swell_km,
                .StartMy = fromStart ? -k_CycleSwitchRampMy : on_my - k_HalfFade,
                .RampInMy = fromStart ? k_CycleSwitchRampMy : k_FadeMy,
                .EndMy = std::min(off_my + k_HalfFade, afterEnd),
                .RampOutMy = (off_my + k_HalfFade < afterEnd) ? k_FadeMy : k_CycleSwitchRampMy,
            });
        };

        const auto addLipTrap = [&](Vec3d center_dir, double radius_km, double thick_km, double start_my)
        {
            const double areaKm2 = std::numbers::pi * std::sqrt(std::numbers::pi) * radius_km * radius_km;
            const double volKm3PerYr = (thick_km / k_CycleLipV2DurationMy) * areaKm2 / k_YearsPerMy;
            sources.push_back(MantleSourceSpec
            {
                .Start = center_dir,
                .End = center_dir,
                .RadiusKm = radius_km,
                .UpwellingKmPerMy = 0.0,
                .SwirlKmPerMy = 0.0,
                .DepositKm3PerYr = volKm3PerYr,
                .DepositTrait = k_CycleLipV2Trait,
                .LipFactor = 1.0,
                .SwellKm = 1.30,
                .StartMy = start_my,
                .RampInMy = k_CycleLipV2RampMy,
                .EndMy = start_my + k_CycleLipV2DurationMy + k_CycleLipV2RampMy,
                .RampOutMy = k_CycleLipV2RampMy,
            });
        };

        struct VoronoiEdge
        {
            Vec3d Start;
            Vec3d End;
            double Key;
        };

        for (double waveStart = 0.0; waveStart < span_my; waveStart += k_WaveMy)
        {
            const double waveEnd = waveStart + k_WaveMy;
            const bool firstWave = waveStart <= 0.0;

            // Random 3D rotation for a jittered Fibonacci lattice of K upwelling cell centers
            const Vec3d rotZ = SeedDirection(state);
            const Vec3d rotX = Norm3(Cross3(rotZ, SeedDirection(state)));
            const Vec3d rotY = Cross3(rotZ, rotX);
            std::array<Vec3d, k_CellCount> centers{};

            for (int32_t i = 0; i < k_CellCount; ++i)
            {
                const double zLocal = 1.0 - 2.0 * (static_cast<double>(i) + 0.5) / static_cast<double>(k_CellCount);
                const double rLocal = std::sqrt(std::max(0.0, 1.0 - zLocal * zLocal));
                const double phiLocal = k_GoldenAngle * static_cast<double>(i);
                const Vec3d base = Norm3(Add3(Add3(Scale3(rotX, rLocal * std::cos(phiLocal)),
                                                   Scale3(rotY, rLocal * std::sin(phiLocal))),
                                              Scale3(rotZ, zLocal)));
                const Vec3d jitterDir = Norm3(Cross3(base, SeedDirection(state)));
                const double jitterAng = k_JitterRad * SeedUniform(state);
                centers[static_cast<size_t>(i)] = Norm3(Add3(Scale3(base, std::cos(jitterAng)),
                                                             Scale3(jitterDir, std::sin(jitterAng))));
            }

            // Upwelling spreading ridges across cell interiors (balanced speed against downwelling belts)
            for (int32_t i = 0; i < k_CellCount; ++i)
            {
                const Vec3d c = centers[static_cast<size_t>(i)];
                const Vec3d tanDir = Norm3(Cross3(c, SeedDirection(state)));
                const double halfArc = (22.0 + 8.0 * SeedUniform(state)) * std::numbers::pi / 180.0;
                const Vec3d rStart = Add3(Scale3(c, std::cos(halfArc)), Scale3(tanDir, -std::sin(halfArc)));
                const Vec3d rEnd = Add3(Scale3(c, std::cos(halfArc)), Scale3(tanDir, std::sin(halfArc)));
                const double speed = 22.0 + 6.0 * SeedUniform(state);
                const double onMy = firstWave ? 0.0 : std::max(0.0, waveStart + (2.0 * SeedUniform(state) - 1.0) * 35.0);
                const double offMy = waveEnd + (2.0 * SeedUniform(state) - 1.0) * 35.0;
                addSource(rStart, rEnd, 550.0, speed, 0.0, 0.75, onMy, offMy);
            }

            // Exact spherical Voronoi edges between neighboring cells -> downwelling convergence belts
            std::vector<VoronoiEdge> candidateEdges;
            candidateEdges.reserve(15u);

            for (int32_t i = 0; i < k_CellCount; ++i)
            {
                for (int32_t j = i + 1; j < k_CellCount; ++j)
                {
                    const Vec3d ci = centers[static_cast<size_t>(i)];
                    const Vec3d cj = centers[static_cast<size_t>(j)];
                    const Vec3d diff = Vec3d{ cj.X - ci.X, cj.Y - ci.Y, cj.Z - ci.Z };
                    const double diffLen = std::sqrt(Dot3(diff, diff));

                    if (diffLen < 1e-6)
                    {
                        continue;
                    }

                    const Vec3d normal = Scale3(diff, 1.0 / diffLen);
                    const Vec3d ref = (std::abs(normal.Z) < 0.8) ? Vec3d{ 0.0, 0.0, 1.0 } : Vec3d{ 1.0, 0.0, 0.0 };
                    const Vec3d u = Norm3(Cross3(normal, ref));
                    const Vec3d v = Cross3(normal, u);
                    std::array<bool, k_BisectorSamples> active{};
                    int32_t activeCount = 0;

                    for (int32_t s = 0; s < k_BisectorSamples; ++s)
                    {
                        const double theta = 2.0 * std::numbers::pi * static_cast<double>(s) / static_cast<double>(k_BisectorSamples);
                        const Vec3d p = Add3(Scale3(u, std::cos(theta)), Scale3(v, std::sin(theta)));
                        const double dotPair = Dot3(p, ci);
                        bool closest = true;

                        for (int32_t k = 0; k < k_CellCount; ++k)
                        {
                            if (k == i || k == j)
                            {
                                continue;
                            }

                            if (Dot3(p, centers[static_cast<size_t>(k)]) > dotPair + 1e-9)
                            {
                                closest = false;
                                break;
                            }
                        }

                        active[static_cast<size_t>(s)] = closest;

                        if (closest)
                        {
                            ++activeCount;
                        }
                    }

                    if (activeCount <= 0 || activeCount >= k_BisectorSamples)
                    {
                        continue;
                    }

                    int32_t startIdx = -1;

                    for (int32_t s = 0; s < k_BisectorSamples; ++s)
                    {
                        const int32_t prev = (s + k_BisectorSamples - 1) % k_BisectorSamples;

                        if (active[static_cast<size_t>(s)] && !active[static_cast<size_t>(prev)])
                        {
                            startIdx = s;
                            break;
                        }
                    }

                    if (startIdx < 0)
                    {
                        continue;
                    }

                    const double fullArcRad = 2.0 * std::numbers::pi * static_cast<double>(activeCount) / static_cast<double>(k_BisectorSamples);

                    if (fullArcRad < k_MinEdgeRad)
                    {
                        continue;
                    }

                    const double stepRad = 2.0 * std::numbers::pi / static_cast<double>(k_BisectorSamples);
                    const double trim = 0.10 * static_cast<double>(activeCount);
                    const double a0 = stepRad * (static_cast<double>(startIdx) + trim);
                    const double a1 = stepRad * (static_cast<double>(startIdx) + static_cast<double>(activeCount) - trim);
                    const double aMid = 0.5 * (a0 + a1);
                    const Vec3d mid = Add3(Scale3(u, std::cos(aMid)), Scale3(v, std::sin(aMid)));

                    if (std::abs(mid.Z) > k_MaxPolarZ)
                    {
                        continue;
                    }

                    candidateEdges.push_back(VoronoiEdge
                    {
                        .Start = Add3(Scale3(u, std::cos(a0)), Scale3(v, std::sin(a0))),
                        .End = Add3(Scale3(u, std::cos(a1)), Scale3(v, std::sin(a1))),
                        .Key = SeedUniform(state),
                    });
                }
            }

            std::ranges::sort(candidateEdges, {}, &VoronoiEdge::Key);

            const int32_t activeEdgeCount = std::min(k_MaxActiveEdgesPerWave, static_cast<int32_t>(candidateEdges.size()));

            for (int32_t e = 0; e < activeEdgeCount; ++e)
            {
                const VoronoiEdge& edge = candidateEdges[static_cast<size_t>(e)];
                const double speed = 22.0 + 6.0 * SeedUniform(state);
                const double swirlSign = (SeedUniform(state) < 0.5) ? -1.0 : 1.0;
                const double swirl = swirlSign * (5.0 + 5.0 * SeedUniform(state));
                const double onMy = firstWave ? 0.0 : std::max(0.0, waveStart + (2.0 * SeedUniform(state) - 1.0) * 35.0);
                const double offMy = waveEnd + (2.0 * SeedUniform(state) - 1.0) * 35.0;
                addSource(edge.Start, edge.End, 420.0, -speed, swirl, -0.85, onMy, offMy);
            }

            // Two staggered flood-basalt traps per wave
            for (int32_t t = 0; t < 2; ++t)
            {
                const int32_t cellIdx = static_cast<int32_t>(SeedUniform(state) * static_cast<double>(k_CellCount)) % k_CellCount;
                const double trapTime = waveStart + (0.25 + 0.55 * static_cast<double>(t)) * k_WaveMy;

                if (trapTime < span_my)
                {
                    addLipTrap(centers[static_cast<size_t>(cellIdx)], k_CycleLipV2TrapRadiusKm, k_CycleLipV2TrapThickKm, trapTime);
                }
            }
        }

        for (int32_t h = 0; h < k_CycleHotspotV2Count; ++h)
        {
            const Vec3d dir = SeedDirection(state);
            const Vec3d driftAxis = Norm3(Cross3(dir, SeedDirection(state)));
            const double driftSpeedKmPerMy = 5.0 + 5.0 * SeedUniform(state);
            const double pulsePeriodMy = 22.0 + 10.0 * SeedUniform(state);
            const double pulsePhaseMy = pulsePeriodMy * SeedUniform(state);
            const double fluxKm3PerYr = k_CycleHotspotV2Km3PerYr * (0.75 + 0.50 * SeedUniform(state));

            sources.push_back(MantleSourceSpec
            {
                .Start = dir,
                .End = dir,
                .RadiusKm = k_CycleHotspotV2RadiusKm,
                .UpwellingKmPerMy = 0.0,
                .SwirlKmPerMy = 0.0,
                .DepositKm3PerYr = fluxKm3PerYr,
                .DepositTrait = 0.0,
                .LipFactor = 0.0,
                .SwellKm = 0.95,
                .DriftAxis = driftAxis,
                .DriftRadPerMy = driftSpeedKmPerMy / k_PlanetRadiusKm,
                .PulsePeriodMy = pulsePeriodMy,
                .PulsePhaseMy = pulsePhaseMy,
                .StartMy = -k_CycleSwitchRampMy,
                .RampInMy = k_CycleSwitchRampMy,
                .EndMy = afterEnd,
                .RampOutMy = k_CycleSwitchRampMy,
            });
        }

        return sources;
    }

    std::vector<MantleSourceSpec> SegmentDriveArcs(const std::vector<MantleSourceSpec>& sources, uint32_t seed,
                                                   const DriveShapeSpec& shape)
    {
        uint64_t state = MixSeed64(static_cast<uint64_t>(seed) ^ 0x7365676d656e74ull);
        const double segmentRad = shape.SegmentDeg * std::numbers::pi / 180.0;
        constexpr double k_MaxGapFrac = 0.08;
        std::vector<MantleSourceSpec> out;
        out.reserve(sources.size() * 4u);

        for (const MantleSourceSpec& src : sources)
        {
            const Vec3d a = Norm3(src.Start);
            const Vec3d b = Norm3(src.End);
            const double arcRad = std::acos(std::clamp(Dot3(a, b), -1.0, 1.0));
            const bool driveArc = (src.UpwellingKmPerMy != 0.0) && (src.DepositKm3PerYr == 0.0)
                && (arcRad > 0.75 * segmentRad);

            if (!driveArc)
            {
                out.push_back(src);
                continue;
            }

            // The arc's scale (speed per unit of the summed kernel) stays the same for each segment, so the segments
            // together give about the arc's field, times their own strength factor.
            const MantleArc whole = MakeMantleArc(src);
            const double wholeToward = MaxProfileSpeed(whole, false);
            const double wholeAround = MaxProfileSpeed(whole, true);
            const Vec3d axis = Norm3(Cross3(a, b));
            const double phase1 = 2.0 * std::numbers::pi * SeedUniform(state);
            const double phase2 = 2.0 * std::numbers::pi * SeedUniform(state);
            const int32_t count = std::max(2, static_cast<int32_t>(std::lround(arcRad / segmentRad)));

            const auto pointAt = [&](double t) noexcept -> Vec3d
            {
                const double angle = arcRad * t;
                const Vec3d onArc = Add3(Scale3(a, std::cos(angle)), Scale3(Cross3(axis, a), std::sin(angle)));
                const double wave = 0.6 * std::sin(std::numbers::pi * t + phase1)
                    + 0.4 * std::sin(2.0 * std::numbers::pi * 1.3 * t + phase2);
                return Norm3(Add3(onArc, Scale3(axis, shape.Bend * arcRad * wave)));
            };

            for (int32_t j = 0; j < count; ++j)
            {
                const double t0 = (static_cast<double>(j) + k_MaxGapFrac * SeedUniform(state)) / static_cast<double>(count);
                const double t1 = (static_cast<double>(j + 1) - k_MaxGapFrac * SeedUniform(state)) / static_cast<double>(count);
                const double strength = 1.0 + shape.StrengthJitter * (2.0 * SeedUniform(state) - 1.0);
                MantleSourceSpec seg = src;
                seg.Start = pointAt(t0);
                seg.End = pointAt(t1);

                const MantleArc part = MakeMantleArc(seg);
                seg.UpwellingKmPerMy = src.UpwellingKmPerMy * strength * MaxProfileSpeed(part, false) / wholeToward;
                seg.SwirlKmPerMy = (src.SwirlKmPerMy != 0.0)
                    ? src.SwirlKmPerMy * strength * MaxProfileSpeed(part, true) / wholeAround
                    : 0.0;
                // The swell kernel is wider than a segment, so the segments share the arc's swell instead of stacking it
                seg.SwellKm = src.SwellKm * strength / static_cast<double>(count);

                // Sources that are on from t = 0 keep their start; the others switch on and off at their own times
                if (src.StartMy > 0.0)
                {
                    seg.StartMy = src.StartMy + shape.TimeJitter * src.RampInMy * (2.0 * SeedUniform(state) - 1.0);
                }

                seg.EndMy = src.EndMy + shape.TimeJitter * src.RampOutMy * (2.0 * SeedUniform(state) - 1.0);
                out.push_back(seg);
            }
        }

        return out;
    }

    std::vector<MantleSourceSpec> BuildPulsedPlume(Vec3d dir, double sigma_km, double peak_rate_km_per_my,
                                                   double period_my, double on_my, double span_my)
    {
        // The deposit of a Gaussian plume integrates to peak * 2 pi sigma^2 per My
        const double volumeKm3PerYr = peak_rate_km_per_my * 2.0 * std::numbers::pi * sigma_km * sigma_km / k_YearsPerMy;
        std::vector<MantleSourceSpec> pulses;

        for (double startMy = 0.0; startMy < span_my; startMy += period_my)
        {
            pulses.push_back(MantleSourceSpec
            {
                .Start = dir,
                .End = dir,
                .RadiusKm = sigma_km,
                .UpwellingKmPerMy = 0.0,
                .SwirlKmPerMy = 0.0,
                .DepositKm3PerYr = volumeKm3PerYr,
                .DepositTrait = 0.0,
                .LipFactor = 0.0,
                .SwellKm = 0.95,
                .StartMy = startMy,
                .RampInMy = k_CycleSwitchRampMy,
                .EndMy = startMy + on_my,
                .RampOutMy = k_CycleSwitchRampMy,
            });
        }

        return pulses;
    }

    MantleArc MakeMantleArc(const MantleSourceSpec& spec) noexcept
    {
        const Vec3d first = Norm3(spec.Start);
        const Vec3d last = Norm3(spec.End);
        const double radiusRad = spec.RadiusKm / k_PlanetRadiusKm;
        const double arcRad = std::acos(std::clamp(Dot3(first, last), -1.0, 1.0));
        const double spacingRad = k_MantleArcSpacingPerRadius * radiusRad;

        MantleArc arc
        {
            .First = first,
            .Axis = Vec3d{ 0.0, 0.0, 1.0 },
            .StepRad = 0.0,
            .Count = 1,
            .Eps = 1.0 - std::cos(radiusRad),
        };

        if (arcRad < spacingRad)
        {
            return arc;
        }

        arc.Axis = Norm3(Cross3(first, last));
        arc.Count = static_cast<int32_t>(std::ceil(arcRad / spacingRad)) + 1;
        arc.StepRad = arcRad / static_cast<double>(arc.Count - 1);
        return arc;
    }

    void MantleBasis(Vec3d r, const MantleArc& arc, Vec3d& out_toward, Vec3d& out_around) noexcept
    {
        out_toward = Vec3d{ 0.0, 0.0, 0.0 };
        out_around = Vec3d{ 0.0, 0.0, 0.0 };

        for (int32_t k = 0; k < arc.Count; ++k)
        {
            const double angle = arc.StepRad * static_cast<double>(k);
            const Vec3d p = Add3(Scale3(arc.First, std::cos(angle)), Scale3(Cross3(arc.Axis, arc.First), std::sin(angle)));
            const double cosGamma = Dot3(r, p);
            const double invDenom = 1.0 / (1.0 - cosGamma + arc.Eps);
            out_toward = Add3(out_toward, Scale3(Add3(p, Scale3(r, -cosGamma)), invDenom));
            out_around = Add3(out_around, Scale3(Cross3(p, r), invDenom));
        }
    }

    double MaxProfileSpeed(const MantleArc& arc, bool around) noexcept
    {
        // The peak lies on the great circle through the arc's midpoint, normal to the arc (any great circle for a point)
        const double midAngle = 0.5 * arc.StepRad * static_cast<double>(arc.Count - 1);
        const Vec3d mid = Add3(Scale3(arc.First, std::cos(midAngle)), Scale3(Cross3(arc.Axis, arc.First), std::sin(midAngle)));
        const Vec3d reference = (std::abs(mid.Z) < 0.5) ? Vec3d{ 0.0, 0.0, 1.0 } : Vec3d{ 1.0, 0.0, 0.0 };
        const Vec3d normal = (arc.Count > 1) ? arc.Axis : Norm3(Cross3(mid, reference));
        double best = 0.0;

        for (int32_t s = 1; s < k_MantleProfileSamples; ++s)
        {
            const double gamma = std::numbers::pi * static_cast<double>(s) / static_cast<double>(k_MantleProfileSamples);
            const Vec3d r = Add3(Scale3(mid, std::cos(gamma)), Scale3(normal, std::sin(gamma)));
            Vec3d toward{};
            Vec3d aroundVec{};
            MantleBasis(r, arc, toward, aroundVec);
            best = std::max(best, Len3(around ? aroundVec : toward));
        }

        return best;
    }

    void PackMantleSources(SphereSceneData& scene)
    {
        PackMantleSourceRecords(scene.MantleSources, scene.MantleSourceReserve, scene.MantleSourceRecords);
    }
    }

    double MantleLinePeakKernel(double radius_km, double length_km)
    {
        const double angle = length_km / k_PlanetRadiusKm;
        MantleSourceSpec line{};
        line.Start = Vec3d{ 1.0, 0.0, 0.0 };
        line.End = Vec3d{ std::cos(angle), std::sin(angle), 0.0 };
        line.RadiusKm = radius_km;
        return MaxProfileSpeed(MakeMantleArc(line), false);
    }

    void PackMantleSourceRecords(std::span<const MantleSourceSpec> sources, int32_t reserve, std::vector<float>& out_records)
    {
        const size_t slots = std::max<size_t>(sources.size() + static_cast<size_t>(std::max(reserve, 0)), 1u);
        out_records.assign(slots * k_MantleSourceStride * 4u, 0.0f);

        for (size_t s = 0; s < sources.size(); ++s)
        {
            const MantleSourceSpec& spec = sources[s];
            const MantleArc arc = MakeMantleArc(spec);
            const double upScale = (spec.UpwellingKmPerMy != 0.0) ? spec.UpwellingKmPerMy / MaxProfileSpeed(arc, false) : 0.0;
            const double swirlScale = (spec.SwirlKmPerMy != 0.0) ? spec.SwirlKmPerMy / MaxProfileSpeed(arc, true) : 0.0;

            // Gaussian integrates to 2 pi sigma^2; flat-top super-Gaussian exp(-(r^2 / (2 sigma^2))^2) to pi sqrt(pi) sigma^2
            const double sigmaKm = spec.RadiusKm;
            const double footprintAreaKm2 = (spec.LipFactor > 0.0)
                ? (std::numbers::pi * std::sqrt(std::numbers::pi) * sigmaKm * sigmaKm)
                : (2.0 * std::numbers::pi * sigmaKm * sigmaKm);
            const double depositPeak = spec.DepositKm3PerYr * k_YearsPerMy
                / (footprintAreaKm2 * static_cast<double>(arc.Count));
            const double invTwoSigmaSq = (k_PlanetRadiusKm * k_PlanetRadiusKm) / (2.0 * sigmaKm * sigmaKm);
            const double mapSign = (spec.UpwellingKmPerMy < 0.0) ? -1.0 : 1.0;

            const Vec3d packedAxis = (arc.Count == 1 && spec.DriftRadPerMy != 0.0) ? Norm3(spec.DriftAxis) : arc.Axis;
            const double packedAxisW = (arc.Count == 1 && spec.DriftRadPerMy != 0.0) ? spec.DriftRadPerMy : arc.StepRad;

            const std::array<double, k_MantleSourceStride * 4u> record
            {
                arc.First.X, arc.First.Y, arc.First.Z, static_cast<double>(arc.Count),
                packedAxis.X, packedAxis.Y, packedAxis.Z, packedAxisW,
                arc.Eps, upScale, swirlScale, 1.0 / arc.Eps,
                depositPeak, spec.DepositTrait, invTwoSigmaSq, mapSign,
                spec.StartMy, spec.RampInMy, spec.EndMy, spec.RampOutMy,
                spec.LipFactor, spec.SwellKm, spec.PulsePeriodMy, spec.PulsePhaseMy,
            };
            const size_t base = s * k_MantleSourceStride * 4u;

            for (size_t f = 0; f < record.size(); ++f)
            {
                out_records[base + f] = static_cast<float>(record[f]);
            }
        }
    }

    namespace
    {

    double EvaluatePeakDrive(const SphereMeshData& mesh, const SphereSceneData& scene, double span_my)
    {
        using math::DoubleVector;
        using math::DoubleVector3x4;

        // The drive is affine in time between breakpoints, so its largest speed is at a breakpoint. One cell per
        // order-6 cell (nested HEALPix: the first child) is fine enough for sources wider than 100 km.
        const uint32_t sampleOrder = std::min<uint32_t>(mesh.Order, 6u);
        const size_t stride = size_t{ 1 } << (2u * (mesh.Order - sampleOrder));
        const size_t sourceCount = scene.MantleSources.size();
        // 12 * 4^order samples: always whole groups of four, so there is no tail
        const size_t blockCount = static_cast<size_t>(mesh.CellCount) / stride / 4u;
        std::vector<DoubleVector3x4> dirs(blockCount);
        std::vector<DoubleVector3x4> driveA(blockCount);
        std::vector<DoubleVector3x4> driveStep(blockCount);

        for (size_t block = 0; block < blockCount; ++block)
        {
            std::array<math::Double4, 3> dir;
            std::array<math::Double4, 3> from;
            std::array<math::Double4, 3> step;

            for (size_t lane = 0; lane < 4u; ++lane)
            {
                const size_t i = (block * 4u + lane) * stride;
                const Vec3d r = mesh.CellDirs[i];
                dir[0][lane] = r.X;
                dir[1][lane] = r.Y;
                dir[2][lane] = r.Z;

                for (size_t axis = 0; axis < 3u; ++axis)
                {
                    from[axis][lane] = scene.DriveA[i * 4u + axis];
                    step[axis][lane] = scene.DriveB[i * 4u + axis] - scene.DriveA[i * 4u + axis];
                }
            }

            dirs[block] =
            {
                DoubleVector::Load(dir[0]), DoubleVector::Load(dir[1]), DoubleVector::Load(dir[2])
            };
            driveA[block] =
            {
                DoubleVector::Load(from[0]), DoubleVector::Load(from[1]), DoubleVector::Load(from[2])
            };
            driveStep[block] =
            {
                DoubleVector::Load(step[0]), DoubleVector::Load(step[1]), DoubleVector::Load(step[2])
            };
        }

        std::vector<size_t> drivingSources;

        for (size_t s = 0; s < sourceCount; ++s)
        {
            const size_t base = s * k_MantleSourceStride * 4u;

            if (scene.MantleSourceRecords[base + 9u] != 0.0f || scene.MantleSourceRecords[base + 10u] != 0.0f)
            {
                drivingSources.push_back(s);
            }
        }

        const size_t drivingCount = drivingSources.size();
        std::vector<DoubleVector3x4> basis(blockCount * drivingCount);
        std::vector<DoubleVector3x4> arcPoints;

        for (size_t slot = 0; slot < drivingCount; ++slot)
        {
            const size_t base = drivingSources[slot] * k_MantleSourceStride * 4u;
            const double upScale = scene.MantleSourceRecords[base + 9u];
            const double swirlScale = scene.MantleSourceRecords[base + 10u];
            const MantleArc arc = MakeMantleArc(scene.MantleSources[drivingSources[slot]]);
            const DoubleVector eps{ arc.Eps };
            arcPoints.clear();

            // The sum of MantleBasis, four cells at a time: the arc points do not depend on the cell
            for (int32_t k = 0; k < arc.Count; ++k)
            {
                const double angle = arc.StepRad * static_cast<double>(k);
                const Vec3d along = Scale3(arc.First, std::cos(angle));
                const Vec3d p = Add3(along, Scale3(Cross3(arc.Axis, arc.First), std::sin(angle)));
                arcPoints.push_back({ DoubleVector{ p.X }, DoubleVector{ p.Y }, DoubleVector{ p.Z } });
            }

            for (size_t block = 0; block < blockCount; ++block)
            {
                const DoubleVector3x4 r = dirs[block];
                DoubleVector3x4 toward{ DoubleVector::Zero(), DoubleVector::Zero(), DoubleVector::Zero() };
                DoubleVector3x4 around = toward;

                for (const DoubleVector3x4& p : arcPoints)
                {
                    const DoubleVector cosGamma = Dot3x4(r, p);
                    const DoubleVector one{ 1.0 };
                    const DoubleVector invDenom = one / (one - cosGamma + eps);
                    toward = toward + (p + r * -cosGamma) * invDenom;
                    around = around + p.Cross(r) * invDenom;
                }

                basis[block * drivingCount + slot] = toward * -upScale + around * swirlScale;
            }
        }

        std::vector<double> times{ 0.0, span_my, scene.DriveBlendStartMy, scene.DriveBlendEndMy };

        for (const MantleSourceSpec& spec : scene.MantleSources)
        {
            times.insert(times.end(), { spec.StartMy, spec.StartMy + spec.RampInMy, spec.EndMy - spec.RampOutMy, spec.EndMy });
        }

        std::vector<double> evaluatedTimes;
        std::vector<size_t> termSlots;
        std::vector<DoubleVector> termEnvelopes;
        std::vector<DoubleVector> blends;
        std::vector<size_t> termEnds;
        DoubleVector peak = DoubleVector::Zero();

        for (const double rawTime : times)
        {
            const double t = std::clamp(rawTime, 0.0, span_my);

            // Many sources share their times, and the result is a maximum
            if (std::ranges::find(evaluatedTimes, t) != evaluatedTimes.end())
            {
                continue;
            }

            evaluatedTimes.push_back(t);
            const double alpha = (scene.DriveBlendEndMy > scene.DriveBlendStartMy)
                ? std::clamp((t - scene.DriveBlendStartMy) / (scene.DriveBlendEndMy - scene.DriveBlendStartMy), 0.0, 1.0)
                : 0.0;

            for (size_t slot = 0; slot < drivingCount; ++slot)
            {
                const MantleSourceSpec& spec = scene.MantleSources[drivingSources[slot]];
                const double uIn = std::clamp((t - spec.StartMy) / std::max(spec.RampInMy, 1e-6), 0.0, 1.0);
                const double uOut = std::clamp((spec.EndMy - t) / std::max(spec.RampOutMy, 1e-6), 0.0, 1.0);
                const double envelope = (uIn * uIn * (3.0 - 2.0 * uIn)) * (uOut * uOut * (3.0 - 2.0 * uOut));

                // A zero envelope adds only zeros: the basis is finite (Eps > 0)
                if (envelope != 0.0)
                {
                    termSlots.push_back(slot);
                    termEnvelopes.push_back(DoubleVector{ envelope });
                }
            }

            blends.push_back(DoubleVector{ alpha });
            termEnds.push_back(termSlots.size());
        }

        // Blocks outside, times inside: the basis of one block stays in the L1 cache
        for (size_t block = 0; block < blockCount; ++block)
        {
            const DoubleVector3x4 r = dirs[block];
            size_t term = 0;

            for (size_t time = 0; time < blends.size(); ++time)
            {
                DoubleVector3x4 v = driveStep[block].MultiplyAdd(blends[time], driveA[block]);

                for (; term < termEnds[time]; ++term)
                {
                    v = v + basis[block * drivingCount + termSlots[term]] * termEnvelopes[term];
                }

                const DoubleVector3x4 tangent = v - r * Dot3x4(v, r);
                peak = Dot3x4(tangent, tangent).Sqrt().Max(peak);
            }
        }

        return peak.HorizontalMax();
    }

    // The bits of Dot3 (SphereMesh.cpp), which rounds the y product first
    math::DoubleVector Dot3x4(const math::DoubleVector3x4& a, const math::DoubleVector3x4& b) noexcept
    {
        return a.z.MultiplyAdd(b.z, a.x.MultiplyAdd(b.x, a.y * b.y));
    }

    void FinishSceneTiming(const SphereMeshData& mesh,
                           double span_my,
                           double capture_every_my,
                           double dynamic_rift_speed_km_per_my,
                           SphereSceneData& scene)
    {
        PackMantleSources(scene);
        scene.PeakDriveKmPerMy = EvaluatePeakDrive(mesh, scene, span_my);

        // CFL-based dt at the larger of the nominal and the actual peak drive speed (SSP-RK2 across skewed cells),
        // including dynamic heat rifts that can activate on top of the background drive during the run.
        const double effectivePeakDrive = std::max(k_DriveSpeedKmPerMy, scene.PeakDriveKmPerMy + dynamic_rift_speed_km_per_my);
        scene.DtMy = k_CourantNumber * mesh.DxKm / effectivePeakDrive;
        scene.Steps = std::max(1, static_cast<int32_t>(std::round(span_my / scene.DtMy)));
        scene.CaptureSteps = BuildCaptureSteps(scene.Steps, scene.DtMy, capture_every_my);
    }

    }
}
