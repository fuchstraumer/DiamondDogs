#include "SeaStateEditor.hpp"
#include "SeaState.reflect.hpp"
#include "reflect/TypeInfo.hpp"
#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>

namespace ocean_loom
{
    namespace
    {
        constexpr double k_Gravity = 9.81;
        // the old panel's swell period slider was 5 to 20 s
        constexpr double k_MinSwellLength = 40.0;
        constexpr double k_MaxSwellLength = 625.0;
        // Wave order 0 to 1 maps onto these lines; each passes through its SeaState default at 0.5
        constexpr double k_SpreadAtLoose = 0.4;
        constexpr double k_RegularityAtOrdered = 0.8;
        // a height scale this close to 1 counts as physical
        constexpr double k_PhysicalTolerance = 0.005;

        const WaveOrderRemap k_WaveOrder{};
        const SwellLengthRemap k_SwellLength{};
    }

    std::string_view WaveOrderRemap::Name() const noexcept
    {
        return k_WaveOrderRemap;
    }

    dd::ui::RemapControl WaveOrderRemap::Control() const noexcept
    {
        return dd::ui::RemapControl
        {
            .Label = "Wave order",
            .Doc = "0: a loose, confused sea. 1: long, regular, parallel crests. Sets spread, regularity and swell "
                   "order (Advanced)",
            .Unit = {},
            .Format = "%.2f",
            .Tint = {},
            .Min = 0.0,
            .Max = 1.0,
        };
    }

    double WaveOrderRemap::Read(const void* object) const noexcept
    {
        const auto& state = *static_cast<const ocean::SeaState*>(object);
        const double fromSpread = (k_SpreadAtLoose - static_cast<double>(state.Spread)) / k_SpreadAtLoose;
        const double fromRegularity = static_cast<double>(state.Regularity) / k_RegularityAtOrdered;
        const double fromSwellOrder = static_cast<double>(state.SwellOrder);
        return std::clamp((fromSpread + fromRegularity + fromSwellOrder) / 3.0, 0.0, 1.0);
    }

    int32_t WaveOrderRemap::Write(double control_value,
                                  const void* /*object*/,
                                  std::span<dd::ui::RemapWrite> writes) const noexcept
    {
        if (writes.size() < 3)
        {
            return 0;
        }

        const double order = std::clamp(control_value, 0.0, 1.0);
        writes[0] = dd::ui::RemapWrite{ "Spread", k_SpreadAtLoose * (1.0 - order) };
        writes[1] = dd::ui::RemapWrite{ "Regularity", k_RegularityAtOrdered * order };
        writes[2] = dd::ui::RemapWrite{ "SwellOrder", order };
        return 3;
    }

    std::string_view SwellLengthRemap::Name() const noexcept
    {
        return k_SwellLengthRemap;
    }

    dd::ui::RemapControl SwellLengthRemap::Control() const noexcept
    {
        return dd::ui::RemapControl
        {
            .Label = "Length",
            .Doc = "The swell's wavelength in deep water, crest to crest. Sets the swell period",
            .Unit = "m",
            .Format = "%.0f",
            .Tint = "Ocean.Swell",
            .Min = k_MinSwellLength,
            .Max = k_MaxSwellLength,
        };
    }

    double SwellLengthRemap::Read(const void* object) const noexcept
    {
        const double period = static_cast<double>(static_cast<const ocean::SeaState*>(object)->SwellPeriod);
        return k_Gravity * period * period / (2.0 * std::numbers::pi);
    }

    int32_t SwellLengthRemap::Write(double control_value,
                                    const void* /*object*/,
                                    std::span<dd::ui::RemapWrite> writes) const noexcept
    {
        if (writes.empty())
        {
            return 0;
        }

        const double length = std::max(control_value, 1.0);
        writes[0] = dd::ui::RemapWrite{ "SwellPeriod", std::sqrt(2.0 * std::numbers::pi * length / k_Gravity) };
        return 1;
    }

    void RegisterSeaStateRemaps(dd::ui::RemapRegistry& remaps)
    {
        constexpr std::string_view typeName = foundation::reflect::Describe<ocean::SeaState>::Name;
        remaps.Register(typeName, "Openness", k_WaveOrder);
        remaps.Register(typeName, "SwellHeight", k_SwellLength);
    }

    std::optional<dd::ui::FieldDecoration> DecorateSeaState(std::string_view field_path, const void* user_data)
    {
        const auto* data = static_cast<const SeaStateDecorationData*>(user_data);

        if (data == nullptr || data->State == nullptr || data->Readout == nullptr || data->Spectrum == nullptr)
        {
            return std::nullopt;
        }

        if (field_path == "WindForce")
        {
            return dd::ui::FieldDecoration{ std::format("{:.1f} m/s", data->Readout->WindSpeed), {}, false };
        }

        if (field_path == "Openness")
        {
            return dd::ui::FieldDecoration{ std::format("fetch {:.0f} km", data->Spectrum->Fetch), {}, false };
        }

        if (field_path == "Regularity")
        {
            return dd::ui::FieldDecoration{ std::format("\xCE\xB3 {:.1f}", data->Spectrum->PeakingFactor), {}, false };
        }

        if (field_path == k_SwellLengthRemap)
        {
            return dd::ui::FieldDecoration{ std::format("T {:.1f} s", data->State->SwellPeriod), {}, false };
        }

        if (field_path == "HeightScale"
            && std::abs(static_cast<double>(data->State->HeightScale) - 1.0) >= k_PhysicalTolerance)
        {
            return dd::ui::FieldDecoration{ {}, "Not physical: 1.00 is the measured sea", true };
        }

        return std::nullopt;
    }

    bool ApplySeaStateProposals(std::span<const dd::ui::EditProposal> proposals, ocean::SeaState& state)
    {
        const foundation::reflect::TypeInfo& type = foundation::reflect::GetTypeInfo<ocean::SeaState>();
        bool applied = false;

        for (const dd::ui::EditProposal& proposal : proposals)
        {
            applied = dd::ui::ApplyEditProposal(type, &state, proposal) || applied;
        }

        return applied;
    }
}
