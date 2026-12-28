#include "AudioPanel.hpp"
#include "OceanAmbiance.hpp"
#include "OceanAmbiance.reflect.hpp"
#include "UiControls.hpp"
#include "reflect/TypeInfo.hpp"
#include <algorithm>
#include <format>
#include <span>

namespace ocean_loom
{

namespace
{
    [[nodiscard]] bool HasFile(const AmbianceLayerState& layer) noexcept;
    void DrawLayer(const AmbianceLayerState& layer);
}

AudioPanel::AudioPanel(AmbianceSettings& ambiance_settings, const OceanAmbiance& ocean_ambiance) :
    settings{ &ambiance_settings },
    ambiance{ &ocean_ambiance }
{
    widgets.RegisterBuiltins();
}

void AudioPanel::Draw()
{
    dd::ui::DrawSectionHeader("Ambiance");

    if (std::ranges::none_of(ambiance->Layers(), &HasFile))
    {
        dd::ui::DrawNote("No sound file. Start OceanFft with --ambiance=<file> and --ambiance-wind=<file>.");
        return;
    }

    proposals.Clear();
    inspector.Draw(1u, "", *settings, proposals, dd::ui::k_NoDecorator);

    for (const dd::ui::EditProposal& proposal : proposals.Proposals())
    {
        // a value outside the described range is refused, and the old one stays
        (void)dd::ui::ApplyEditProposal(foundation::reflect::GetTypeInfo<AmbianceSettings>(), settings, proposal);
    }

    drawStatus();
}

void AudioPanel::drawStatus() const
{
    const audio::AudioStatus status = ambiance->Status();

    if (!status.Playing)
    {
        dd::ui::DrawWarning("The output is stopped. The output log has the reason.");
        return;
    }

    for (const AmbianceLayerState& layer : ambiance->Layers())
    {
        DrawLayer(layer);
    }

    dd::ui::DrawKeyValue("Voices", std::format("{}", status.ActiveVoiceCount), "");
    dd::ui::DrawKeyValue("Engine rate", std::format("{}", status.SampleRate), "Hz");
}

namespace
{
    bool HasFile(const AmbianceLayerState& layer) noexcept
    {
        return !layer.File.empty();
    }

    void DrawLayer(const AmbianceLayerState& layer)
    {
        if (!HasFile(layer))
        {
            dd::ui::DrawNote(std::format("{}: no file", ToString(layer.Layer)));
            return;
        }

        if (layer.Result != audio::AudioResult::Success)
        {
            dd::ui::DrawWarning(std::format("{}: silent. The output log has the reason.", ToString(layer.Layer)));
            return;
        }

        dd::ui::DrawNote(std::format("{}: {}", ToString(layer.Layer), layer.File.filename().string()));
        dd::ui::DrawKeyValue("Length", std::format("{:.1f}", layer.Seconds), "s");
    }
}

}
