#pragma once
#ifndef OCEAN_FFT_LOOM_AUDIO_PANEL_HPP
#define OCEAN_FFT_LOOM_AUDIO_PANEL_HPP
#include "EditProposal.hpp"
#include "Inspector.hpp"
#include <string>

namespace audio
{
    class AudioSystem;
    struct AudioSettings;
}

namespace ocean_loom
{

/** @brief The audio controls: the ambiance loop's switch and volume, and what the output does. Frame thread only. */
class AudioPanel
{
public:
    /** @brief An empty `loop_name` means that no loop was asked for. */
    AudioPanel(audio::AudioSettings& audio_settings, const audio::AudioSystem& audio_system, std::string loop_name);

    // the Inspector keeps a reference to the widget registry member
    AudioPanel(const AudioPanel&) = delete;
    AudioPanel& operator=(const AudioPanel&) = delete;

    /** @brief Draws the panel's content into the current window. A dd::ui::FrameScope must be open. */
    void Draw();

private:
    void drawStatus() const;

    audio::AudioSettings* settings;
    const audio::AudioSystem* system;
    std::string loopName;
    dd::ui::WidgetRegistry widgets;
    dd::ui::Inspector inspector{ widgets };
    dd::ui::ProposalBuffer proposals;
};

}

#endif // !OCEAN_FFT_LOOM_AUDIO_PANEL_HPP
