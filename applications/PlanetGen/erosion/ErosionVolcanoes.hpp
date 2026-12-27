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

// Volcanoes that grow during the run (README, "Volcanoes").
namespace planet::erosion
{
    // The rock that an eruption leaves. The shaders index LavaRock with it, and a cell whose surface is lava has the rock layer
    // k_FirstLavaLayer + kind.
    enum class LavaKind : uint32_t
    {
        Invalid = 0,
        // andesite flows with ash and rubble between them
        Composite = 1,
        Basalt = 2,
        // welded ash
        Tuff = 3,
        Rhyolite = 4,
    };

    constexpr size_t k_LavaKindCount = 5u;
    constexpr uint32_t k_FirstLavaLayer = 16u;
    // the rock layer of a cell with basin fill at its surface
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

    // The name that the patch tool writes. Empty for an unknown one.
    [[nodiscard]] std::optional<EruptionKind> ParseEruptionKind(std::string_view name) noexcept;

    // One time of activity of one vent, in the frame of the patch. Times count from the start of the first level.
    struct Eruption
    {
        EruptionKind Kind{ EruptionKind::Invalid };
        double XM{ 0.0 };
        double YM{ 0.0 };
        double StartYr{ 0.0 };
        double EndYr{ 0.0 };
        double VolumeM3{ 0.0 };
        // the ground sinks by this much inside this radius
        double SinkM{ 0.0 };
        double SinkRadiusM{ 0.0 };
    };

    // (K multiplier, D multiplier, talus tangent, scree tangent) of each LavaKind, as RockRecordProps gives them for a layer.
    [[nodiscard]] std::array<std::array<float, 4>, k_LavaKindCount> LavaRockProps(double rock_contrast) noexcept;

    // The index of the model that a cell's rock layer belongs to. fill_index is that of PatchData::FillIndex.
    [[nodiscard]] uint32_t SurfaceModel(uint32_t strata_index, uint32_t fill_index, uint32_t rock_layer) noexcept;

    // The rock family at the surface of a cell, from its rock layer and the model that SurfaceModel gives.
    [[nodiscard]] uint32_t SurfaceFamily(const geo::StrataGpuModel& model, uint32_t rock_layer) noexcept;

    struct VolcanoGrid
    {
        int32_t Width{ 0 };
        int32_t Height{ 0 };
        double DxM{ 0.0 };
        double OriginXM{ 0.0 };
        double OriginYM{ 0.0 };
    };

    // The ground at the start of a window.
    struct VolcanoGround
    {
        std::span<const float> BedrockH;
        std::span<const float> SedimentH;
        std::span<const float> OceanBase;
        float SeaLevelM;
    };

    // One cell of the buffer that the uplift pass reads: metres of lava per year, and its LavaKind as a number.
    struct LavaFlux
    {
        float RateMYr;
        float Kind;
    };

    // One cell of the lava buffer: metres of lava on the old rock, the worn rock (WearH) when LeftM was last right, the lava worn off
    // so far, and the LavaKind of the newest flow as a number.
    struct LavaCell
    {
        float LeftM;
        float WearMarkM;
        float WornM;
        float Kind;
    };

    // Takes the wear since the last step off the lava, as UpdateLava does on the GPU at the start of the next step.
    void SettleLava(std::span<const float> wear_m, std::span<LavaCell> io_lava) noexcept;

    // Puts the lava of each eruption on the ground, one window at a time. The volume of a window is exact. Lava reaches the cells
    // that it can flow to from the vent, low ground first, up to a surface with the shape of the kind of volcano.
    class VolcanoController
    {
    public:
        // strength scales the volume of every eruption, and how far calderas sink.
        void Init(const VolcanoGrid& grid, std::span<const Eruption> eruptions, double strength);

        // Sets Flux and SinkRate for the time from from_yr to to_yr, spread over span_yr years of steps.
        void PlanWindow(const VolcanoGround& ground, double from_yr, double to_yr, double span_yr);

        [[nodiscard]] bool IsActive() const noexcept;

        std::vector<LavaFlux> Flux;
        // metres per year that the ground sinks over emptied magma chambers
        std::vector<float> SinkRate;
        // the lava on land so far, in m3, and the number of eruptions that gave some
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
        // the ground with the lava of this window on it
        std::vector<float> planned;
        std::vector<float> needed;
        std::vector<float> reached;
        std::vector<float> seedHeights;
        std::vector<uint8_t> isSeed;
        std::vector<int32_t> order;
    };
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_VOLCANOES_HPP
