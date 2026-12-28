#include "AudioPanel.hpp"
#include "AudioSettings.hpp"
#include "AudioSettings.reflect.hpp"
#include "AudioSystem.hpp"
#include "UiControls.hpp"
#include "reflect/TypeInfo.hpp"
#include <format>
#include <utility>

namespace ocean_loom
{

AudioPanel::AudioPanel(audio::AudioSettings& audio_settings,
                       const audio::AudioSystem& audio_system,
                       std::string loop_name) :
    settings{ &audio_settings },
    system{ &audio_system },
    loopName{ std::move(loop_name) }
{
    widgets.RegisterBuiltins();
}

void AudioPanel::Draw()
{
    dd::ui::DrawSectionHeader("Ambiance");

    if (loopName.empty())
    {
        dd::ui::DrawNote("No sound file. Start OceanFft with --ambiance=<file>.");
        return;
    }

    proposals.Clear();
    inspector.Draw(1u, "", *settings, proposals, dd::ui::k_NoDecorator);

    for (const dd::ui::EditProposal& proposal : proposals.Proposals())
    {
        // a value outside the described range is refused, and the old one stays
        (void)dd::ui::ApplyEditProposal(foundation::reflect::GetTypeInfo<audio::AudioSettings>(), settings, proposal);
    }

    drawStatus();
}

void AudioPanel::drawStatus() const
{
    const audio::AudioStatus status = system->Status();
    dd::ui::DrawNote(loopName);

    if (!status.Playing)
    {
        dd::ui::DrawWarning("The output is stopped. The output log has the reason.");
        return;
    }

    const double seconds = static_cast<double>(status.LoopFrameCount) / static_cast<double>(status.SampleRate);
    dd::ui::DrawKeyValue("Length", std::format("{:.1f}", seconds), "s");
    dd::ui::DrawKeyValue("Engine rate", std::format("{}", status.SampleRate), "Hz");
}

}
