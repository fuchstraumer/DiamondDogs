#pragma once
#ifndef OCEAN_FFT_LOOM_OCEAN_LOOM_UI_HPP
#define OCEAN_FFT_LOOM_OCEAN_LOOM_UI_HPP
// the old app's widget library, one folder up
#include "OceanUi.hpp"
#include "EditProposal.hpp"
#include "Inspector.hpp"
#include "SeaState.hpp"
#include "SeaStateEditor.hpp"
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace loom
{
    class Graph;
}

namespace ocean
{
    class OceanClock;
    struct OceanSettings;
    struct OceanSimulationSettings;
}

namespace ocean_loom
{
    struct ExposureToolSettings;

    struct PanelContext
    {
        ocean::OceanSettings& Settings;
        ocean::OceanClock& Clock;
        ExposureToolSettings& Exposure;
        // the IFFT size, the wave size and the length scales, for the banner and the cascade labels
        const ocean::OceanSimulationSettings& Simulation;
        // the smoothed time of one frame, for the banner. The frame loop sets it
        float FrameSeconds{ 0.0f };
    };

    // What the panel changed this frame that needs work outside the per-frame constants
    struct PanelChanges
    {
        bool SeaState{ false };
        bool Atmosphere{ false };
        bool FoamRebuild{ false };
    };

    // The old OceanFft telemetry panel (OceanUi's widgets and tabs), on OceanSettings. Frame thread only.
    class OceanPanel
    {
    public:
        OceanPanel() noexcept;

        // the Inspector keeps a reference to the widget registry member
        OceanPanel(const OceanPanel&) = delete;
        OceanPanel& operator=(const OceanPanel&) = delete;

        // Reads the pass names for the timings tab. Call again after the graph is built again
        void AttachGraph(const loom::Graph& graph);

        // Draws the panel's content into the current window. A dd::ui::FrameScope must be open
        [[nodiscard]] PanelChanges Draw(const PanelContext& context);

    private:
        void updateReadout(const ocean::OceanSettings& settings);
        void collectTimings();

        void drawSeaStateTab(ocean::OceanSettings& settings, PanelChanges& changes);
        void drawOldSeaStateTab(ocean::OceanSettings& settings, PanelChanges& changes);
        void drawSurfaceTab(const PanelContext& context);
        void drawFoamTab(const PanelContext& context, PanelChanges& changes);
        void drawPhysicsTab(ocean::OceanSettings& settings, PanelChanges& changes);
        void drawTimingsTab();
        void drawSceneTab(const PanelContext& context, PanelChanges& changes);
        void drawDebugTab(const PanelContext& context);

        const loom::Graph* graph{ nullptr };
        ocean::TelemetryTab currentTab{ ocean::TelemetryTab::SeaState };

        // the Sea State tab on EditorUi's Inspector. The old tab stays behind this toggle until she accepts the
        // new one
        bool useInspectorSeaState{ true };
        dd::ui::WidgetRegistry widgets;
        dd::ui::Inspector inspector{ widgets };
        dd::ui::ProposalBuffer proposals;
        SeaStateDecorationData decorationData{};

        // the readout is measured again only when the sea state or the spectrum base changed
        ocean::SeaState readoutState{};
        ocean::SpectrumParameters readoutBase{};
        ocean::SeaStateResult resolved{};
        bool readoutValid{ false };

        // the graph's passes in their compiled order, with the hash their timer scope has
        std::vector<std::pair<uint64_t, std::string>> passOrder;
        std::unordered_map<uint64_t, double> timingAveragesNs;
        double frameAverageNs{ 0.0 };
        uint64_t lastTimingSubmission{ 0u };
    };
}

#endif // !OCEAN_FFT_LOOM_OCEAN_LOOM_UI_HPP
