#pragma once
#ifndef DIAMOND_DOGS_CC_GPU_FIELD_KINDS_HPP
#define DIAMOND_DOGS_CC_GPU_FIELD_KINDS_HPP
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "FieldKinds.hpp"
#include "GpuKind.hpp"
#include "GpuKindTypes.hpp"
#include "async/Task.hpp"
#include <array>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cc
{
    class GpuBatch;
    class KindRegistry;
}

namespace cc::gpufield
{
    inline constexpr std::string_view k_ShaderModule{ "ContentFields" };
    inline constexpr std::string_view k_OutputBinding{ "Output" };

    // Must match uniform layouts in ContentFields.slang.
    struct ConstShaderParams
    {
        float Value{ 0.0f };
    };

    struct ScaleBiasShaderParams
    {
        float Scale{ 1.0f };
        float Bias{ 0.0f };
    };

    struct ConstKind
    {
        static constexpr std::string_view Name{ "gpufield.Const" };
        static constexpr uint32_t Version{ 1 };
        using Params = field::ConstParams;
        static constexpr std::array<Slot, 0> Slots{};
        static constexpr std::array Outputs
        {
            Output{ field::k_FieldOutput, ArtifactKind::GpuImage, field::k_FieldPayload },
        };

        static constexpr std::string_view ShaderModule{ k_ShaderModule };
        static constexpr std::string_view EntryPoint{ "ConstCS" };
        static constexpr GpuInputUse GpuInputUsage{ GpuInputUse::Recorded };
        static constexpr std::array<std::string_view, 0> SlotBindings{};
        static constexpr std::array OutputBindings{ k_OutputBinding };
        using ShaderParams = ConstShaderParams;

        [[nodiscard]] static ShaderParams ToShaderParams(const Params& params) noexcept;
        [[nodiscard]] static std::expected<std::array<GpuImageShape, 1>, std::string> OutputShapes(
            const Params& params, std::span<const GpuImageShape> inputs);
        [[nodiscard]] static uint64_t GpuMemoryBytes(const Params& params, const Inputs& inputs);
        static foundation::Task<KindResult> Run(const Params& params, Inputs inputs, Context& context);
    };

    struct ScaleBiasKind
    {
        static constexpr std::string_view Name{ "gpufield.ScaleBias" };
        static constexpr uint32_t Version{ 1 };
        using Params = field::ScaleBiasParams;
        static constexpr std::array Slots
        {
            Slot{ "Source", SlotUse::Required, ArtifactKind::GpuImage, field::k_FieldPayload },
        };
        static constexpr std::array Outputs
        {
            Output{ field::k_FieldOutput, ArtifactKind::GpuImage, field::k_FieldPayload },
        };

        static constexpr std::string_view ShaderModule{ k_ShaderModule };
        static constexpr std::string_view EntryPoint{ "ScaleBiasCS" };
        static constexpr GpuInputUse GpuInputUsage{ GpuInputUse::Recorded };
        static constexpr std::array SlotBindings{ std::string_view{ "Source" } };
        static constexpr std::array OutputBindings{ k_OutputBinding };
        using ShaderParams = ScaleBiasShaderParams;

        [[nodiscard]] static ShaderParams ToShaderParams(const Params& params) noexcept;
        [[nodiscard]] static std::expected<std::array<GpuImageShape, 1>, std::string> OutputShapes(
            const Params& params, std::span<const GpuImageShape> inputs);
        [[nodiscard]] static uint64_t GpuMemoryBytes(const Params& params, const Inputs& inputs);
        static foundation::Task<KindResult> Run(const Params& params, Inputs inputs, Context& context);
    };

    struct AddKind
    {
        static constexpr std::string_view Name{ "gpufield.Add" };
        static constexpr uint32_t Version{ 1 };
        using Params = field::AddParams;
        static constexpr std::array Slots
        {
            Slot{ "Left", SlotUse::Required, ArtifactKind::GpuImage, field::k_FieldPayload },
            Slot{ "Right", SlotUse::Required, ArtifactKind::GpuImage, field::k_FieldPayload },
        };
        static constexpr std::array Outputs
        {
            Output{ field::k_FieldOutput, ArtifactKind::GpuImage, field::k_FieldPayload },
        };

        static constexpr std::string_view ShaderModule{ k_ShaderModule };
        static constexpr std::string_view EntryPoint{ "AddCS" };
        static constexpr GpuInputUse GpuInputUsage{ GpuInputUse::Recorded };
        static constexpr std::array SlotBindings{ std::string_view{ "Left" }, std::string_view{ "Right" } };
        static constexpr std::array OutputBindings{ k_OutputBinding };
        using ShaderParams = NoShaderParams;

        [[nodiscard]] static ShaderParams ToShaderParams(const Params& params) noexcept;
        [[nodiscard]] static std::expected<std::array<GpuImageShape, 1>, std::string> OutputShapes(
            const Params& params, std::span<const GpuImageShape> inputs);
        [[nodiscard]] static uint64_t GpuMemoryBytes(const Params& params, const Inputs& inputs);
        static foundation::Task<KindResult> Run(const Params& params, Inputs inputs, Context& context);
    };

    [[nodiscard]] std::vector<Diagnostic> RegisterGpuFieldKinds(GpuBatch& batch, KindRegistry& registry);
}

#endif // !DIAMOND_DOGS_CC_GPU_FIELD_KINDS_HPP
