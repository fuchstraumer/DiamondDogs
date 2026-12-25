#include "SphereScene.hpp"
#include "MantleSchedule.hpp"
#include "MantleSources.hpp"
#include "SphereConstants.hpp"
#include "SphereContinents.hpp"
#include "SphereMesh.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace continuum::sphere
{

using math::Double3;

namespace
{
    // The force that makes high crust spread, divided by that of Earth. The Argand number is this force over the
    // strength of the rock, so it scales by the same factor when the rock stays the same.
    [[nodiscard]] double SpreadingForceInEarths(const planet::PlanetConstants& world) noexcept;
    void SeedSpinPole(const SphereMeshData& mesh, bool traits_enabled, SphereSceneData& scene);
    std::vector<int32_t> BuildCaptureSteps(int32_t total_steps, double dt_my, double capture_every_my);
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
                                 double craton_interior_km,
                                 int32_t terrane_count,
                                 const TraitFieldSpec& trait_field,
                                 const DriveShapeSpec& drive_shape,
                                 const HeatRiftSpec& heat_rift)
{
    const size_t cellCount = mesh.CellDirs.size();
    SphereSceneData scene{};
    scene.T0.assign(cellCount, 0.0f);
    scene.Trait0.assign(cellCount, 0.0f);
    scene.Lip0.assign(cellCount, 0.0f);
    scene.DriveA.assign(cellCount * 4u, 0.0f);
    scene.DriveB.assign(cellCount * 4u, 0.0f);

    if (kind == SphereSceneKind::SpinPole)
    {
        scene.Name = "spin_pole";
        SeedSpinPole(mesh, traits_enabled, scene);
        FinishSceneTiming(mesh,
                          (span_my_override > 0.0) ? span_my_override : 150.0,
                          capture_every_my,
                          0.0,
                          scene);
        return scene;
    }

    // The harmonic keyframes stay zero: the mantle sources make the whole drive
    scene.Name = "noise_earth";
    const double spanMy = (span_my_override > 0.0) ? span_my_override : 300.0;
    scene.DriveBlendStartMy = 0.45 * spanMy;
    scene.DriveBlendEndMy = 0.60 * spanMy;
    SeedNoiseContinents(mesh,
                        seed,
                        land_fraction,
                        traits_enabled,
                        craton_interior_km,
                        terrane_count,
                        trait_field,
                        scene);
    scene.MantleSources = BuildConvectionCells(seed, spanMy, mesh.RadiusKm);
    scene.MantleSourceReserve = heat_rift.Enabled ? heat_rift.Reserve : 0;

    if (drive_shape.SegmentDeg > 0.0)
    {
        scene.MantleSources = SegmentDriveArcs(scene.MantleSources, seed, drive_shape, mesh.RadiusKm);
    }

    const double dynamicRiftSpeed = (heat_rift.Enabled && !heat_rift.Legacy) ? heat_rift.SpeedKmPerMy : 0.0;
    FinishSceneTiming(mesh, spanMy, capture_every_my, dynamicRiftSpeed, scene);
    return scene;
}

UniformsHost MakeUniforms(const SphereMeshData& mesh,
                          const SphereSceneData& scene,
                          const RunOptions& options,
                          int32_t smooth_sweeps,
                          int32_t channel_substeps)
{
    // Physical Airy GPE: KgOverA0 = g * rho_c * (1 - rho_c / rho_m) / (2 * a0_eff) * sec_per_My
    const double basalDrag = std::max(options.BasalDragPaSPerM, 1e10);
    const planet::PlanetConstants& world = options.World;
    const double kgOverA0 = world.GravityMPerS2 * world.CrustDensityKgPerM3 * world.CrustBuoyancy
        / (2.0 * basalDrag) * k_SecondsPerMy;
    const double argand = std::max(options.Argand, k_MinArgand) * SpreadingForceInEarths(world);
    const double lcKm = std::sqrt(
        2.0 * kgOverA0 * k_LithosphereKm * k_LithosphereKm * k_LithosphereKm / (argand * k_ArgandU0));

    const double edotDecayW = std::exp(-scene.DtMy / options.EdotTauMy);
    const double damageHealDecayW = std::exp(-scene.DtMy / k_DamageHealTauMy);
    const double damageGainMy = k_DamageHealTauMy * (1.0 - damageHealDecayW);
    const double smoothK = (k_LwKm * k_LwKm) / (2.0 * static_cast<double>(smooth_sweeps));

    const double hMeters = k_ChannelHMaxKm * 1000.0;
    const double kappaPerS = (world.CrustDensityKgPerM3 * world.GravityMPerS2) * (hMeters * hMeters * hMeters)
        / (12.0 * k_ChannelMuPaS);
    const double kFull = kappaPerS * 1e-6 * k_SecondsPerMy * world.CrustBuoyancy;
    const double channelKSub = (scene.DtMy / static_cast<double>(channel_substeps)) * kFull
        * std::max(options.ChannelScale, 0.0);

    UniformsHost u{};
    u.CellCount = static_cast<uint32_t>(mesh.CellCount);
    u.EdgeCount = static_cast<uint32_t>(mesh.EdgeCount);
    u.Order = mesh.Order;
    u.PlanetRadiusKm = static_cast<float>(mesh.RadiusKm);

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
    u.MantleSourceCount =
        static_cast<uint32_t>(scene.MantleSourceRecords.size() / (size_t{ k_MantleSourceStride } * 4u));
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
            / (12.0 * (1.0 - (k_FlexurePoisson * k_FlexurePoisson)));
        const double restoring = world.MantleDensityKgPerM3 * world.GravityMPerS2;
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

    // in float, so that Earth gets the bits of the constant that the shaders had
    u.CrustBuoyancy = 1.0f
        - (static_cast<float>(world.CrustDensityKgPerM3) / static_cast<float>(world.MantleDensityKgPerM3));
    u.InvCrustBuoyancy = static_cast<float>(1.0 / static_cast<double>(u.CrustBuoyancy));
    u.DynamicTopoEpsScale = static_cast<float>(DynamicTopoEpsScale(mesh.RadiusKm));
    u.GravityInEarths = static_cast<float>(planet::GravityInEarths(world));

    u.ErosionKSub =
        static_cast<float>((scene.DtMy / static_cast<double>(channel_substeps)) * options.ErosionDKm2PerMy);
    u.ErosionHRefKm = static_cast<float>(k_ErosionHRefKm);
    u.ErosionWMax = static_cast<float>(k_ErosionWMax);
    u.ErosionSeaKm = static_cast<float>(k_ErosionSeaKm);
    u.ArcReturnRatio = static_cast<float>(options.ArcReturnRatio);

    // Freeboard relaxes as exp(-t / tau). Removing dT of crust lowers the surface by dT (rho_m - rho_c) /
    // rho_m, so one step removes (1 - exp(-dt / tau)) * rho_m / (rho_m - rho_c) km of crust per km of
    // freeboard.
    u.DenudeFrac = (options.DenudeTauMy > 0.0)
        ? static_cast<float>(-std::expm1(-scene.DtMy / options.DenudeTauMy) 
                             * (world.MantleDensityKgPerM3
                                / (world.MantleDensityKgPerM3 - world.CrustDensityKgPerM3)))
        : 0.0f;
    u.DenudeMarginShare = static_cast<float>(options.DenudeMarginShare);
    u.DenudeShelfKm = static_cast<float>(options.DenudeShelfKm);
    u.DenudeFloorKm = static_cast<float>(options.DenudeFloorKm);
    u.DenudeBasinShare = static_cast<float>(options.DenudeBasinShare);

    return u;
}

namespace
{
    double SpreadingForceInEarths(const planet::PlanetConstants& world) noexcept
    {
        const planet::PlanetConstants earth = planet::MakePlanetConstants(planet::PlanetDescriptor{});
        const double worldForce = world.GravityMPerS2 * world.CrustDensityKgPerM3 * world.CrustBuoyancy;
        const double earthForce = earth.GravityMPerS2 * earth.CrustDensityKgPerM3 * earth.CrustBuoyancy;

        return worldForce / earthForce;
    }

    // A rigid rotation that carries an asymmetric continent (a disc with a peninsula) across the pole and the
    // seams
    void SeedSpinPole(const SphereMeshData& mesh, bool traits_enabled, SphereSceneData& scene)
    {
        const Double3 discCenter = NormalizedOrPole({ 0.55, 0.55, 0.63 });
        const Double3 peninsulaCenter = NormalizedOrPole({ 0.25, 0.72, 0.65 });
        const Double3 omega =
            NormalizedOrPole({ 0.82, -0.57, 0.0 }) * (k_DriveSpeedKmPerMy / mesh.RadiusKm);
        constexpr double k_DiscRadiusKm = 2100.0;
        constexpr double k_PeninsulaRadiusKm = 950.0;
        constexpr double k_RampKm = 180.0;

        for (size_t i = 0; i < mesh.CellDirs.size(); ++i)
        {
            const Double3 r = mesh.CellDirs[i];
            const double discKm = GeodesicKm(r, discCenter, mesh.RadiusKm);
            const double peninsulaKm = GeodesicKm(r, peninsulaCenter, mesh.RadiusKm);
            const double discThickness = k_T0Km * std::clamp((k_DiscRadiusKm - discKm) / k_RampKm, 0.0, 1.0);
            const double peninsulaThickness =
                k_T0Km * std::clamp((k_PeninsulaRadiusKm - peninsulaKm) / k_RampKm, 0.0, 1.0);
            const double thickness = std::max(discThickness, peninsulaThickness);
            scene.T0[i] = static_cast<float>(thickness);

            if (traits_enabled)
            {
                scene.Trait0[i] = static_cast<float>(thickness * ((discKm < 1400.0) ? 0.85 : -0.65));
            }

            const Double3 velocity = omega.Cross(r * mesh.RadiusKm);

            for (size_t axis = 0; axis < 3u; ++axis)
            {
                scene.DriveA[(i * 4u) + axis] = static_cast<float>(velocity[axis]);
                scene.DriveB[(i * 4u) + axis] = static_cast<float>(velocity[axis]);
            }
        }
    }

    std::vector<int32_t> BuildCaptureSteps(int32_t total_steps, double dt_my, double capture_every_my)
    {
        std::vector<int32_t> steps;

        if (capture_every_my > 0.0 && dt_my > 0.0)
        {
            const double spanMy = static_cast<double>(total_steps) * dt_my;
            const int32_t count =
                std::max(1, static_cast<int32_t>(std::floor((spanMy / capture_every_my) + 1e-6)));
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
            const int32_t st =
                static_cast<int32_t>(std::round(static_cast<double>(f) * static_cast<double>(total_steps) /
                                                static_cast<double>(frameCount - 1)));
            steps.push_back(st);
        }

        return steps;
    }

    void FinishSceneTiming(const SphereMeshData& mesh,
                           double span_my,
                           double capture_every_my,
                           double dynamic_rift_speed_km_per_my,
                           SphereSceneData& scene)
    {
        PackMantleSourceRecords(scene.MantleSources,
                                scene.MantleSourceReserve,
                                mesh.RadiusKm,
                                scene.MantleSourceRecords);
        scene.PeakDriveKmPerMy = EvaluatePeakDrive(mesh, scene, span_my);

        // CFL-based dt at the larger of the nominal and the actual peak drive speed (SSP-RK2 across skewed
        // cells), including dynamic heat rifts that can activate on top of the background drive during the
        // run.
        const double effectivePeakDrive =
            std::max(k_DriveSpeedKmPerMy, scene.PeakDriveKmPerMy + dynamic_rift_speed_km_per_my);
        scene.DtMy = k_CourantNumber * mesh.DxKm / effectivePeakDrive;
        scene.Steps = std::max(1, static_cast<int32_t>(std::round(span_my / scene.DtMy)));
        scene.CaptureSteps = BuildCaptureSteps(scene.Steps, scene.DtMy, capture_every_my);
    }
}

}
