#pragma once
#ifndef OCEAN_FFT_SEA_STATE_EDITOR_HPP
#define OCEAN_FFT_SEA_STATE_EDITOR_HPP
#include "EditProposal.hpp"
#include "Inspector.hpp"
#include "Remap.hpp"
#include "SeaState.hpp"
#include <optional>
#include <span>
#include <string_view>

// The Sea State editor's pieces that need no window: the remaps, the decorations and the apply step. The drawer
// that draws the readout lives in OceanLoomUi.cpp, because it uses OceanUi.
namespace ocean_loom
{
    inline constexpr std::string_view k_WaveOrderRemap{ "ocean.WaveOrder" };
    inline constexpr std::string_view k_SwellLengthRemap{ "ocean.SwellLength" };

    /** @brief One control from loose to ordered waves. It sets Spread, Regularity and SwellOrder on lines through
     *  their defaults, so that 0.5 gives the default sea. */
    class WaveOrderRemap final : public dd::ui::Remap
    {
    public:
        [[nodiscard]] std::string_view Name() const noexcept final;
        [[nodiscard]] dd::ui::RemapControl Control() const noexcept final;
        [[nodiscard]] double Read(const void* object) const noexcept final;
        [[nodiscard]] int32_t Write(double control_value,
                                    const void* object,
                                    std::span<dd::ui::RemapWrite> writes) const noexcept final;
    };

    /** @brief The swell's deep-water wavelength in meters, which sets SwellPeriod (L = g T^2 / 2 pi). */
    class SwellLengthRemap final : public dd::ui::Remap
    {
    public:
        [[nodiscard]] std::string_view Name() const noexcept final;
        [[nodiscard]] dd::ui::RemapControl Control() const noexcept final;
        [[nodiscard]] double Read(const void* object) const noexcept final;
        [[nodiscard]] int32_t Write(double control_value,
                                    const void* object,
                                    std::span<dd::ui::RemapWrite> writes) const noexcept final;
    };

    // registers both remaps for ocean.SeaState: Wave order after Openness, Swell length after SwellHeight
    void RegisterSeaStateRemaps(dd::ui::RemapRegistry& remaps);

    /** @brief What the decorator reads. The panel owns it, and it lives across the Inspector's draw. */
    struct SeaStateDecorationData
    {
        const ocean::SeaState* State{ nullptr };
        const ocean::SeaStateReadout* Readout{ nullptr };
        const ocean::SpectrumParameters* Spectrum{ nullptr };
    };

    // a dd::ui::FieldDecoratorFn; user_data is a SeaStateDecorationData
    [[nodiscard]] std::optional<dd::ui::FieldDecoration> DecorateSeaState(std::string_view field_path,
                                                                          const void* user_data);

    /** @brief Applies the Inspector's proposals to the sea state. Returns true when one applied: the caller sets
     *  PanelChanges::SeaState from it. */
    [[nodiscard]] bool ApplySeaStateProposals(std::span<const dd::ui::EditProposal> proposals,
                                              ocean::SeaState& state);
}

#endif // !OCEAN_FFT_SEA_STATE_EDITOR_HPP
