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
        using ShapingParamsHost = planet_gen_shaders::ShapingParams<
            planet_gen_shaders::CookProfile::Spirv,
            ::lodestone::LayoutRule::Std140>;

        ShapingParamsHost shaping{};
        shaping.BaseUplift = 0.6f;
        shaping.ContinentErosion = 0.06f;
        shaping.AccretionRelief = 1.5f;
        shaping.AccretionStartRelief = 0.3f;
        shaping.ContinentalReachKm = 1800.0f;
        shaping.IslandArcReachKm = 450.0f;
        shaping.ArcDistanceKm = 250.0f;
        shaping.CollisionReachKm = 900.0f;
        shaping.CollisionUpliftScale = 0.65f;
        shaping.SlabDipAgeWeight = 0.0f;
        shaping.SlabDipSpeedWeight = 0.0f;
        shaping.TrenchDepthKm = 0.0f;
        shaping.CoastalWarpAmplitude = 0.0f;
        shaping.CoastalDetailKm = 0.0f;
        shaping.AtollLagoonStrength = 0.0f;
        shaping.NoiseFrequency = 6.0f;
        shaping.Flags = 0u;
        shaping.NoiseSeed = 1337u;
        shaping.AtollLandBias = 0.0f;
        shaping.OceanErosion = 0.0f;
        shaping.OceanRidgeDepthKm = 2.6f;
        shaping.OceanSubsidenceKm = 0.345f;
        shaping.OceanMaxDepthKm = 6.0f;
        shaping.OceanPlateModelAgeMy = 0.0f;
        shaping.OceanPlateDepthKm = 0.0f;
        shaping.OceanPlateRelaxKm = 0.0f;
        shaping.OceanPlateRelaxPerMy = 0.0f;
        shaping.OceanSedimentMaxKm = 0.0f;
        shaping.OceanSedimentTimeMy = 1.0f;

        for (uint32_t i = 0u; i < 4u; ++i)
        {
            shaping.ProfileLut[i] = math::Float4{ 0.0f, 0.0f, 0.0f, 0.0f };
        }

        shaping.MantleDensity = 3300.0f;
        shaping.ContinentalDensity = 2800.0f;
        shaping.OceanicDensity = 2950.0f;
        shaping.WaterDensity = 1030.0f;
        shaping.SedimentDensity = 2000.0f;
        shaping.ContinentalSeaLevelThicknessKm = 30.0f;
        shaping.CratonThicknessKm = 33.3f;
        shaping.OceanicRefThicknessKm = 7.0f;
        shaping.MinCrustThicknessKm = 2.0f;
        shaping.MaxCrustThicknessKm = 90.0f;
        shaping.MaxOceanicCrustThicknessKm = 55.0f;
        shaping.CrustPhysicsPad = 0.0f;
        shaping.BasalDragAreaExponent = 0.0f;
        shaping.DragReferenceAreaFraction = 1.0f / 12.0f;
        shaping.MinDragAreaFraction = 0.015f;
        shaping.MinPlateSpeedKmPerMy = 10.0f;
        shaping.CollisionBrakingStrength = 0.0f;
        shaping.SubductionBorderPullWeight = 0.0f;
        shaping.KeelDragScale = 1.5f;
        shaping.MaxPlateSpeedKmPerMy = 10.0f;
        shaping.RidgePushRatio = 0.0f;
        shaping.PlateThickeningAgeMy = 100.0f;
        shaping.SlabSinkTimeMy = 0.0f;
        shaping.SlabFullLengthKm = 800.0f;
        shaping.TrenchAnchorStrength = 0.0f;
        shaping.SubductionGuardAgeMy = 0.0f;
        shaping.TrenchPad0 = 0.0f;
        shaping.TrenchPad1 = 0.0f;

        return buffers.AddUniform("ShapingConstants", std::as_bytes(std::span{ &shaping, 1u })) == PlanetGpuError::Success;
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
                          uint32_t healpix_order)
    {
        const std::array<UniformValue, 4> values
        {
            UniformUint("PointCount", size.PointCount),
            UniformUint("PlateCount", size.PlateCount),
            UniformFloat("TimeStepMy", time_step_my),
            UniformUint("HealpixOrder", healpix_order),
        };
        return buffers.AddUniformFrom(shaders, entry_point, "StepParams", values) == PlanetGpuError::Success &&
               AddIdentityTileBuffers(buffers, size);
    }

    bool AddTimeUniform(GpuBuffers& buffers,
                        const PlanetShaders& shaders,
                        std::string_view entry_point,
                        std::string_view resource,
                        float time)
    {
        const std::array<UniformValue, 1> values{ UniformFloat("Time", time) };
        return buffers.AddUniformFrom(shaders, entry_point, resource, values) == PlanetGpuError::Success;
    }
}
