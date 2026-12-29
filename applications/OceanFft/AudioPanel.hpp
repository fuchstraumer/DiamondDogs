#pragma once
#ifndef OCEAN_FFT_LOOM_AUDIO_PANEL_HPP
#define OCEAN_FFT_LOOM_AUDIO_PANEL_HPP
#include "EditProposal.hpp"
#include "Inspector.hpp"

namespace ocean_loom
{

class OceanAmbiance;
struct AmbianceSettings;

/** @brief The audio controls: the switch, the volumes, and what each layer plays. Frame thread only. */
class AudioPanel
{
public:
    AudioPanel(AmbianceSettings& ambiance_settings, const OceanAmbiance& ocean_ambiance);

    // the Inspector keeps a reference to the widget registry member
    AudioPanel(const AudioPanel&) = delete;
    AudioPanel& operator=(const AudioPanel&) = delete;

    /** @brief Draws the panel's content into the current window. A dd::ui::FrameScope must be open. */
    void Draw();

private:
    void drawStatus() const;

    AmbianceSettings* settings;
    const OceanAmbiance* ambiance;
    dd::ui::WidgetRegistry widgets;
    dd::ui::Inspector inspector{ widgets };
    dd::ui::ProposalBuffer proposals;
};

}

#endif // !OCEAN_FFT_LOOM_AUDIO_PANEL_HPP
