#pragma once
#ifndef DIAMOND_DOGS_CC_FIELD_KINDS_HPP
#define DIAMOND_DOGS_CC_FIELD_KINDS_HPP
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "async/Task.hpp"
#include "reflect/Describe.hpp"
#include <array>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace cc
{
    class KindRegistry;
}

namespace cc::field
{
    // Serialized in CpuBytes as [uint32_t Width, uint32_t Height, float Samples[Width * Height]].
    struct FieldSamples
    {
        uint32_t Width{ 0 };
        uint32_t Height{ 0 };
        std::vector<float> Samples;
    };

    inline constexpr uint64_t k_MaxSampleCount{ 4096ull * 4096ull };
    inline constexpr std::string_view k_FieldOutput{ "Field" };
    // FieldSamples as bytes, or one float for each texel of a GPU image. Add a part for the meaning: "Field2D/HeightM".
    inline constexpr std::string_view k_FieldPayload{ "Field2D" };

    [[nodiscard]] Artifact MakeFieldArtifact(const FieldSamples& field);
    [[nodiscard]] Artifact PackField2D(int32_t width, int32_t height, std::span<const float> values);
    [[nodiscard]] std::expected<FieldSamples, std::string> ReadFieldArtifact(const Artifact& artifact);

    struct ConstParams
    {
        // Default 0x0 intentionally fails at runtime if dimensions are omitted.
        uint32_t Width{ 0 };
        uint32_t Height{ 0 };
        float Value{ 0.0f };
    };

    struct ScaleBiasParams
    {
        float Scale{ 1.0f };
        float Bias{ 0.0f };
    };

    struct AddParams
    {
    };

    struct ConstKind
    {
        static constexpr std::string_view Name{ "field.Const" };
        static constexpr uint32_t Version{ 1 };
        using Params = ConstParams;
        static constexpr std::array<Slot, 0> Slots{};
        static constexpr std::array Outputs
        {
            Output{ k_FieldOutput, ArtifactKind::CpuBytes, k_FieldPayload },
        };

        static foundation::Task<KindResult> Run(const Params& params, Inputs inputs, Context& context);
    };

    struct ScaleBiasKind
    {
        static constexpr std::string_view Name{ "field.ScaleBias" };
        static constexpr uint32_t Version{ 1 };
        using Params = ScaleBiasParams;
        static constexpr std::array Slots
        {
            Slot{ "Source", SlotUse::Required, ArtifactKind::CpuBytes, k_FieldPayload },
        };
        static constexpr std::array Outputs
        {
            Output{ k_FieldOutput, ArtifactKind::CpuBytes, k_FieldPayload },
        };

        static foundation::Task<KindResult> Run(const Params& params, Inputs inputs, Context& context);
    };

    struct AddKind
    {
        static constexpr std::string_view Name{ "field.Add" };
        static constexpr uint32_t Version{ 1 };
        using Params = AddParams;
        static constexpr std::array Slots
        {
            Slot{ "Left", SlotUse::Required, ArtifactKind::CpuBytes, k_FieldPayload },
            Slot{ "Right", SlotUse::Required, ArtifactKind::CpuBytes, k_FieldPayload },
        };
        static constexpr std::array Outputs
        {
            Output{ k_FieldOutput, ArtifactKind::CpuBytes, k_FieldPayload },
        };

        static foundation::Task<KindResult> Run(const Params& params, Inputs inputs, Context& context);
    };

    [[nodiscard]] std::vector<Diagnostic> RegisterFieldKinds(KindRegistry& registry);
}

namespace foundation::reflect
{
    template<>
    struct Describe<cc::field::ConstParams>
    {
        using T = cc::field::ConstParams;

        static constexpr std::string_view Name = "field.ConstParams";
        static constexpr std::tuple Fields
        {
            Field<T, uint32_t>{ "Width", &T::Width },
            Field<T, uint32_t>{ "Height", &T::Height },
            Field<T, float>{ "Value", &T::Value },
        };
    };

    template<>
    struct Describe<cc::field::ScaleBiasParams>
    {
        using T = cc::field::ScaleBiasParams;

        static constexpr std::string_view Name = "field.ScaleBiasParams";
        static constexpr std::tuple Fields
        {
            Field<T, float>{ "Scale", &T::Scale },
            Field<T, float>{ "Bias", &T::Bias },
        };
    };

    template<>
    struct Describe<cc::field::AddParams>
    {
        static constexpr std::string_view Name = "field.AddParams";
        static constexpr std::tuple Fields{};
    };
}

#endif // !DIAMOND_DOGS_CC_FIELD_KINDS_HPP
