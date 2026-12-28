#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_VOLCANOES_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_VOLCANOES_HPP
#include "ErosionRocks.hpp"
#include "geo/Strata.hpp"
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace planet::erosion
{
    // Indexed by shaders in LavaRock; surface rock_layer encodes lava as k_FirstLavaLayer + LavaKind.
    enum class LavaKind : uint32_t
    {
        Invalid = 0,
        Composite = 1,
        Basalt = 2,
        Tuff = 3,
        Rhyolite = 4,
    };

    constexpr size_t k_LavaKindCount = 5u;
    constexpr uint32_t k_FirstLavaLayer = 16u;
    constexpr uint32_t k_FillLayer = 32u;
    // with layered basin fill at its surface: this plus the layer of the stack that the fill comes from
    constexpr uint32_t k_FirstLayeredFill = 33u;

    enum class EruptionKind : uint8_t
    {
        Invalid = 0,
        Stratovolcano,
        Shield,
        AshFlow,
        Dome,
        Fissure,
    };

    [[nodiscard]] std::optional<EruptionKind> ParseEruptionKind(std::string_view name) noexcept;

    struct Eruption
    {
        EruptionKind Kind{ EruptionKind::Invalid };
        double XM{ 0.0 };
        double YM{ 0.0 };
        double StartYr{ 0.0 };
        double EndYr{ 0.0 };
        double VolumeM3{ 0.0 };
        double SinkM{ 0.0 };
        double SinkRadiusM{ 0.0 };
    };

    // Returns (K_mult, D_mult, talus_tan, scree_tan) per LavaKind.
    [[nodiscard]] std::array<std::array<float, 4>, k_LavaKindCount> LavaRockProps(double rock_contrast) noexcept;

    // Returns the strata model that owns rock_layer: the fill stack for layered fill, else the cell's own stack.
    [[nodiscard]] uint32_t SurfaceModel(uint32_t strata_index, uint32_t fill_index, uint32_t rock_layer) noexcept;

    [[nodiscard]] uint32_t SurfaceFamily(const geo::StrataGpuModel& model, uint32_t rock_layer) noexcept;

    struct VolcanoGrid
    {
        int32_t Width{ 0 };
        int32_t Height{ 0 };
        double DxM{ 0.0 };
        double OriginXM{ 0.0 };
        double OriginYM{ 0.0 };
    };

    struct VolcanoGround
    {
        std::span<const float> BedrockH;
        std::span<const float> SedimentH;
        std::span<const float> OceanBase;
        float SeaLevelM;
    };

    struct LavaFlux
    {
        float RateMYr;
        float Kind;
    };

    // Per-cell GPU lava cap state (remaining thickness, last settled WearH, cumulative worn lava, newest LavaKind).
    struct LavaCell
    {
        float LeftM;
        float WearMarkM;
        float WornM;
        float Kind;
    };

    // Applies accumulated wear since WearMarkM to io_lava, mirroring GPU UpdateLava().
    void SettleLava(std::span<const float> wear_m, std::span<LavaCell> io_lava) noexcept;

    // Plans volume-exact lava deposition and caldera subsidence per window via reachable flow-fill from active vents.
    class VolcanoController
    {
    public:
        void Init(const VolcanoGrid& grid, std::span<const Eruption> eruptions, double strength);
        void PlanWindow(const VolcanoGround& ground, double from_yr, double to_yr, double span_yr);

        [[nodiscard]] bool IsActive() const noexcept;

        std::vector<LavaFlux> Flux;
        // Caldera subsidence rate (m/yr).
        std::vector<float> SinkRate;
        double VolumeM3{ 0.0 };
        int32_t Eruptions{ 0 };

    private:

        struct Window
        {
            int32_t X0;
            int32_t Y0;
            int32_t Width;
            int32_t Height;
        };

        void pourLava(const VolcanoGround& ground, const Eruption& eruption, double volume_m3, double span_yr);
        void sinkGround(const Eruption& eruption, double share, double span_yr);
        [[nodiscard]] Window windowAround(const Eruption& eruption, double reach_m) const noexcept;

        VolcanoGrid grid{};
        std::vector<Eruption> eruptions;
        std::vector<uint8_t> hasErupted;
        std::vector<float> planned;
        std::vector<float> needed;
        std::vector<float> reached;
        std::vector<float> seedHeights;
        std::vector<uint8_t> isSeed;
        std::vector<int32_t> order;
    };
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_VOLCANOES_HPP
