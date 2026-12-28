#include "OceanLoomUi.hpp"
#include "AtmosphereLoom.hpp"
#include "CompiledGraph.hpp"
#include "GpuTimers.hpp"
#include "ImGuiModule.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "OceanClock.hpp"
#include "OceanLoomTools.hpp"
#include "OceanSettings.hpp"
#include "OceanSimulation.hpp"
#include "OceanTypes.hpp"
#include "OceanUi.hpp"
#include "SeaState.hpp"
#include "SeaState.reflect.hpp"
#include "SeaStateEditor.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include <cstdint>
#include <imgui.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

namespace ocean_loom
{
    namespace
    {
        constexpr float k_DegreesToRadians = std::numbers::pi_v<float> / 180.0f;
        // Hillaire's sky is valid a little below the horizon, for twilight
        constexpr float k_MinSunElevationDegrees = -6.0f;
        constexpr float k_MaxSunElevationDegrees = 90.0f;
        // the weight of the newest frame in the timing averages
        constexpr double k_TimingSmoothing = 0.05;
        constexpr float k_MinCdlodLevel = 1.0f;
        constexpr float k_MaxCdlodLevel = 14.0f;

        static_assert(static_cast<uint32_t>(ocean::k_SurfaceCascadeCount) == ocean::k_CascadeCount);

        // SeaState and SpectrumParameters are plain floats and integers, so a byte compare finds an edit
        template<typename T>
        [[nodiscard]] bool SameBytes(const T& left, const T& right) noexcept
        {
            return std::memcmp(&left, &right, sizeof(T)) == 0;
        }

        // A combo in a field row, over a list of mode names
        void DrawModeCombo(const char* label, std::span<const std::string_view> mode_names, int32_t& selected_mode)
        {
            const int32_t lastMode = static_cast<int32_t>(mode_names.size()) - 1;
            selected_mode = std::clamp(selected_mode, 0, lastMode);

            const std::string currentName{ mode_names[static_cast<size_t>(selected_mode)] };
            const std::string comboId = std::format("##{}", label);

            ocean::BeginFieldRow(label);

            if (ImGui::BeginCombo(comboId.c_str(), currentName.c_str()))
            {
                for (int32_t index = 0; index <= lastMode; ++index)
                {
                    const std::string modeName{ mode_names[static_cast<size_t>(index)] };
                    const bool selected = index == selected_mode;

                    if (ImGui::Selectable(modeName.c_str(), selected))
                    {
                        selected_mode = index;
                    }
                }

                ImGui::EndCombo();
            }
        }

        // ocean.SeaStatePanel: the hero readout and the heading rose, then the default rows. The readout comes
        // through the decorator's user data
        void DrawSeaStatePanel(const dd::ui::DrawContext& context,
                               const foundation::reflect::TypeInfo& type,
                               const void* value)
        {
            const auto* data = static_cast<const SeaStateDecorationData*>(context.Decorator.UserData);

            if (data != nullptr && data->Readout != nullptr)
            {
                ocean::DrawSeaReadout(*static_cast<const ocean::SeaState*>(value), *data->Readout);
            }

            context.DrawDefaultFields(type, value, context.Decorator);
        }

        // An on/off toggle over a uint32_t flag
        bool DrawFlagToggle(const char* id, std::string_view label, uint32_t& flag)
        {
            bool value = flag != 0u;
            const bool changed = ocean::DrawToggle(id, label, "OFF", "ON", &value);
            flag = value ? 1u : 0u;
            return changed;
        }
    }

    OceanPanel::OceanPanel() noexcept
    {
        widgets.RegisterBuiltins();
        widgets.RegisterTag(foundation::reflect::Describe<ocean::SeaState>::UiWidget, &DrawSeaStatePanel);
        RegisterSeaStateRemaps(widgets.Remaps());
    }

    void OceanPanel::AttachGraph(const loom::Graph& attached_graph)
    {
        graph = &attached_graph;
        passOrder.clear();
        timingAveragesNs.clear();
        frameAverageNs = 0.0;
        lastTimingSubmission = 0u;

        for (const loom::KeyRef& passKey : attached_graph.Compiled().PassKeys())
        {
            passOrder.emplace_back(rhi::HashGpuTimerName(passKey.Name), std::string{ passKey.Name });
        }
    }

    PanelChanges OceanPanel::Draw(const PanelContext& context)
    {
        PanelChanges changes{};
        collectTimings();

        ocean::OceanSettings& settings = context.Settings;
        updateReadout(settings);

        {
            ocean::DrawTelemetryBanner(context.Simulation, context.FrameSeconds, nullptr);

            // the new Sea State tab draws the readout inside its Inspector
            if (currentTab != ocean::TelemetryTab::SeaState || !useInspectorSeaState)
            {
                ocean::DrawSeaReadout(settings.Sea.State, resolved.Readout);
            }

            bool paused = context.Clock.Paused();
            // the Loom app has no snapshot: the control draws, and its request is dropped
            bool snapshotRequested = false;

            if (ocean::DrawSimulationTransportBar(&paused, &settings.Sea.TimeScale, &snapshotRequested, false))
            {
                context.Clock.SetPaused(paused);
            }

            (void)ocean::DrawTelemetryTabs(currentTab);

            switch (currentTab)
            {
            case ocean::TelemetryTab::SeaState:
                drawSeaStateTab(settings, changes);
                break;
            case ocean::TelemetryTab::Surface:
                drawSurfaceTab(context);
                break;
            case ocean::TelemetryTab::Foam:
                drawFoamTab(context, changes);
                break;
            case ocean::TelemetryTab::Physics:
                drawPhysicsTab(settings, changes);
                break;
            case ocean::TelemetryTab::Timings:
                drawTimingsTab();
                break;
            case ocean::TelemetryTab::Scene:
                drawSceneTab(context, changes);
                break;
            case ocean::TelemetryTab::Debug:
                drawDebugTab(context);
                break;
            }
        }

        return changes;
    }

    void OceanPanel::updateReadout(const ocean::OceanSettings& settings)
    {
        const bool stateSame = SameBytes(readoutState, settings.Sea.State);
        const bool baseSame = SameBytes(readoutBase, settings.Sea.SpectrumBase);

        if (readoutValid && stateSame && baseSame)
        {
            return;
        }

        readoutState = settings.Sea.State;
        readoutBase = settings.Sea.SpectrumBase;
        resolved = ocean::ApplySeaState(readoutState, readoutBase);
        readoutValid = true;
    }

    void OceanPanel::collectTimings()
    {
        if (graph == nullptr)
        {
            return;
        }

        const std::optional<rhi::GpuTimingBlock> latest = graph->LatestTimings();

        if (!latest.has_value() || latest->Submission <= lastTimingSubmission)
        {
            return;
        }

        lastTimingSubmission = latest->Submission;

        // a scope that runs more than once in a frame counts once, with its total
        std::unordered_map<uint64_t, double> totals;

        for (const rhi::GpuTiming& timing : latest->Timings)
        {
            totals[timing.Hash] += timing.Nanoseconds;
        }

        for (const auto& [hash, nanoseconds] : totals)
        {
            const auto [average, inserted] = timingAveragesNs.try_emplace(hash, nanoseconds);

            if (!inserted)
            {
                average->second += k_TimingSmoothing * (nanoseconds - average->second);
            }
        }

        if (frameAverageNs <= 0.0)
        {
            frameAverageNs = latest->TopLevelNanoseconds;
        }
        else
        {
            frameAverageNs += k_TimingSmoothing * (latest->TopLevelNanoseconds - frameAverageNs);
        }
    }

    void OceanPanel::drawSeaStateTab(ocean::OceanSettings& settings, PanelChanges& changes)
    {
        (void)ocean::DrawToggle("##sea_state_panel", "Panel", "OLD", "NEW", &useInspectorSeaState);

        if (!useInspectorSeaState)
        {
            drawOldSeaStateTab(settings, changes);
            return;
        }

        ocean::SeaState& seaState = settings.Sea.State;
        bool changed = ocean::DrawPresetSelector(seaState);

        decorationData = SeaStateDecorationData{ &seaState, &resolved.Readout, &resolved.Spectrum };
        proposals.Clear();
        inspector.Draw(1u, "", seaState, proposals, dd::ui::FieldDecorator{ &DecorateSeaState, &decorationData });
        changed = ApplySeaStateProposals(proposals.Proposals(), seaState) || changed;
        changes.SeaState |= changed;
    }

    void OceanPanel::drawOldSeaStateTab(ocean::OceanSettings& settings, PanelChanges& changes)
    {
        ocean::SeaState& seaState = settings.Sea.State;
        const ocean::SeaStateReadout& readout = resolved.Readout;
        const ocean::SpectrumParameters& spectrum = resolved.Spectrum;
        bool changed = false;

        changed |= ocean::DrawPresetSelector(seaState);

        changed |= ocean::DrawSlider("##wind_force", "Wind force", "Beaufort force", &seaState.WindForce, 0.0f, 12.0f,
                                     std::format("Bft {:.1f}", seaState.WindForce),
                                     std::format("{:.1f} m/s", readout.WindSpeed), false);

        changed |= ocean::DrawSlider("##open_water", "Open water", "sheltered 5 km -> full sea", &seaState.Openness,
                                     0.0f, 1.0f, std::format("{:.0f}%", seaState.Openness * 100.0f),
                                     std::format("{:.0f} km", spectrum.Fetch), false);

        changed |= ocean::DrawAngleSlider("##wind_dir", "Wind direction", "travel heading", &seaState.WindDirection,
                                          -180.0f, 180.0f);

        changed |= ocean::DrawSlider("##spread", "Directional spread", "aligned -> confused sea", &seaState.Spread,
                                     0.0f, 1.0f, std::format("{:.2f}", seaState.Spread), "", false);

        changed |= ocean::DrawSlider("##regularity", "Wave regularity", "broad band -> clean groups",
                                     &seaState.Regularity, 0.0f, 1.0f, std::format("{:.2f}", seaState.Regularity),
                                     std::format("gamma {:.1f}", spectrum.PeakingFactor), false);

        changed |= ocean::DrawSlider("##ripple_detail", "Ripple detail", "smooth -> fine capillary",
                                     &seaState.RippleDetail, 0.0f, 1.0f,
                                     std::format("{:.0f}%", seaState.RippleDetail * 100.0f), "", false);

        changed |= ocean::DrawSlider("##water_depth", "Water depth", "shoaling dispersion", &seaState.Depth, 2.0f,
                                     500.0f, std::format("{:.0f}", seaState.Depth), "m", true);

        ocean::DrawSectionLabel("DISTANT SWELL");

        changed |= ocean::DrawSlider("##swell_height", "Swell height", "0 turns swell off", &seaState.SwellHeight,
                                     0.0f, 6.0f, std::format("{:.2f}", seaState.SwellHeight), "m", false);

        changed |= ocean::DrawSlider("##swell_period", "Swell period", "wavelength dispersion", &seaState.SwellPeriod,
                                     5.0f, 20.0f, std::format("{:.1f} s", seaState.SwellPeriod),
                                     std::format("{:.0f} m", readout.SwellWavelength), false);

        changed |= ocean::DrawAngleSlider("##swell_dir", "Swell direction", "distant storm heading",
                                          &seaState.SwellDirection, -180.0f, 180.0f);

        changed |= ocean::DrawSlider("##swell_order", "Swell order", "loose -> parallel crests", &seaState.SwellOrder,
                                     0.0f, 1.0f, std::format("{:.2f}", seaState.SwellOrder), "", false);

        ocean::DrawSectionLabel("AMPLITUDE ENVELOPE");

        changed |= ocean::DrawSlider("##height_scale", "Height scale", "1.0x physical reference",
                                     &seaState.HeightScale, 0.0f, 4.0f, std::format("{:.2f}", seaState.HeightScale),
                                     "x", false);

        changes.SeaState |= changed;
    }

    void OceanPanel::drawSurfaceTab(const PanelContext& context)
    {
        ocean::SeaSettings& sea = context.Settings.Sea;
        ocean::SurfaceSettings& surface = context.Settings.Surface;

        (void)ocean::DrawSlider("##choppiness", "Choppiness", "horizontal Gerstner lambda", &sea.Choppiness, 0.0f,
                                2.0f, std::format("{:.2f}", sea.Choppiness), "lambda", false);

        (void)ocean::DrawSlider("##detail_distance", "Detail distance", "cascade fade multiplier", &surface.LodScale,
                                1.0f, 60.0f, std::format("{:.1f}", surface.LodScale), "x patch", true);

        (void)ocean::DrawSlider("##time_scale", "Time scale", "simulation clock rate", &sea.TimeScale, 0.0f, 4.0f,
                                std::format("{:.2f}", sea.TimeScale), "x", false);

        ocean::DrawSectionLabel("CASCADE BANDS");
        ocean::DrawCascadeBandStrip(context.Simulation.LengthScales, sea.CascadeEnabled);

        (void)ocean::DrawToggle("##rotate_cascades", "Rotate cascades (tiling A/B)", "ALIGNED", "ROTATED",
                                &sea.RotateCascades);

        // the mask pass reruns only when these change: Loom compares the params bytes each frame
        ocean::SeaStateMaskSettings& mask = sea.Mask;
        ocean::DrawSectionLabel("WIND PATCHES (SEA-STATE MASK)");

        (void)ocean::DrawToggle("##mask_enabled", "Wind patches (tiling A/B)", "OFF", "ON", &mask.Enabled);

        (void)ocean::DrawToggle("##mask_billow", "Patch shape", "FBM", "BILLOW", &mask.UseBillow);

        (void)ocean::DrawSlider("##mask_feature", "Patch size", "first octave wavelength", &mask.FeatureSize, 300.0f,
                                4000.0f, std::format("{:.0f}", mask.FeatureSize), "m", false);

        float maskFreqPerKm = 1000.0f / std::max(mask.FeatureSize, 1.0f);
        if (ocean::DrawSlider("##mask_frequency", "Frequency", "first octave frequency (1000 / patch size)",
                              &maskFreqPerKm, 0.1f, 5.0f, std::format("{:.3f}", maskFreqPerKm), "cyc/km", false))
        {
            mask.FeatureSize = 1000.0f / std::max(maskFreqPerKm, 1e-3f);
        }

        float maskOctaves = static_cast<float>(mask.OctaveCount);
        if (ocean::DrawSlider("##mask_octaves", "Octave count", "fractal octaves", &maskOctaves, 1.0f, 8.0f,
                              std::format("{:.0f}", maskOctaves), "", false))
        {
            mask.OctaveCount = static_cast<int32_t>(std::round(maskOctaves));
        }

        (void)ocean::DrawSlider("##mask_lacunarity", "Lacunarity", "frequency multiplier per octave",
                                &mask.Lacunarity, 1.0f, 4.0f, std::format("{:.2f}", mask.Lacunarity), "x", false);

        (void)ocean::DrawSlider("##mask_gain", "Gain", "amplitude multiplier per octave", &mask.Gain, 0.05f, 1.0f,
                                std::format("{:.2f}", mask.Gain), "", false);

        (void)ocean::DrawSlider("##mask_min", "Calmest", "energy scale", &mask.MinEnergy, 0.0f, 1.0f,
                                std::format("{:.2f}", mask.MinEnergy), "x", false);

        (void)ocean::DrawSlider("##mask_max", "Gustiest", "energy scale", &mask.MaxEnergy, 1.0f, 2.0f,
                                std::format("{:.2f}", mask.MaxEnergy), "x", false);

        (void)ocean::DrawSlider("##mask_drift", "Drift", "patch speed along the wind", &mask.DriftSpeed, 0.0f, 15.0f,
                                std::format("{:.1f}", mask.DriftSpeed), "m/s", false);

        (void)ocean::DrawSlider("##mask_anisotropy", "Max anisotropy", "along-wind stretch in steady wind", &mask.Anisotropy,
                                1.0f, 12.0f, std::format("{:.2f}", mask.Anisotropy), "x", false);

        (void)ocean::DrawSlider("##mask_steadiness", "Wind steadiness", "0: short meandering windrows, 1: long straight ones",
                                &mask.WindSteadiness, 0.0f, 1.0f, std::format("{:.2f}", mask.WindSteadiness), "", false);

        ocean::DrawSectionLabel("OCEAN BRDF & SHADING");
        ocean::LightingSettings& lighting = context.Settings.Lighting;

        (void)ocean::DrawSlider("##sun_specular", "Sun specular", "0 turns the sun highlight off",
                                &surface.SunSpecular, 0.0f, 2.0f, std::format("{:.2f}", surface.SunSpecular), "x",
                                false);

        (void)ocean::DrawSlider("##sun_glints", "Sun glints", "stochastic micro-facet sparkle in the sun path",
                                &lighting.SunGlintStrength, 0.0f, 2.0f,
                                std::format("{:.2f}", lighting.SunGlintStrength), "x", false);

        (void)ocean::DrawSlider("##sss_strength", "Subsurface scatter", "forward scattering strength",
                                &lighting.SssStrength, 0.0f, 2.0f, std::format("{:.2f}", lighting.SssStrength), "",
                                false);

        (void)ocean::DrawSlider("##body_reflectance", "Body reflectance", "x open-ocean R_rs",
                                &lighting.BodyReflectanceScale, 0.25f, 4.0f,
                                std::format("{:.2f}", lighting.BodyReflectanceScale), "", false);

        (void)ocean::DrawSlider("##leadr_variance", "LEADR slope scale", "geometric slope variance scale",
                                &surface.LeadrSlopeVarianceScale, 0.0f, 3.0f,
                                std::format("{:.2f}", surface.LeadrSlopeVarianceScale), "", false);

        (void)ocean::DrawToggle("##crest_modulation", "Crest/trough modulation", "OFF", "ON",
                                &surface.UseCrestModulation);

        (void)ocean::DrawSlider("##crest_modulation_strength", "Crest modulation M",
                                "fine slope variance gain per unit 1 - J", &surface.CrestModulationStrength, 0.0f, 2.0f,
                                std::format("{:.2f}", surface.CrestModulationStrength), "", false);

        (void)ocean::DrawSlider("##foam_roughness", "Foam roughness", "whitecap microfacet roughness scale",
                                &surface.FoamRoughnessScale, 0.1f, 3.0f,
                                std::format("{:.2f}", surface.FoamRoughnessScale), "", false);

        ocean::DrawSectionLabel("CDLOD TERRAIN MESH");

        float maxLevel = static_cast<float>(surface.Cdlod.MaxLevel);

        if (ocean::DrawSlider("##cdlod_max_level", "Max level", "quadtree depth: the finest patch is the extent / 2^level",
                              &maxLevel, k_MinCdlodLevel, k_MaxCdlodLevel, std::format("{:.0f}", maxLevel), "", false))
        {
            surface.Cdlod.MaxLevel = static_cast<uint32_t>(std::round(maxLevel));
        }

        (void)ocean::DrawSlider("##lod_distance_scale", "Distance scale", "range multiplier for LOD transitions",
                                &surface.Cdlod.LodDistanceScale, 0.1f, 5.0f,
                                std::format("{:.2f}", surface.Cdlod.LodDistanceScale), "x", false);

        (void)ocean::DrawSlider("##morph_start_ratio", "Morph start ratio",
                                "fraction of range before continuous morphing", &surface.Cdlod.MorphStartRatio, 0.1f,
                                0.95f, std::format("{:.2f}", surface.Cdlod.MorphStartRatio), "", false);
    }

    void OceanPanel::drawFoamTab(const PanelContext& context, PanelChanges& changes)
    {
        ocean::SeaState& seaState = context.Settings.Sea.State;
        ocean::FoamSettingsLoom& foam = context.Settings.Foam;
        ocean::SurfaceSettings& surface = context.Settings.Surface;

        (void)ocean::DrawSlider("##whitecap_threshold", "Breaking threshold",
                                "0: violent breaking only, 1: broad whitecaps", &seaState.WhitecapThreshold, 0.0f,
                                1.0f, std::format("{:.2f}", seaState.WhitecapThreshold), "", false);

        (void)ocean::DrawSlider("##foam_amount", "Foam amount", "0: none, 1: physical reference, 2+: heavy foam",
                                &seaState.FoamAmount, 0.0f, 4.0f, std::format("{:.2f}", seaState.FoamAmount), "x",
                                false);

        (void)ocean::DrawSlider("##crest_sharpness", "Crest sharpness",
                                "0: blobs (determinant), 1: sharp crest lines (eigenvalue)", &seaState.CrestSharpness,
                                0.0f, 1.0f, std::format("{:.2f}", seaState.CrestSharpness), "", false);

        // the per-cascade foam weights stay in OceanSettings (and the agent tools), not in the panel
        ocean::DrawSectionLabel("PERSISTENT FOAM");

        (void)DrawFlagToggle("##persistent_foam", "Persistent foam", foam.Enabled);

        (void)ocean::DrawSlider("##foam_threshold_raise", "Threshold raise",
                                "how far old foam raises the breaking threshold", &foam.ThresholdRaise, 0.0f, 0.5f,
                                std::format("{:.2f}", foam.ThresholdRaise), "", false);

        (void)ocean::DrawSlider("##foam_decay", "Decay time", "seconds for foam to fall to 1/e", &foam.DecayTime, 0.1f,
                                20.0f, std::format("{:.2f}", foam.DecayTime), "s", false);

        (void)ocean::DrawSlider("##foam_gain", "Persistence gain",
                                "1: stored foam is the coverage averaged over the decay time, higher saturates",
                                &foam.PersistenceGain, 0.0f, 8.0f, std::format("{:.2f}", foam.PersistenceGain), "x",
                                false);

        (void)ocean::DrawSlider("##foam_residual", "Residual amount",
                                "area of old foam per unit of stored foam: 4 draws 40 % where 0.1 is stored",
                                &foam.ResidualAmount, 0.0f, 8.0f, std::format("{:.2f}", foam.ResidualAmount), "x",
                                false);

        (void)ocean::DrawSlider("##foam_residual_softness", "Dissolve softness",
                                "edge width of the residual foam as it dissolves", &foam.ResidualSoftness, 0.01f, 1.0f,
                                std::format("{:.2f}", foam.ResidualSoftness), "", false);

        (void)ocean::DrawSlider("##foam_texture_scale", "Foam texture scale", "meters per tile of the foam texture",
                                &foam.TextureTileSize, 0.5f, 20.0f, std::format("{:.2f}", foam.TextureTileSize), "m",
                                false);

        (void)ocean::DrawSlider("##foam_wind_drift", "Wind drift", "foam speed as a fraction of wind speed",
                                &foam.WindDrift, 0.0f, 0.2f, std::format("{:.3f}", foam.WindDrift), "", false);

        if (ImGui::Button("Rebuild foam"))
        {
            changes.FoamRebuild = true;
        }

        ocean::DrawSectionLabel("LOOKDEV");

        (void)ocean::DrawSlider("##underwater_foam", "Underwater foam",
                                "tints the water under the foam and removes its specular", &surface.UnderwaterFoam,
                                0.0f, 2.0f, std::format("{:.2f}", surface.UnderwaterFoam), "x", false);

        (void)ocean::DrawSlider("##foam_albedo", "Foam albedo", "gain on the brightness of the foam texture",
                                &surface.FoamAlbedoGain, 0.0f, 4.0f, std::format("{:.2f}", surface.FoamAlbedoGain),
                                "x", false);

        (void)ocean::DrawSlider("##foam_normal", "Foam normal", "how far the foam texture bends the surface normal",
                                &surface.FoamNormalStrength, 0.0f, 2.0f,
                                std::format("{:.2f}", surface.FoamNormalStrength), "x", false);
    }

    void OceanPanel::drawPhysicsTab(ocean::OceanSettings& settings, PanelChanges& changes)
    {
        // the inspector shows the resolved spectrum and edits only the fields the sea state does not own
        ocean::SpectrumParameters edited = resolved.Spectrum;

        if (!ocean::DrawSpectrumPhysicsInspector(edited))
        {
            return;
        }

        ocean::SpectrumParameters& base = settings.Sea.SpectrumBase;
        base.EnergySpectrumModel = edited.EnergySpectrumModel;
        base.DirectionalSpreadingMode = edited.DirectionalSpreadingMode;
        base.NoiseSeed = edited.NoiseSeed;
        changes.SeaState = true;
    }

    void OceanPanel::drawTimingsTab()
    {
        ocean::DrawSectionLabel("GPU TIMINGS");

        if (graph == nullptr || timingAveragesNs.empty())
        {
            ocean::DrawNote("No pass timings yet. Loom records them in Debug and RelWithDebInfo builds.");
            return;
        }

        ocean::DrawKeyValue("Frame (GPU busy)", std::format("{:.3f}", frameAverageNs / 1.0e6), "ms");

        constexpr ImGuiTableFlags k_TableFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp;

        if (!ImGui::BeginTable("##loom_pass_timings", 2, k_TableFlags))
        {
            return;
        }

        ImGui::TableSetupColumn("Pass", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("ms", ImGuiTableColumnFlags_WidthFixed);

        for (const auto& [hash, name] : passOrder)
        {
            const auto average = timingAveragesNs.find(hash);

            if (average == timingAveragesNs.end())
            {
                continue;
            }

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(name.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%.3f", average->second / 1.0e6);
        }

        ImGui::EndTable();
    }

    void OceanPanel::drawSceneTab(const PanelContext& context, PanelChanges& changes)
    {
        ocean::OceanSettings& settings = context.Settings;
        ocean::LightingSettings& lighting = settings.Lighting;
        ocean::SurfaceSettings& surface = settings.Surface;
        ocean::TemporalSettings& temporal = settings.Temporal;
        ocean::AtmosphereSettings& atmosphere = settings.Atmosphere;
        ExposureToolSettings& exposure = context.Exposure;

        (void)ocean::DrawSlider("##seabed_depth", "Seabed depth", "absorption floor", &settings.Sea.SeabedDepth, 1.0f,
                                200.0f, std::format("{:.1f}", settings.Sea.SeabedDepth), "m", true);

        float sunElevationDeg = lighting.SunElevation / k_DegreesToRadians;

        if (ocean::DrawSlider("##sun_elevation", "Sun elevation", "horizon -> zenith", &sunElevationDeg,
                              k_MinSunElevationDegrees, k_MaxSunElevationDegrees,
                              std::format("{:.1f}", sunElevationDeg), "deg", false))
        {
            lighting.SunElevation = sunElevationDeg * k_DegreesToRadians;
        }

        float sunAzimuthDeg = lighting.SunAzimuth / k_DegreesToRadians;

        if (ocean::DrawAngleSlider("##sun_azimuth", "Sun azimuth", "solar heading", &sunAzimuthDeg, -180.0f, 180.0f))
        {
            lighting.SunAzimuth = sunAzimuthDeg * k_DegreesToRadians;
        }

        ocean::DrawSectionLabel("DEFERRED & TEMPORAL");
        (void)ocean::DrawToggle("##use_bruneton", "Atmosphere sky", "CONSTANT", "ON", &lighting.UseBrunetonAtmosphere);
        (void)ocean::DrawToggle("##use_spec_aa", "Specular AA", "OFF", "ON", &surface.UseSpecularAa);
        (void)ocean::DrawSlider("##spec_aa_str", "Spec AA str", "variance filter", &surface.SpecularAaStrength, 0.0f,
                                4.0f, std::format("{:.2f}", surface.SpecularAaStrength), "", false);
        (void)ocean::DrawToggle("##use_taa", "Temporal AA", "OFF", "ON", &temporal.UseTaa);
        (void)ocean::DrawSlider("##taa_alpha", "TAA alpha", "blend rate", &temporal.TaaBlendAlpha, 0.01f, 0.5f,
                                std::format("{:.2f}", temporal.TaaBlendAlpha), "", false);
        (void)ocean::DrawSlider("##ssr_int", "SSR intensity", "crest reflections", &lighting.SsrIntensity, 0.0f, 2.0f,
                                std::format("{:.2f}", lighting.SsrIntensity), "", false);

        ocean::DrawSectionLabel("EXPOSURE");
        (void)ocean::DrawToggle("##auto_exp", "Auto exposure", "OFF", "ON", &exposure.Auto);
        (void)ocean::DrawSlider("##auto_exp_speed", "Adaptation speed", "auto exposure rate",
                                &temporal.AutoExposureSpeed, 0.05f, 10.0f,
                                std::format("{:.2f}", temporal.AutoExposureSpeed), "x", true);
        (void)ocean::DrawSlider("##exposure_ev", "Exposure EV", "stops of exposure compensation", &exposure.Ev, -6.0f,
                                6.0f, std::format("{:+.1f}", exposure.Ev), "EV", false);

        ocean::DrawSectionLabel("ATMOSPHERE (HILLAIRE 2020)");
        bool atmosphereChanged = false;
        atmosphereChanged |= ocean::DrawSlider("##rayleigh", "Rayleigh scale", "air molecule scattering",
                                               &atmosphere.RayleighScale, 0.0f, 4.0f,
                                               std::format("{:.2f}", atmosphere.RayleighScale), "x", false);
        atmosphereChanged |= ocean::DrawSlider("##mie", "Mie scale", "aerosol scattering", &atmosphere.MieScale, 0.0f,
                                               8.0f, std::format("{:.2f}", atmosphere.MieScale), "x", false);
        atmosphereChanged |= ocean::DrawSlider("##ozone", "Ozone scale", "ozone absorption", &atmosphere.OzoneScale,
                                               0.0f, 4.0f, std::format("{:.2f}", atmosphere.OzoneScale), "x", false);
        atmosphereChanged |= ocean::DrawSlider("##mie_g", "Mie anisotropy", "forward scattering of aerosols",
                                               &atmosphere.MieAnisotropy, -0.8f, 0.95f,
                                               std::format("{:.2f}", atmosphere.MieAnisotropy), "g", false);
        atmosphereChanged |= ocean::DrawSlider("##ground_albedo", "Ground albedo", "light the ground sends back up",
                                               &atmosphere.GroundAlbedo, 0.0f, 1.0f,
                                               std::format("{:.2f}", atmosphere.GroundAlbedo), "", false);
        atmosphereChanged |= ocean::DrawSlider("##aerial_distance", "Aerial perspective", "farthest froxel distance",
                                               &atmosphere.AerialPerspectiveMaxDistanceKm, 1.0f, 128.0f,
                                               std::format("{:.0f}", atmosphere.AerialPerspectiveMaxDistanceKm),
                                               "km", true);
        atmosphereChanged |= ocean::DrawSlider("##solar_illuminance", "Solar illuminance", "sun irradiance scale",
                                               &atmosphere.SolarIlluminance, 0.0f, 40.0f,
                                               std::format("{:.1f}", atmosphere.SolarIlluminance), "", false);
        atmosphereChanged |= ocean::DrawSlider("##sun_disk", "Sun disk", "sun disk brightness multiplier",
                                               &atmosphere.SunDiskMultiplier, 0.0f, 100.0f,
                                               std::format("{:.0f}", atmosphere.SunDiskMultiplier), "x", false);
        changes.Atmosphere |= atmosphereChanged;

        (void)ocean::DrawSlider("##sky_intensity", "Sky intensity", "radiance multiplier", &lighting.SkyIntensityScale,
                                0.0f, 10.0f, std::format("{:.2f}", lighting.SkyIntensityScale), "x", false);

        (void)ocean::DrawSlider("##seabed_roughness", "Seabed roughness", "sand microfacet roughness scale",
                                &surface.SeabedRoughnessScale, 0.1f, 3.0f,
                                std::format("{:.2f}", surface.SeabedRoughnessScale), "", false);

        ocean::DrawNote("Left drag: orbit   |   Wheel: zoom");
    }

    void OceanPanel::drawDebugTab(const PanelContext& context)
    {
        ocean::DebugSettings& debug = context.Settings.Debug;

        ocean::DrawSectionLabel("SURFACE & SHADING DEBUG");
        DrawModeCombo("Surface debug", SurfaceDebugModeNames(), debug.SurfaceDebugMode);

        if (debug.SurfaceDebugMode != 0)
        {
            if (ImGui::Button("Reset surface debug"))
            {
                debug.SurfaceDebugMode = 0;
            }
        }

        (void)ocean::DrawToggle("##debug_spec_aa", "Specular AA", "OFF", "ON", &context.Settings.Surface.UseSpecularAa);
        (void)ocean::DrawToggle("##debug_taa", "Temporal AA", "OFF", "ON", &context.Settings.Temporal.UseTaa);
        (void)ocean::DrawToggle("##debug_repeatable", "Repeatable frames", "OFF", "ON",
                                &context.Settings.Temporal.RepeatableFrames);
        (void)ocean::DrawToggle("##debug_freeze_lod", "Freeze LOD & culling", "LIVE", "FROZEN",
                                &debug.FreezeLodAndCulling);

        ocean::DrawSectionLabel("CASCADE BANDS");
        ocean::DrawCascadeBandStrip(context.Simulation.LengthScales, context.Settings.Sea.CascadeEnabled);

        ocean::DrawSectionLabel("DEFERRED PASS DEBUG");
        DrawModeCombo("Atmosphere debug", AtmosphereDebugModeNames(), debug.AtmosphereDebugMode);
        DrawModeCombo("SSR debug", SsrDebugModeNames(), debug.SsrDebugMode);
    }
}
