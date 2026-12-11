#include "StepState.hpp"
#include "GpuBuffers.hpp"
#include "Healpix.hpp"
#include "PlanetGpuErrors.hpp"
#include "PlanetShaders.hpp"
#include "ShaderLibrary.host.hpp"
#include "TilePacking.hpp"
#include "math/MathStorage.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>
#include <vector>

namespace planet
{
    static_assert(sizeof(math::Float4) == 4u * sizeof(float));

    PlateCaps ComputeHealpixPlateCaps(std::span<const uint8_t> alive, uint32_t order, int32_t plate_count)
    {
        const int32_t pointCount = static_cast<int32_t>(HealpixPixelCount(order));
        PlateCaps caps
        {
            std::vector<math::Float4>(static_cast<size_t>(plate_count), math::Float4{ 0.0f, 0.0f, 0.0f, k_CapNone }),
            std::vector<uint32_t>(static_cast<size_t>(plate_count), 0u),
        };

        for (int32_t plate = 0; plate < plate_count; ++plate)
        {
            const size_t plateOffset = static_cast<size_t>(plate) * static_cast<size_t>(pointCount);
            const std::span<const uint8_t> cells = alive.subspan(plateOffset, static_cast<size_t>(pointCount));
            double sumX = 0.0;
            double sumY = 0.0;
            double sumZ = 0.0;
            int32_t live = 0;

            for (int32_t cell = 0; cell < pointCount; ++cell)
            {
                if (cells[static_cast<size_t>(cell)] == 0u)
                {
                    continue;
                }

                const std::array<double, 3> point = HealpixPixToVec(static_cast<uint32_t>(cell), order);
                sumX += point[0];
                sumY += point[1];
                sumZ += point[2];
                ++live;
            }

            if (live == 0)
            {
                caps.Centres[static_cast<size_t>(plate)].w = k_CapEmpty;
                continue;
            }

            const double length = std::sqrt(sumX * sumX + sumY * sumY + sumZ * sumZ);

            if (length < 1.0e-3 * static_cast<double>(live))
            {
                continue;
            }

            const math::Float3 unit
            {
                static_cast<float>(sumX / length),
                static_cast<float>(sumY / length),
                static_cast<float>(sumZ / length),
            };
            double spread = 0.0;

            for (int32_t cell = 0; cell < pointCount; ++cell)
            {
                if (cells[static_cast<size_t>(cell)] == 0u)
                {
                    continue;
                }

                const std::array<double, 3> point = HealpixPixToVec(static_cast<uint32_t>(cell), order);
                const double cosine = point[0] * static_cast<double>(unit.x) +
                                      point[1] * static_cast<double>(unit.y) +
                                      point[2] * static_cast<double>(unit.z);
                spread = std::max(spread, 1.0 - cosine);
            }

            caps.Centres[static_cast<size_t>(plate)] = math::Float4{ unit, k_CapValid };
            const float padded = std::nextafter(static_cast<float>(spread), std::numeric_limits<float>::infinity());
            caps.Spreads[static_cast<size_t>(plate)] = std::bit_cast<uint32_t>(padded);
        }

        return caps;
    }

    bool AddDefaultShapingUniform(GpuBuffers& buffers)
    {
        using PlanetConfigParamsHost = planet_gen_shaders::PlanetConfigParams<
            planet_gen_shaders::CookProfile::Spirv,
            ::lodestone::LayoutRule::Std140>;

        PlanetConfigParamsHost config{};
        config.BaseUplift = 0.6f;
        config.ContinentErosion = 0.06f;
        config.AccretionRelief = 1.5f;
        config.AccretionStartRelief = 0.3f;
        config.ContinentalReachKm = 1800.0f;
        config.IslandArcReachKm = 450.0f;
        config.ArcDistanceKm = 250.0f;
        config.CollisionReachKm = 900.0f;
        config.CollisionUpliftScale = 0.65f;
        config.SlabDipAgeWeight = 0.0f;
        config.SlabDipSpeedWeight = 0.0f;
        config.TrenchDepthKm = 0.0f;
        config.CoastalWarpAmplitude = 0.0f;
        config.CoastalDetailKm = 0.0f;
        config.AtollLagoonStrength = 0.0f;
        config.NoiseFrequency = 6.0f;
        config.Flags = 0u;
        config.NoiseSeed = 1337u;
        config.AtollLandBias = 0.0f;
        config.OceanErosion = 0.0f;
        config.ErosionDiffusivity = 500.0f;
        config.CollapseElevationKm = 5.0f;
        config.CollapseTimeMy = 2.0f;
        config.ActiveUplift = 0.002f;
        config.OceanRidgeDepthKm = 2.6f;
        config.OceanSubsidenceKm = 0.345f;
        config.OceanMaxDepthKm = 6.0f;
        config.OceanPlateModelAgeMy = 0.0f;
        config.OceanPlateDepthKm = 0.0f;
        config.OceanPlateRelaxKm = 0.0f;
        config.OceanPlateRelaxPerMy = 0.0f;
        config.OceanSedimentMaxKm = 0.0f;
        config.OceanSedimentTimeMy = 1.0f;
        config.SubductionInitAgeMy = 0.0f;
        config.PlanetRadiusKm = 6370.0f;
        config.MaximumPlateSpeed = 100.0f;

        for (uint32_t i = 0u; i < 4u; ++i)
        {
            config.ProfileLut[i] = math::Float4{ 0.0f, 0.0f, 0.0f, 0.0f };
        }

        config.MantleDensity = 3300.0f;
        config.ContinentalDensity = 2800.0f;
        config.OceanicDensity = 2950.0f;
        config.WaterDensity = 1030.0f;
        config.SedimentDensity = 2000.0f;
        config.ContinentalSeaLevelThicknessKm = 30.0f;
        config.CratonThicknessKm = 33.3f;
        config.OceanicRefThicknessKm = 7.0f;
        config.MinCrustThicknessKm = 2.0f;
        config.MaxCrustThicknessKm = 90.0f;
        config.MaxOceanicCrustThicknessKm = 55.0f;
        config.MantleVigor = 1.0f;
        config.BasalDragAreaExponent = 0.0f;
        config.DragReferenceAreaFraction = 1.0f / 12.0f;
        config.MinDragAreaFraction = 0.015f;
        config.MinPlateSpeedKmPerMy = 10.0f;
        config.CollisionBrakingStrength = 0.0f;
        config.SubductionBorderPullWeight = 0.0f;
        config.KeelDragScale = 1.5f;
        config.MinTrenchSpeedKmPerMy = 10.0f;
        config.RidgePushRatio = 0.0f;
        config.PlateThickeningAgeMy = 100.0f;
        config.SlabSinkTimeMy = 0.0f;
        config.SlabFullLengthKm = 800.0f;
        config.TrenchAnchorStrength = 0.0f;
        config.SubductionGuardAgeMy = 0.0f;
        config.TrenchElevation = -10.0f;
        config.PeakElevation = 10.0f;
        config.ConvergentBoundarySpeedThreshold = 5.0f;
        config.DivergentBoundarySpeedThreshold = 5.0f;
        config.TransformDeadBandSin = 0.34202f;
        config.TransformKeepSin = 0.42262f;
        config.SpreadingKeepSin = 0.25882f;
        config.PlateDragTime = 10.0f;
        config.SlabPullSpeedLegacy = 0.010f;
        config.SlabFullAgeMy = 80.0f;
        config.RiftSlowSpeed = 5.0f;
        config.RiftFastSpeed = 20.0f;
        config.RiftSlowTime = 20.0f;
        config.RiftPushTime = 100.0f;
        config.TerranePenetrationKm = 300.0f;
        config.CollisionDistanceKm = 4200.0f;
        config.CollisionCoefficient = 1.3e-5f;
        config.SurgeLimitKm = 4.0f;
        config.SurgeRadiusLimitKm = 1500.0f;
        config.CollisionAreaKept = 1.0f;
        config.HimalayanSurgeThresholdKm = 0.1f;
        config.MinEscapeSearchRadiusKm = 2500.0f;
        config.MinCollisionCells = 3u;
        config.MinDockPolarityVotes = 0xFFFFFFFFu;
        config.DockMaxTerraneDivisor = 400u;
        config.DockCooldownSteps = 200u;
        config.RiftIncubationTimeMy = 100.0f;
        config.RiftWaitMy = 40.0f;
        config.RiftMinimumArea = 0.04f;
        config.RiftMinContinentalArea = 0.015f;
        config.RiftPlateStressArea = 0.12f;
        config.RiftWarp = 0.05f;
        config.SupercontinentArea = 0.10018f;
        config.RiftMaxWarmRate = 5.0f;
        config.PassiveCollapseMinOceanFrac = 0.008f;
        config.PassiveCollapseMinTotalOceanFrac = 0.015f;
        config.PassiveCollapseMinContFrac = 0.002f;
        config.PassiveCollapseMinCoherence = 0.45f;
        config.PassiveCollapseConeCos = 0.5f;
        config.PassiveCollapseSpeedKmPerMy = 35.0f;
        config.PassiveCollapsePushOffsetMy = 20.0f;
        config.RiftPickAttempts = 512u;
        config.PassiveCollapseMinCoastEdges = 8;
        config.PassiveCollapseMinFreeSlots = 4u;
        config.ShardCadenceSteps = 1u;
        config.ConfigPad0 = 0u;
        config.AtlasLowestKm = -6.5f;
        config.AtlasHighestKm = 8.0f;
        config.AtlasLandExaggeration = 25.0f;
        config.AtlasSeaExaggeration = 8.0f;
        config.ChainKindHoldMy = 10.0f;
        config.ChainDeadbandKmPerMy = 5.0f;
        config.ChainMinLengthKm = 200.0f;
        config.ChainHingeMinLengthKm = 800.0f;
        config.QpSolverEnabled = 0u;
        config.TrenchRollbackKmPerMy = 15.0f;
        config.SutureYieldRatio = 1.2f;
        config.PlateauTargetKm = 68.0f;

        return buffers.AddUniform("PlanetConfig", std::as_bytes(std::span{ &config, 1u })) == PlanetGpuError::Success;
    }

    size_t FlagElementSize(CrustFlagStorage storage) noexcept
    {
        return storage == CrustFlagStorage::Bytes ? sizeof(uint8_t) : sizeof(uint32_t);
    }

    std::vector<math::Float4> PackPlateMotion(std::span<const math::Float4> rotations,
                                              std::span<const math::Float4> pole_rates,
                                              std::span<const math::Float4> cap_centers,
                                              uint32_t plate_count)
    {
        const size_t rotCount = static_cast<size_t>(plate_count) * 3u;
        const size_t poleCount = static_cast<size_t>(plate_count);
        std::vector<math::Float4> motion(static_cast<size_t>(plate_count) * 5u,
                                         math::Float4{ 0.0f, 0.0f, 0.0f, 0.0f });

        for (size_t i = 0u; i < std::min(rotations.size(), rotCount); ++i)
        {
            motion[i] = rotations[i];
        }

        for (size_t i = 0u; i < std::min(pole_rates.size(), poleCount); ++i)
        {
            motion[rotCount + i] = pole_rates[i];
        }

        for (size_t i = 0u; i < std::min(cap_centers.size(), poleCount); ++i)
        {
            motion[rotCount + poleCount + i] = cap_centers[i];
        }

        return motion;
    }

    bool AddIdentityTileBuffers(GpuBuffers& buffers, StepSize size)
    {
        const std::vector<uint32_t> identityTable = MakeIdentityTilePageTable(size.PointCount, size.PlateCount);
        return buffers.AddStorage("TilePageTable", std::as_bytes(std::span{ identityTable }), false) == PlanetGpuError::Success &&
               buffers.AddZeroedStorage("TileAllocator", (k_TileAllocatorWords + 2u) * sizeof(uint32_t), false) == PlanetGpuError::Success;
    }

    bool AddParamsUniform(GpuBuffers& buffers,
                          const PlanetShaders& shaders,
                          std::string_view entry_point,
                          StepSize size,
                          float time_step_my,
                          uint32_t healpix_order,
                          float time)
    {
        const std::array<UniformValue, 6> values
        {
            UniformUint("PointCount", size.PointCount),
            UniformUint("PlateCount", size.PlateCount),
            UniformFloat("TimeStepMy", time_step_my),
            UniformUint("HealpixOrder", healpix_order),
            UniformFloat("Time", time),
            UniformUint("RiftEnabled", 0u),
        };
        return buffers.AddUniformFrom(shaders, entry_point, "StepFrame", values) == PlanetGpuError::Success &&
               AddIdentityTileBuffers(buffers, size);
    }
}
