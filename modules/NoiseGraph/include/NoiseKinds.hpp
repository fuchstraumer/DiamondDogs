#pragma once
#ifndef DIAMOND_DOGS_NOISE_KINDS_HPP
#define DIAMOND_DOGS_NOISE_KINDS_HPP
#include "ContentDiagnostic.hpp"
#include "reflect/Describe.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <tuple>
#include <vector>

namespace cc
{
    class ParamsBox;
    class GpuBatch;
    class KindRegistry;
}

// The nodes of the noise editor as cc kinds. Each result is one R32Float image. README.md of modules/NoiseGraph lists
// the kinds, and the README in assets/shaders/compute/Noise explains the math.
namespace noise
{
    // More points do not fit the push constants of a node.
    inline constexpr size_t k_MaxControlPoints{ 12 };
    inline constexpr size_t k_MinCurvePoints{ 4 };
    inline constexpr size_t k_MinTerraceLevels{ 2 };

    enum class Basis : uint8_t
    {
        Invalid = 0,
        Perlin,
        Simplex,
        Value,
    };

    enum class CellularMetric : uint8_t
    {
        Invalid = 0,
        Euclidean,
        EuclideanSquared,
        Manhattan,
        Chebyshev,
        Minkowski,
    };

    enum class CellularOutput : uint8_t
    {
        Invalid = 0,
        F1,
        F2,
        F2MinusF1,
        F1PlusF2,
        F1TimesF2,
        CellValue,
    };

    // The rectangle of the plane z = 0 that a source node evaluates, and its size in texels. The texels are square, so
    // the height of the rectangle is Extent * Height / Width.
    struct GridArea
    {
        uint32_t Width{ 512 };
        uint32_t Height{ 512 };
        float OriginX{ 0.0f };
        float OriginY{ 0.0f };
        float Extent{ 4.0f };
    };

    // What every fractal has. Octave i has the frequency Frequency * Lacunarity^i and the seed Seed + i.
    struct OctaveParams
    {
        noise::Basis Basis{ noise::Basis::Simplex };
        float Frequency{ 1.0f };
        float Lacunarity{ 2.0f };
        int32_t OctaveCount{ 8 };
        uint32_t Seed{ 1 };
        bool RotateOctaves{ true };
    };

    struct FbmParams
    {
        GridArea Grid;
        OctaveParams Octaves;
        float Gain{ 0.5f };
    };

    struct BillowParams
    {
        GridArea Grid;
        OctaveParams Octaves;
        float Gain{ 0.5f };
    };

    // The defaults are Musgrave's.
    struct RidgedMultiParams
    {
        GridArea Grid;
        OctaveParams Octaves;
        float Offset{ 1.0f };
        float Gain{ 2.0f };
        float SpectralExponent{ 1.0f };
    };

    // The defaults are de Carpentier's. The noise README explains the three switches.
    struct SwissParams
    {
        GridArea Grid;
        OctaveParams Octaves;
        float Gain{ 0.5f };
        float WarpStrength{ 0.15f };
        bool CompoundingWarp{ false };
        bool WarpFalloff{ false };
        bool SmoothClamp{ false };
    };

    // The defaults are de Carpentier's.
    struct JordanParams
    {
        GridArea Grid;
        OctaveParams Octaves;
        float FirstGain{ 0.8f };
        float Gain{ 0.5f };
        float FirstWarp{ 0.4f };
        float Warp{ 0.35f };
        float FirstDamp{ 1.0f };
        float Damp{ 0.8f };
        float DampScale{ 1.0f };
    };

    // The outputs are distances in cells, and not in [-1, 1]. Map them with ScaleBias.
    struct CellularParams
    {
        GridArea Grid;
        float Frequency{ 4.0f };
        float Jitter{ 1.0f };
        float Density{ 1.0f };
        CellularMetric Metric{ CellularMetric::Euclidean };
        float MinkowskiExponent{ 2.0f };
        CellularOutput Output{ CellularOutput::F1 };
        uint32_t Seed{ 1 };
    };

    struct ConstantParams
    {
        GridArea Grid;
        float Value{ 0.0f };
    };

    struct ScaleBiasParams
    {
        float Scale{ 1.0f };
        float Bias{ 0.0f };
    };

    struct ClampParams
    {
        float Lower{ -1.0f };
        float Upper{ 1.0f };
    };

    struct ExponentParams
    {
        float Exponent{ 1.0f };
    };

    // Inside where Lower <= Control <= Upper, and Outside elsewhere. Falloff is half the width of each edge.
    struct SelectParams
    {
        float Lower{ 0.0f };
        float Upper{ 1.0f };
        float Falloff{ 0.1f };
    };

    struct ControlPoint
    {
        float Input{ 0.0f };
        float Output{ 0.0f };
    };

    // A spline through k_MinCurvePoints to k_MaxControlPoints points. Each Input must be larger than the one before.
    struct CurveParams
    {
        std::vector<ControlPoint> Points
        {
            ControlPoint{ -1.0f, -1.0f },
            ControlPoint{ -0.3f, -0.3f },
            ControlPoint{ 0.3f, 0.3f },
            ControlPoint{ 1.0f, 1.0f },
        };
    };

    // k_MinTerraceLevels to k_MaxControlPoints levels. Each one must be larger than the one before.
    struct TerraceParams
    {
        std::vector<float> Levels{ -1.0f, -0.5f, 0.0f, 0.5f, 1.0f };
        bool Invert{ false };
    };

    // For a node with inputs only.
    struct NoParams
    {
    };

    // Call it before registry.Freeze(), for a batch whose shader bundle has NOISE_NODE_SHADER_MODULES.
    [[nodiscard]] std::vector<cc::Diagnostic> RegisterNoiseKinds(cc::GpuBatch& batch, cc::KindRegistry& registry);

    // Returns the parameters of a node with this GridArea in them, and unchanged for a node that has no grid. An editor
    // uses it to give all source nodes of a graph one area (graphdoc::GraphSettings).
    [[nodiscard]] cc::ParamsBox WithGridArea(const cc::ParamsBox& node_params, const cc::ParamsBox& grid_area);
}

namespace foundation::reflect
{
    template<>
    struct Describe<noise::Basis>
    {
        static constexpr std::string_view Name = "noise.Basis";
        // Invalid is intentionally omitted from authored choices
        static constexpr size_t UndescribedCases = 1;
        static constexpr std::array Cases
        {
            EnumCase<noise::Basis>{ "Perlin", noise::Basis::Perlin },
            EnumCase<noise::Basis>{ "Simplex", noise::Basis::Simplex },
            EnumCase<noise::Basis>{ "Value", noise::Basis::Value },
        };
    };

    template<>
    struct Describe<noise::CellularMetric>
    {
        static constexpr std::string_view Name = "noise.CellularMetric";
        // Invalid is intentionally omitted from authored choices
        static constexpr size_t UndescribedCases = 1;
        static constexpr std::array Cases
        {
            EnumCase<noise::CellularMetric>{ "Euclidean", noise::CellularMetric::Euclidean },
            EnumCase<noise::CellularMetric>{ "EuclideanSquared", noise::CellularMetric::EuclideanSquared },
            EnumCase<noise::CellularMetric>{ "Manhattan", noise::CellularMetric::Manhattan },
            EnumCase<noise::CellularMetric>{ "Chebyshev", noise::CellularMetric::Chebyshev },
            EnumCase<noise::CellularMetric>{ "Minkowski", noise::CellularMetric::Minkowski },
        };
    };

    template<>
    struct Describe<noise::CellularOutput>
    {
        static constexpr std::string_view Name = "noise.CellularOutput";
        // Invalid is intentionally omitted from authored choices
        static constexpr size_t UndescribedCases = 1;
        static constexpr std::array Cases
        {
            EnumCase<noise::CellularOutput>{ "F1", noise::CellularOutput::F1 },
            EnumCase<noise::CellularOutput>{ "F2", noise::CellularOutput::F2 },
            EnumCase<noise::CellularOutput>{ "F2MinusF1", noise::CellularOutput::F2MinusF1 },
            EnumCase<noise::CellularOutput>{ "F1PlusF2", noise::CellularOutput::F1PlusF2 },
            EnumCase<noise::CellularOutput>{ "F1TimesF2", noise::CellularOutput::F1TimesF2 },
            EnumCase<noise::CellularOutput>{ "CellValue", noise::CellularOutput::CellValue },
        };
    };

    template<>
    struct Describe<noise::GridArea>
    {
        using T = noise::GridArea;

        static constexpr std::string_view Name = "noise.GridArea";
        static constexpr std::tuple Fields
        {
            Field<T, uint32_t>
            {
                "Width",
                &T::Width,
                { .Unit = "px", .Range = FieldRange{ 1.0, 4096.0 }, .Ui = { .Widget = "PowerOfTwo" } },
            },
            Field<T, uint32_t>
            {
                "Height",
                &T::Height,
                { .Unit = "px", .Range = FieldRange{ 1.0, 4096.0 }, .Ui = { .Widget = "PowerOfTwo" } },
            },
            Field<T, float>{ "OriginX", &T::OriginX },
            Field<T, float>{ "OriginY", &T::OriginY },
            Field<T, float>
            {
                "Extent",
                &T::Extent,
                { .Range = FieldRange{ 1.0e-6, 1.0e6 },
                  .Ui = { .Slider = FieldRange{ 0.5, 32.0 }, .Scale = UiScale::Logarithmic } },
            },
        };
    };

    template<>
    struct Describe<noise::OctaveParams>
    {
        using T = noise::OctaveParams;

        static constexpr std::string_view Name = "noise.OctaveParams";
        static constexpr std::tuple Fields
        {
            Field<T, noise::Basis>{ "Basis", &T::Basis },
            Field<T, float>
            {
                "Frequency",
                &T::Frequency,
                { .Ui = { .Slider = FieldRange{ 0.1, 16.0 }, .Scale = UiScale::Logarithmic } },
            },
            Field<T, float>
            {
                "Lacunarity",
                &T::Lacunarity,
                { .Range = FieldRange{ 1.0, 8.0 },
                  .Ui = { .Slider = FieldRange{ 1.5, 3.0 } } },
            },
            Field<T, int32_t>{ "OctaveCount", &T::OctaveCount, { .Range = FieldRange{ 1.0, 16.0 } } },
            Field<T, uint32_t>{ "Seed", &T::Seed, { .Ui = { .Widget = "Seed" } } },
            Field<T, bool>{ "RotateOctaves", &T::RotateOctaves },
        };
    };

    template<>
    struct Describe<noise::FbmParams>
    {
        using T = noise::FbmParams;

        static constexpr std::string_view Name = "noise.FbmParams";
        static constexpr std::tuple Fields
        {
            Field<T, noise::GridArea>{ "Grid", &T::Grid, { .Ui = { .NotInInspector = true } } },
            Field<T, noise::OctaveParams>{ "Octaves", &T::Octaves },
            Field<T, float>{ "Gain", &T::Gain, { .Ui = { .Slider = FieldRange{ 0.0, 1.0 } } } },
        };
    };

    template<>
    struct Describe<noise::BillowParams>
    {
        using T = noise::BillowParams;

        static constexpr std::string_view Name = "noise.BillowParams";
        static constexpr std::tuple Fields
        {
            Field<T, noise::GridArea>{ "Grid", &T::Grid, { .Ui = { .NotInInspector = true } } },
            Field<T, noise::OctaveParams>{ "Octaves", &T::Octaves },
            Field<T, float>{ "Gain", &T::Gain, { .Ui = { .Slider = FieldRange{ 0.0, 1.0 } } } },
        };
    };

    template<>
    struct Describe<noise::RidgedMultiParams>
    {
        using T = noise::RidgedMultiParams;

        static constexpr std::string_view Name = "noise.RidgedMultiParams";
        static constexpr std::tuple Fields
        {
            Field<T, noise::GridArea>{ "Grid", &T::Grid, { .Ui = { .NotInInspector = true } } },
            Field<T, noise::OctaveParams>{ "Octaves", &T::Octaves },
            Field<T, float>{ "Offset", &T::Offset, { .Ui = { .Slider = FieldRange{ 0.5, 1.5 } } } },
            Field<T, float>{ "Gain", &T::Gain, { .Ui = { .Slider = FieldRange{ 0.0, 4.0 } } } },
            Field<T, float>
            {
                "SpectralExponent",
                &T::SpectralExponent,
                { .Ui = { .Slider = FieldRange{ 0.0, 2.0 } } },
            },
        };
    };

    template<>
    struct Describe<noise::SwissParams>
    {
        using T = noise::SwissParams;

        static constexpr std::string_view Name = "noise.SwissParams";
        static constexpr std::tuple Fields
        {
            Field<T, noise::GridArea>{ "Grid", &T::Grid, { .Ui = { .NotInInspector = true } } },
            Field<T, noise::OctaveParams>{ "Octaves", &T::Octaves },
            Field<T, float>{ "Gain", &T::Gain, { .Ui = { .Slider = FieldRange{ 0.0, 1.0 } } } },
            Field<T, float>
            {
                "WarpStrength",
                &T::WarpStrength,
                { .Ui = { .Slider = FieldRange{ 0.0, 0.5 } } },
            },
            Field<T, bool>{ "CompoundingWarp", &T::CompoundingWarp },
            Field<T, bool>{ "WarpFalloff", &T::WarpFalloff },
            Field<T, bool>{ "SmoothClamp", &T::SmoothClamp },
        };
    };

    template<>
    struct Describe<noise::JordanParams>
    {
        using T = noise::JordanParams;

        static constexpr std::string_view Name = "noise.JordanParams";
        static constexpr std::tuple Fields
        {
            Field<T, noise::GridArea>{ "Grid", &T::Grid, { .Ui = { .NotInInspector = true } } },
            Field<T, noise::OctaveParams>{ "Octaves", &T::Octaves },
            Field<T, float>{ "FirstGain", &T::FirstGain, { .Ui = { .Slider = FieldRange{ 0.0, 1.0 } } } },
            Field<T, float>{ "Gain", &T::Gain, { .Ui = { .Slider = FieldRange{ 0.0, 1.0 } } } },
            Field<T, float>{ "FirstWarp", &T::FirstWarp, { .Ui = { .Slider = FieldRange{ 0.0, 1.0 } } } },
            Field<T, float>{ "Warp", &T::Warp, { .Ui = { .Slider = FieldRange{ 0.0, 1.0 } } } },
            Field<T, float>{ "FirstDamp", &T::FirstDamp, { .Ui = { .Slider = FieldRange{ 0.0, 2.0 } } } },
            Field<T, float>{ "Damp", &T::Damp, { .Ui = { .Slider = FieldRange{ 0.0, 2.0 } } } },
            Field<T, float>{ "DampScale", &T::DampScale, { .Ui = { .Slider = FieldRange{ 0.0, 2.0 } } } },
        };
    };

    template<>
    struct Describe<noise::CellularParams>
    {
        using T = noise::CellularParams;

        static constexpr std::string_view Name = "noise.CellularParams";
        static constexpr std::tuple Fields
        {
            Field<T, noise::GridArea>{ "Grid", &T::Grid, { .Ui = { .NotInInspector = true } } },
            Field<T, float>
            {
                "Frequency",
                &T::Frequency,
                { .Ui = { .Slider = FieldRange{ 0.5, 32.0 }, .Scale = UiScale::Logarithmic } },
            },
            Field<T, float>{ "Jitter", &T::Jitter, { .Range = FieldRange{ 0.0, 1.0 } } },
            Field<T, float>{ "Density", &T::Density, { .Range = FieldRange{ 1.0, 4.0 } } },
            Field<T, noise::CellularMetric>{ "Metric", &T::Metric },
            Field<T, float>
            {
                "MinkowskiExponent",
                &T::MinkowskiExponent,
                { .Range = FieldRange{ 0.1, 64.0 },
                  .Ui = { .Slider = FieldRange{ 0.25, 8.0 }, .Scale = UiScale::Logarithmic } },
            },
            Field<T, noise::CellularOutput>{ "Output", &T::Output },
            Field<T, uint32_t>{ "Seed", &T::Seed, { .Ui = { .Widget = "Seed" } } },
        };
    };

    template<>
    struct Describe<noise::ConstantParams>
    {
        using T = noise::ConstantParams;

        static constexpr std::string_view Name = "noise.ConstantParams";
        static constexpr std::tuple Fields
        {
            Field<T, noise::GridArea>{ "Grid", &T::Grid, { .Ui = { .NotInInspector = true } } },
            Field<T, float>{ "Value", &T::Value, { .Ui = { .Slider = FieldRange{ -1.0, 1.0 } } } },
        };
    };

    template<>
    struct Describe<noise::ScaleBiasParams>
    {
        using T = noise::ScaleBiasParams;

        static constexpr std::string_view Name = "noise.ScaleBiasParams";
        static constexpr std::tuple Fields
        {
            Field<T, float>{ "Scale", &T::Scale, { .Ui = { .Slider = FieldRange{ -2.0, 2.0 } } } },
            Field<T, float>{ "Bias", &T::Bias, { .Ui = { .Slider = FieldRange{ -1.0, 1.0 } } } },
        };
    };

    template<>
    struct Describe<noise::ClampParams>
    {
        using T = noise::ClampParams;

        static constexpr std::string_view Name = "noise.ClampParams";
        static constexpr std::tuple Fields
        {
            Field<T, float>{ "Lower", &T::Lower, { .Ui = { .Slider = FieldRange{ -1.0, 1.0 } } } },
            Field<T, float>{ "Upper", &T::Upper, { .Ui = { .Slider = FieldRange{ -1.0, 1.0 } } } },
        };
    };

    template<>
    struct Describe<noise::ExponentParams>
    {
        using T = noise::ExponentParams;

        static constexpr std::string_view Name = "noise.ExponentParams";
        static constexpr std::tuple Fields
        {
            Field<T, float>
            {
                "Exponent",
                &T::Exponent,
                { .Range = FieldRange{ 0.0, 64.0 },
                  .Ui = { .Slider = FieldRange{ 0.1, 8.0 }, .Scale = UiScale::Logarithmic } },
            },
        };
    };

    template<>
    struct Describe<noise::SelectParams>
    {
        using T = noise::SelectParams;

        static constexpr std::string_view Name = "noise.SelectParams";
        static constexpr std::tuple Fields
        {
            Field<T, float>{ "Lower", &T::Lower, { .Ui = { .Slider = FieldRange{ -1.0, 1.0 } } } },
            Field<T, float>{ "Upper", &T::Upper, { .Ui = { .Slider = FieldRange{ -1.0, 1.0 } } } },
            Field<T, float>
            {
                "Falloff",
                &T::Falloff,
                { .Range = FieldRange{ 0.0, k_NoLimit },
                  .Ui = { .Slider = FieldRange{ 0.0, 1.0 } } },
            },
        };
    };

    template<>
    struct Describe<noise::ControlPoint>
    {
        using T = noise::ControlPoint;

        static constexpr std::string_view Name = "noise.ControlPoint";
        static constexpr std::tuple Fields
        {
            Field<T, float>{ "Input", &T::Input },
            Field<T, float>{ "Output", &T::Output },
        };
    };

    template<>
    struct Describe<noise::CurveParams>
    {
        using T = noise::CurveParams;

        static constexpr std::string_view Name = "noise.CurveParams";
        static constexpr std::tuple Fields
        {
            Field<T, std::vector<noise::ControlPoint>>
            {
                "Points",
                &T::Points,
                { .Ui = { .ElementCount = FieldRange{ noise::k_MinCurvePoints, noise::k_MaxControlPoints } } },
            },
        };
    };

    template<>
    struct Describe<noise::TerraceParams>
    {
        using T = noise::TerraceParams;

        static constexpr std::string_view Name = "noise.TerraceParams";
        static constexpr std::tuple Fields
        {
            Field<T, std::vector<float>>
            {
                "Levels",
                &T::Levels,
                { .Ui = { .ElementCount = FieldRange{ noise::k_MinTerraceLevels, noise::k_MaxControlPoints } } },
            },
            Field<T, bool>{ "Invert", &T::Invert },
        };
    };

    template<>
    struct Describe<noise::NoParams>
    {
        using T = noise::NoParams;

        static constexpr std::string_view Name = "noise.NoParams";
        static constexpr std::tuple Fields{};
    };
}

#endif // !DIAMOND_DOGS_NOISE_KINDS_HPP
