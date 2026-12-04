#pragma once
#ifndef DIAMOND_DOGS_PLANET_STEP_STATE_HPP
#define DIAMOND_DOGS_PLANET_STEP_STATE_HPP
#include "PlanetBufferSizes.hpp"
#include "PlanetShaders.hpp"
#include "math/MathStorage.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace planet
{
    class GpuBuffers;
    class PlanetShaders;

    /** The w value of a plate cap (LiveCells.slang writes the same values): */
    /** no cap, so OwnersCS tests the plate. A zero buffer means this. */
    inline constexpr float k_CapNone = 0.0f;
    /** a cap: xyz is the unit centre in the plate frame, and PlateCapSpread holds 1 - cos(radius) as float bits. */
    inline constexpr float k_CapValid = 1.0f;
    /** the plate has no crust, so OwnersCS skips it. */
    inline constexpr float k_CapEmpty = 2.0f;

    /** The plate caps as the shaders store them: PlateCapCenters (4 floats a plate), PlateCapSpread (one word a plate). */
    struct PlateCaps
    {
        std::vector<math::Float4> Centres;
        std::vector<uint32_t> Spreads;
    };

    /** HEALPix initial simulation state supplied to PlanetGenLoom. */
    struct HealpixInitialState
    {
        uint32_t PointCount{ 0u };
        uint32_t PlateCount{ 0u };
        float InitialTime{ 0.0f };
        std::vector<math::Float4> Rotations;
        std::vector<math::Float4> PoleRates;
        std::vector<std::byte> CrustFlags;
        std::vector<math::Float4> CrustState;
        PlateCaps Caps;
        std::vector<int32_t> PreviousPlate;
    };

    /** @brief Computes tight spherical caps per plate from alive flags indexed on nested HEALPix `order`. */
    [[nodiscard]] PlateCaps ComputeHealpixPlateCaps(std::span<const uint8_t> alive, uint32_t order, int32_t plate_count);

    /** @brief Binds the default `ShapingConstants` uniform buffer for unit checks. */
    [[nodiscard]] bool AddDefaultShapingUniform(GpuBuffers& buffers);

    [[nodiscard]] size_t FlagElementSize(CrustFlagStorage storage) noexcept;

    /** @brief Packs Rotations (3*P), PoleRates (P), and PlateCapCenters (P) into one PlateMotion array (5*P Float4s). */
    [[nodiscard]] std::vector<math::Float4> PackPlateMotion(std::span<const math::Float4> rotations,
                                                            std::span<const math::Float4> pole_rates,
                                                            std::span<const math::Float4> cap_centers,
                                                            uint32_t plate_count);

    /** @brief Binds an identity TilePageTable and zeroed TileAllocator for dense checks. */
    [[nodiscard]] bool AddIdentityTileBuffers(GpuBuffers& buffers, StepSize size);

    [[nodiscard]] bool AddParamsUniform(GpuBuffers& buffers,
                                        const PlanetShaders& shaders,
                                        std::string_view entry_point,
                                        StepSize size,
                                        float time_step_my,
                                        uint32_t healpix_order);

    [[nodiscard]] bool AddTimeUniform(GpuBuffers& buffers,
                                      const PlanetShaders& shaders,
                                      std::string_view entry_point,
                                      std::string_view resource,
                                      float time);
}

#endif // !DIAMOND_DOGS_PLANET_STEP_STATE_HPP
