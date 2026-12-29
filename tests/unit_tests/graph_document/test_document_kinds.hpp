#pragma once
#ifndef DIAMOND_DOGS_TEST_DOCUMENT_KINDS_HPP
#define DIAMOND_DOGS_TEST_DOCUMENT_KINDS_HPP
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "KindRegistry.hpp"
#include "async/Task.hpp"
#include "reflect/Describe.hpp"
#include <array>
#include <cstdint>
#include <string_view>
#include <tuple>

// Kinds of whole numbers. Each one takes a number of Ticks that depends on its result, so an edit can come in the
// middle of a run. Every formula gives another result when two inputs are swapped.
namespace doctest
{
    struct NumberParams
    {
        int32_t Value{ 1 };
        // Only here to be NaN in some tests.
        float Scale{ 1.0f };
    };

    struct ScaleParams
    {
        int32_t Factor{ 2 };
        int32_t Bias{ 1 };
    };

    struct NoParams
    {
    };

    inline constexpr int32_t k_Modulus{ 10007 };
    inline constexpr std::string_view k_NumberPayload{ "Number/Plain" };

    [[nodiscard]] int32_t NumberOf(const NumberParams& params) noexcept;
    [[nodiscard]] int32_t Scaled(const ScaleParams& params, int32_t source) noexcept;
    [[nodiscard]] int32_t Mixed(int32_t left, int32_t right) noexcept;
    [[nodiscard]] int32_t Extended(int32_t base, const int32_t* extra) noexcept;
    [[nodiscard]] int32_t HighOf(int32_t source) noexcept;
    [[nodiscard]] int32_t LowOf(int32_t source) noexcept;
    // CheckKind fails for these.
    [[nodiscard]] bool IsRefused(int32_t source) noexcept;

    [[nodiscard]] int32_t ReadNumber(const cc::Artifact& artifact);

    struct NumberKind
    {
        static constexpr std::string_view Name{ "doc.Number" };
        static constexpr uint32_t Version{ 1 };
        using Params = NumberParams;
        static constexpr std::array<cc::Slot, 0> Slots{};
        static constexpr std::array Outputs{ cc::Output{ "Value", cc::ArtifactKind::CpuBytes, k_NumberPayload } };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    // stops early, so a wire edit can end it in the middle
    struct ScaleKind
    {
        static constexpr std::string_view Name{ "doc.Scale" };
        static constexpr uint32_t Version{ 1 };
        static constexpr cc::StopUse StopUsage{ cc::StopUse::StopsEarly };
        using Params = ScaleParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, k_NumberPayload },
        };
        static constexpr std::array Outputs{ cc::Output{ "Value", cc::ArtifactKind::CpuBytes, k_NumberPayload } };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    struct MixKind
    {
        static constexpr std::string_view Name{ "doc.Mix" };
        static constexpr uint32_t Version{ 1 };
        using Params = NoParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Left", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, k_NumberPayload },
            cc::Slot{ "Right", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, k_NumberPayload },
        };
        static constexpr std::array Outputs{ cc::Output{ "Value", cc::ArtifactKind::CpuBytes, k_NumberPayload } };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    struct ExtendKind
    {
        static constexpr std::string_view Name{ "doc.Extend" };
        static constexpr uint32_t Version{ 1 };
        using Params = NoParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Base", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, k_NumberPayload },
            cc::Slot{ "Extra", cc::SlotUse::Optional, cc::ArtifactKind::CpuBytes, k_NumberPayload },
        };
        static constexpr std::array Outputs{ cc::Output{ "Value", cc::ArtifactKind::CpuBytes, k_NumberPayload } };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    struct SplitKind
    {
        static constexpr std::string_view Name{ "doc.Split" };
        static constexpr uint32_t Version{ 1 };
        using Params = NoParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, k_NumberPayload },
        };
        static constexpr std::array Outputs
        {
            cc::Output{ "High", cc::ArtifactKind::CpuBytes, k_NumberPayload },
            cc::Output{ "Low", cc::ArtifactKind::CpuBytes, k_NumberPayload },
        };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    // passes its input on, or fails
    struct CheckKind
    {
        static constexpr std::string_view Name{ "doc.Check" };
        static constexpr uint32_t Version{ 1 };
        using Params = NoParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, k_NumberPayload },
        };
        static constexpr std::array Outputs{ cc::Output{ "Value", cc::ArtifactKind::CpuBytes, k_NumberPayload } };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    // Its slot takes another payload, and its other slot a GPU image. Only for refused wires.
    struct PickyKind
    {
        static constexpr std::string_view Name{ "doc.Picky" };
        static constexpr uint32_t Version{ 1 };
        static constexpr cc::GpuUse GpuUsage{ cc::GpuUse::CardOnly };
        using Params = NoParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Text", cc::SlotUse::Optional, cc::ArtifactKind::CpuBytes, "Text" },
            cc::Slot{ "Image", cc::SlotUse::Optional, cc::ArtifactKind::GpuImage },
        };
        static constexpr std::array Outputs{ cc::Output{ "Value", cc::ArtifactKind::CpuBytes } };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    void RegisterDocumentKinds(cc::KindRegistry& registry);
}

namespace foundation::reflect
{
    template<>
    struct Describe<doctest::NumberParams>
    {
        using T = doctest::NumberParams;

        static constexpr std::string_view Name = "doc.NumberParams";
        static constexpr std::tuple Fields
        {
            Field<T, int32_t>{ "Value", &T::Value },
            Field<T, float>{ "Scale", &T::Scale },
        };
    };

    template<>
    struct Describe<doctest::ScaleParams>
    {
        using T = doctest::ScaleParams;

        static constexpr std::string_view Name = "doc.ScaleParams";
        static constexpr std::tuple Fields
        {
            Field<T, int32_t>{ "Factor", &T::Factor },
            Field<T, int32_t>{ "Bias", &T::Bias },
        };
    };

    template<>
    struct Describe<doctest::NoParams>
    {
        static constexpr std::string_view Name = "doc.NoParams";
        static constexpr std::tuple Fields{};
    };
}

#endif // !DIAMOND_DOGS_TEST_DOCUMENT_KINDS_HPP
