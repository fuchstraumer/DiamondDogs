#include "SphereScene.hpp"
#include "MantleSchedule.hpp"
#include "MantleSources.hpp"
#include "PlanetConstants.hpp"
#include "PlanetDescriptor.hpp"
#include "SphereConstants.hpp"
#include "SphereMud.hpp"
#include "SphereContinents.hpp"
#include "SphereMesh.hpp"
#include "SpherePlateDrift.hpp"
#include "SphereRain.hpp"
#include "SphereTypes.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <numbers>
#include <vector>

namespace continuum::sphere
{

using math::Double3;

namespace
{
    // The force that makes high crust spread, divided by that of Earth. The Argand number is this force over the
    // strength of the rock, so it scales by the same factor when the rock stays the same.
    [[nodiscard]] double SpreadingForceInEarths(const planet::PlanetConstants& world) noexcept;
    void SeedSpinPole(const SphereMeshData& mesh, SphereSceneData& scene);
    void FinishSceneTiming(const SphereMeshData& mesh,
                           double span_my,
                           double capture_every_my,
                           double dynamic_rift_speed_km_per_my,
                           SphereSceneData& scene);
}

SphereSceneData BuildSphereScene(SphereSceneKind kind,
                                 const SphereMeshData& mesh,
                                 double span_my,
                                 double capture_every_my,
                                 uint32_t seed,
                                 double land_fraction,
                                 double craton_interior_km,
                                 int32_t terrane_count,
                                 const ContinentShapeSpec& continent_shape,
                                 const TraitFieldSpec& trait_field,
                                 const DriveShapeSpec& drive_shape,
                                 const HeatRiftSpec& heat_rift)
{
    const size_t cellCount = mesh.CellDirs.size();
    SphereSceneData scene{};
    scene.T0.assign(cellCount, 0.0f);
    scene.Trait0.assign(cellCount, 0.0f);
    scene.Lip0.assign(cellCount, 0.0f);
    scene.Mafic0.assign(cellCount, 0.0f);
    scene.DriveA.assign(cellCount * 4u, 0.0f);
    scene.DriveB.assign(cellCount * 4u, 0.0f);

    if (kind == SphereSceneKind::SpinPole)
    {
        scene.Name = "spin_pole";
        SeedSpinPole(mesh, scene);
        const std::vector<uint32_t> oneBlock(cellCount, 1u);
        SeedTerraneIds(mesh, seed, oneBlock, scene);
        FinishSceneTiming(mesh, span_my, capture_every_my, 0.0, scene);
        return scene;
    }

    // The harmonic keyframes stay zero: the mantle sources make the whole drive
    scene.Name = "noise_earth";
    scene.DriveBlendStartMy = 0.45 * span_my;
    scene.DriveBlendEndMy = 0.60 * span_my;
    SeedNoiseContinents(mesh,
                        seed,
                        land_fraction,
                        craton_interior_km,
                        terrane_count,
                        continent_shape,
                        trait_field,
                        scene);
    scene.MantleSources = BuildConvectionCells(seed, span_my, mesh.RadiusKm, drive_shape);
    scene.MantleSourceReserve = k_HeatRiftReserve;

    if (drive_shape.SegmentDeg > 0.0)
    {
        scene.MantleSources = SegmentDriveArcs(scene.MantleSources, seed, drive_shape, mesh.RadiusKm);
    }

    FinishSceneTiming(mesh, span_my, capture_every_my, heat_rift.SpeedKmPerMy, scene);
    return scene;
}

SphereSceneData BuildSceneOfRun(const RunOptions& options, const SphereMeshData& mesh)
{
    return BuildSphereScene(options.Scene,
                            mesh,
                            options.SpanMy,
                            options.CaptureEveryMy,
                            options.Seed,
                            options.LandFraction,
                            options.World.CrustThicknessKm,
                            options.TerraneCount,
                            options.ContinentShape,
                            options.TraitField,
                            options.DriveShape,
                            options.HeatRift);
}

double SoftestRockFlow(const SphereSceneData& scene, const RunOptions& options) noexcept
{
    float leastMafic = static_cast<float>(k_MeanMaficShare);

    for (size_t i = 0; i < scene.T0.size(); ++i)
    {
        if (scene.T0[i] > static_cast<float>(k_EpsKm))
        {
            leastMafic = std::min(leastMafic, scene.Mafic0[i] / scene.T0[i]);
        }
    }

    return std::pow(10.0, options.RockFlowContrast * (k_MeanMaficShare - static_cast<double>(leastMafic)));
}

double CrustReachKm(const RunOptions& options) noexcept
{
    const planet::PlanetConstants& world = options.World;
    const double kgOverA0 = world.GravityMPerS2 * world.CrustDensityKgPerM3 * world.CrustBuoyancy
        / (2.0 * k_EffectiveBasalDragPaSPerM) * k_SecondsPerMy;
    const double argand = std::max(options.Argand, k_MinArgand) * SpreadingForceInEarths(world);
    return std::sqrt(2.0 * kgOverA0 * k_LithosphereKm * k_LithosphereKm * k_LithosphereKm / (argand * k_ArgandU0));
}

double PlateReachKm(const RunOptions& options) noexcept
{
    return CrustReachKm(options) * std::exp2(0.5 * options.TraitLog2Span);
}

UniformsHost MakeUniforms(const SphereMeshData& mesh,
                          const SphereSceneData& scene,
                          const RunOptions& options,
                          int32_t smooth_sweeps,
                          int32_t channel_substeps)
{
    // Physical Airy GPE: KgOverA0 = g * rho_c * (1 - rho_c / rho_m) / (2 * a0_eff) * sec_per_My
    const planet::PlanetConstants& world = options.World;
    const double kgOverA0 = world.GravityMPerS2 * world.CrustDensityKgPerM3 * world.CrustBuoyancy
        / (2.0 * k_EffectiveBasalDragPaSPerM) * k_SecondsPerMy;
    const double argand = std::max(options.Argand, k_MinArgand) * SpreadingForceInEarths(world);
    const double lcKm = CrustReachKm(options);

    const double edotDecayW = std::exp(-scene.Time.StepMy() / k_TauEMy);
    const double damageHealDecayW = std::exp(-scene.Time.StepMy() / k_DamageHealTauMy);
    const double damageGainMy = k_DamageHealTauMy * (1.0 - damageHealDecayW);
    const double smoothK = (k_StrainBlurKm * k_StrainBlurKm) / (2.0 * static_cast<double>(smooth_sweeps));

    const double hMeters = k_ChannelHMaxKm * 1000.0;
    const double kappaPerS = (world.CrustDensityKgPerM3 * world.GravityMPerS2) * (hMeters * hMeters * hMeters)
        / (12.0 * k_ChannelMuPaS);
    const double kFull = kappaPerS * 1e-6 * k_SecondsPerMy * world.CrustBuoyancy;
    const double channelKSub = (scene.Time.StepMy() / static_cast<double>(channel_substeps)) * kFull
        * std::max(options.ChannelScale, 0.0);

    UniformsHost u{};
    u.CellCount = static_cast<uint32_t>(mesh.CellCount);
    u.EdgeCount = static_cast<uint32_t>(mesh.EdgeCount);
    u.Order = mesh.Order;
    u.PlanetRadiusKm = static_cast<float>(mesh.RadiusKm);

    u.CellAreaKm2 = static_cast<float>(mesh.CellAreaKm2);
    u.InvCellAreaKm2 = static_cast<float>(1.0 / mesh.CellAreaKm2);
    u.DxKm = static_cast<float>(mesh.DxKm);
    u.DtMy = static_cast<float>(scene.Time.StepMy());

    u.T0Km = static_cast<float>(k_T0Km);
    u.EpsKm = static_cast<float>(k_EpsKm);
    u.LcKm = static_cast<float>(lcKm);

    u.LminKm = static_cast<float>(k_LminKm);
    u.KgOverA0 = static_cast<float>(kgOverA0);
    u.EdotYPerMy = static_cast<float>(k_EdotYPerMy);
    u.AFloor = static_cast<float>(k_AFloor);

    u.EdotDecayW = static_cast<float>(edotDecayW);
    u.SmoothK = static_cast<float>(smoothK);
    u.ThincBeta = static_cast<float>(k_ThincBeta);
    u.ThincSeaKm = static_cast<float>(k_ThincSeaKm);

    u.ChannelKSub = static_cast<float>(channelKSub);
    u.ChannelOnsetKm = static_cast<float>(k_ChannelOnsetKm);
    u.ChannelHMaxKm = static_cast<float>(k_ChannelHMaxKm);
    u.ChannelRecvLoKm = static_cast<float>(k_ChannelRecvLoKm);

    u.ChannelRecvHiKm = static_cast<float>(k_ChannelRecvHiKm);
    u.TraitLog2Span = static_cast<float>(options.TraitLog2Span);

    u.RuptureKm = static_cast<float>(k_T0Km / k_RuptureStretchFactor);
    u.MantleSourceCount =
        static_cast<uint32_t>(scene.MantleSourceRecords.size() / (size_t{ k_MantleSourceStride } * 4u));
    u.DamageHealDecayW = static_cast<float>(damageHealDecayW);
    u.DamageGainMy = static_cast<float>(damageGainMy);
    u.DamageW = static_cast<float>(options.RiftOnsetStrain);
    u.DamageMaxFactor = static_cast<float>(k_DamageMaxSoftFactor);
    u.RheologyN = static_cast<float>(k_RheologyN);
    // Cap effective local Argand number in thick crust (Ar_local = Ar_global / scale <= 3.0)
    u.RheologyThickFloor = static_cast<float>(std::clamp(argand / 3.0, 0.20, 1.0));
    u.ArcDepositRate = static_cast<float>(options.ArcDepositRate);

    double flexLambdaKm2 = 0.0;

    if (world.ElasticThicknessKm > 0.0)
    {
        const double teM = world.ElasticThicknessKm * 1000.0;
        const double rigidity = (k_FlexureYoungsModulusPa * teM * teM * teM)
            / (12.0 * (1.0 - (k_FlexurePoisson * k_FlexurePoisson)));
        const double restoring = world.MantleDensityKgPerM3 * world.GravityMPerS2;
        flexLambdaKm2 = std::sqrt(rigidity / restoring) * 1.0e-6;
    }

    u.FlexureLambdaKm2 = static_cast<float>(flexLambdaKm2);
    u.FlexureGain = static_cast<float>(options.FlexureGain);
    u.LipScale = static_cast<float>(options.LipScale);

    const int32_t markerTileCount = (mesh.Order >= 3u) ? (mesh.CellCount >> k_MarkerTileShift) : 0;
    const int32_t markerMigrateCap = std::max(16384, mesh.CellCount / 2);
    u.MarkerPoolTiles = static_cast<uint32_t>(markerTileCount);
    u.MarkerMigrateCap = static_cast<uint32_t>(markerMigrateCap);
    u.DynamicTopoScale = static_cast<float>(options.DynamicTopoScale);
    u.HotspotScale = static_cast<float>(options.HotspotScale);
    u.EruptionOceanShare = static_cast<float>(options.EruptionOceanShare);
    u.EruptionLandScale = static_cast<float>(options.EruptionLandScale);

    u.ArcSlabDepthKm = static_cast<float>(options.SlabDepthKm);
    u.ArcSlabDipDeg = static_cast<float>(options.SlabDipDeg);
    u.ArcBandWidthKm = static_cast<float>(options.ArcBandWidthKm);
    u.ArcGroups = static_cast<float>(options.ArcGroups);
    u.HotspotGroups = static_cast<float>(options.HotspotGroups);
    u.WaveRock = static_cast<float>(options.WaveRock);

    // Missing heat of a plate that cooled for 1 My (half-space cooling), as extra weight per area, square to the dip
    const double coolingM = 2.0 * std::sqrt(k_ThermalDiffusivityM2PerS * k_SecondsPerMy / std::numbers::pi);
    const double slabPa = world.MantleDensityKgPerM3 * k_MantleExpansionPerK * k_MantleOverSeaFloorK * coolingM * world.GravityMPerS2
        * std::cos(options.SlabDipDeg * std::numbers::pi / 180.0);
    const double slabSpeedKmPerMy = slabPa / k_EffectiveBasalDragPaSPerM * k_SecondsPerMy * 1.0e-3;
    // both faces of the plate drag
    const double fallKmPerMy = 0.5 * slabSpeedKmPerMy * std::sqrt(k_InitialSeaFloorAgeMy);
    u.SlabPull = static_cast<float>(options.SlabPull);
    u.QuietCoastKmPerMy = static_cast<float>(options.QuietCoast);
    u.TrenchScrape = static_cast<float>(options.TrenchScrape);
    u.ScrapeStandKm = static_cast<float>(k_TrenchFrictionPa / (world.CrustDensityKgPerM3 * world.GravityMPerS2) * 1.0e-3);
    u.PlateDrift = static_cast<float>(HasPlateDrift(options) ? options.PlateDrift : 0.0);
    u.RainShift = RainShift(mesh.Order, k_RainOrder);
    u.SlabSpeedKmPerMy = static_cast<float>(slabSpeedKmPerMy);
    u.SlabLandKm = static_cast<float>(k_UpperMantleBottomPa / (world.MantleDensityKgPerM3 * world.GravityMPerS2) * 1.0e-3);
    u.SlabLossKm = static_cast<float>(fallKmPerMy * scene.Time.StepMy());

    // in float, so that Earth gets the bits of the constant that the shaders had
    u.CrustBuoyancy = 1.0f
        - (static_cast<float>(world.CrustDensityKgPerM3) / static_cast<float>(world.MantleDensityKgPerM3));
    u.InvCrustBuoyancy = static_cast<float>(1.0 / static_cast<double>(u.CrustBuoyancy));
    u.DynamicTopoEpsScale = static_cast<float>(DynamicTopoEpsScale(mesh.RadiusKm));
    u.LavaStandKm = static_cast<float>(k_LavaStrengthPa / (world.CrustDensityKgPerM3 * world.GravityMPerS2) * 1.0e-3);
    // twice the heat flow reaches the same temperature at half the depth
    u.CrustCoolKm2PerMy = static_cast<float>(std::numbers::pi * std::numbers::pi * k_ThermalDiffusivityM2PerS * 1.0e-6 * k_SecondsPerMy);
    u.InvColdRockKm = static_cast<float>(world.HeatFlowWPerM2 / (k_ColdRockKm * k_ColdRockHeatFlowWPerM2));

    u.MeanMaficShare = static_cast<float>(k_MeanMaficShare);
    u.RockDensitySpan = static_cast<float>(options.RockDensityContrast * k_BasaltOverGraniteKgPerM3 / world.CrustDensityKgPerM3);
    u.RockFlowLog2 = static_cast<float>(options.RockFlowContrast * std::log2(10.0));
    u.RockHeatPerKm = static_cast<float>(options.RockHeatContrast * k_GraniteOverBasaltHeatWPerM3
        / (2.0 * k_HeatShareFromBelow * world.HeatFlowWPerM2) * 1000.0);
    u.EclogiteDepthKm = static_cast<float>(k_EclogitePressurePa / (world.CrustDensityKgPerM3 * world.GravityMPerS2) * 1.0e-3);
    u.RootFallShare = static_cast<float>((options.DeepBasaltContrast > 0.0) ? 1.0 - std::exp(-scene.Time.StepMy() / k_RootFallMy) : 0.0);
    u.EclogiteDensitySpan = static_cast<float>(options.DeepBasaltContrast * k_EclogiteOverBasaltKgPerM3 / world.CrustDensityKgPerM3);

    u.ArcReturnRatio = static_cast<float>(k_ArcReturnRatio);

    u.WearFrac = static_cast<float>(SlopeWearPerMy(mesh, options) * scene.Time.StepMy());
    u.DenudeMarginShare = static_cast<float>(k_DenudeMarginShare);
    u.DenudeShelfKm = static_cast<float>(k_DenudeShelfKm);
    u.DenudeFloorKm = static_cast<float>(k_DenudeFloorKm);
    u.DenudeBasinShare = static_cast<float>(k_DenudeBasinShare);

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
    void SeedSpinPole(const SphereMeshData& mesh, SphereSceneData& scene)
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
            scene.Mafic0[i] = static_cast<float>(thickness * k_MeanMaficShare);

            scene.Trait0[i] = static_cast<float>(thickness * ((discKm < 1400.0) ? 0.85 : -0.65));

            const Double3 velocity = omega.Cross(r * mesh.RadiusKm);

            for (size_t axis = 0; axis < 3u; ++axis)
            {
                scene.DriveA[(i * 4u) + axis] = static_cast<float>(velocity[axis]);
                scene.DriveB[(i * 4u) + axis] = static_cast<float>(velocity[axis]);
            }
        }
    }

    // The step nearest to each multiple of every_my, and the last step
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
        scene.Time = Timeline{ span_my, k_CourantNumber * mesh.DxKm / effectivePeakDrive };
        scene.Time.Listen(TimelineListener::SlowProcesses, k_SurfaceUpdateMy);
        scene.Time.Listen(TimelineListener::SavedFrame, capture_every_my);
    }
}

}
