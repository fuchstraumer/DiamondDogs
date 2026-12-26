#include "StartEditorUi.hpp"
#include "ImGuiModule.hpp"
#include "OutputLog.hpp"
#include "PlanetConstants.hpp"
#include "SimRunRunner.hpp"
#include "SphereContinents.hpp"
#include "SphereNoise.hpp"
#include "SphereOptions.hpp"
#include "SphereTypes.hpp"
#include "StartPreviewMap.hpp"
#include "UiControls.hpp"
#include "UiFrame.hpp"
#include "UiLayout.hpp"
#include "UiTheme.hpp"
#include "Units.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace planet::start_editor
{
namespace
{
    constexpr const char* k_DialsWindow = "Start Dials";
    constexpr const char* k_MapWindow = "Planet Map";
    constexpr const char* k_LogWindow = "Output Log";
    constexpr int32_t k_LogCapacity = 1024;
    constexpr double k_PollIntervalSec = 0.20;
    constexpr double k_PlaybackFps = 10.0;

    void BuildDefaultLayout(uint32_t dockspace_id, float width, float height);
    bool DrawDialRow(const char* id,
                     std::string_view label,
                     std::string_view doc,
                     std::string_view format,
                     std::string_view unit,
                     double min_val,
                     double max_val,
                     double default_val,
                     uint32_t tint,
                     double& io_value);
    bool DrawIntDialRow(const char* id,
                        std::string_view label,
                        std::string_view doc,
                        int32_t min_val,
                        int32_t max_val,
                        int32_t default_val,
                        uint32_t tint,
                        int32_t& io_value);
}

StartEditorUi::StartEditorUi(const ImGuiFontSet& font_set,
                             std::filesystem::path continuum_exe,
                             std::filesystem::path capture_root) :
    fonts{ &font_set },
    continuumExe{ std::move(continuum_exe) },
    captureRoot{ std::move(capture_root) },
    theme{ dd::ui::MakeEditorTheme() },
    log{ k_LogCapacity },
    options{ continuum::sphere::DefaultRunOptions() },
    defaults{ continuum::sphere::DefaultRunOptions() }
{
    options.Order = 5u;
    options.Seed = 804129517u;
    options.Planet.Water.Water = planet::Quantity<planet::MassUnit>{ waterOceans, planet::MassUnit::EarthOcean };
    options.World = planet::MakePlanetConstants(options.Planet);
    defaults.Order = 5u;
    defaults.Seed = 804129517u;
    defaults.Planet.Water.Water = planet::Quantity<planet::MassUnit>{ waterOceans, planet::MassUnit::EarthOcean };
    defaults.World = planet::MakePlanetConstants(defaults.Planet);

    dataColors.Set("Start.Outline", IM_COL32(104, 198, 168, 255));
    dataColors.Set("Start.Craton", IM_COL32(236, 186, 112, 255));
    dataColors.Set("Start.Sim", IM_COL32(142, 176, 255, 255));
    dataColors.Set("Log.Warning", IM_COL32(236, 186, 112, 255));

    previewRgba.resize(static_cast<size_t>(k_PreviewWidth) * static_cast<size_t>(k_PreviewHeight) * 4u, 0u);
    Log(dd::ui::LogLevel::Info, "PlanetStartEditor ready. Drag any dial to redraw the start state live.");
}

StartEditorUi::~StartEditorUi()
{
    runner.Stop();

    if (previewTexture != nullptr)
    {
        ImGui::UnregisterUserTexture(previewTexture);
        previewTexture->SetStatus(ImTextureStatus_WantDestroy);
        previewTexture = nullptr;
    }

    if (simFrameTexture != nullptr)
    {
        ImGui::UnregisterUserTexture(simFrameTexture);
        simFrameTexture->SetStatus(ImTextureStatus_WantDestroy);
        simFrameTexture = nullptr;
    }
}

void StartEditorUi::Draw()
{
    lastTimeSeconds = timeSeconds;
    timeSeconds = ImGui::GetTime();
    const double dtSec = std::max(timeSeconds - lastTimeSeconds, 0.0);

    updateSimPolling();

    if (playingFrames && viewportMode == ViewportMode::SimFrames && !simFrames.empty())
    {
        playbackAccumSec += dtSec;
        const double stepSec = 1.0 / k_PlaybackFps;

        if (playbackAccumSec >= stepSec)
        {
            playbackAccumSec -= stepSec;
            selectedFrame = (selectedFrame + 1) % static_cast<int32_t>(simFrames.size());
        }
    }

    if (previewDirty)
    {
        rebuildPreviewTexture();
        previewDirty = false;
        seaLevelDirty = false;
    }
    else if (seaLevelDirty)
    {
        preview.UpdateSeaLevel(options.World.WaterVolumeKm3);
        preview.RenderToRgba(previewLayer, previewRgba);
        uploadRgbaToTexture(previewTexture, k_PreviewWidth, k_PreviewHeight, previewRgba);
        seaLevelDirty = false;
    }

    if (viewportMode == ViewportMode::SimFrames && selectedFrame >= 0 && selectedFrame != loadedFrame)
    {
        loadSelectedSimFrame();
    }

    const ImGuiStyle& style = ImGui::GetStyle();
    const dd::ui::Frame frame
    {
        .Theme = &theme,
        .Fonts = fonts,
        .DataColors = &dataColors,
        .Proposals = nullptr,
        .DpiScale = style.FontScaleMain * style.FontScaleDpi,
        .TimeSeconds = timeSeconds,
    };
    const dd::ui::FrameScope frameScope{ frame };
    dd::ui::ApplyImGuiTheme(theme);

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImGuiID dockspaceId = ImHashStr("PlanetStartEditor.Dockspace");

    if (!layoutBuilt)
    {
        const ImGuiDockNode* node = ImGui::DockBuilderGetNode(dockspaceId);

        if (node == nullptr || node->IsLeafNode())
        {
            BuildDefaultLayout(dockspaceId, viewport->WorkSize.x, viewport->WorkSize.y);
        }

        layoutBuilt = true;
    }

    (void)ImGui::DockSpaceOverViewport(dockspaceId, viewport, ImGuiDockNodeFlags_None, nullptr);

    drawDialsPanel();
    drawMapPanel();
    drawLogPanel();
}

void StartEditorUi::Log(dd::ui::LogLevel level, std::string_view text)
{
    log.Write(level, timeSeconds, text);
}

void StartEditorUi::drawDialsPanel()
{
    if (!ImGui::Begin(k_DialsWindow, nullptr, ImGuiWindowFlags_None))
    {
        ImGui::End();
        return;
    }

    bool changed = false;
    const uint32_t outlineTint = dataColors.Get("Start.Outline");
    const uint32_t cratonTint = dataColors.Get("Start.Craton");

    drawPresetRow();
    ImGui::Spacing();

    if (dd::ui::DrawSectionFold("Seed & Grid", true))
    {
        {
            ImGui::PushID("seed_row");
            const dd::ui::PropertyRow row(dd::ui::RowSpec
            {
                .Label = "Seed",
                .Doc = "Master seed for continents, cratons, and mantle convection.",
                .Badge = {},
                .Height = 0.0f,
                .NonDefault = (options.Seed != defaults.Seed),
            });
            int seedSigned = static_cast<int>(options.Seed);
            const float avail = ImGui::GetContentRegionAvail().x;
            ImGui::SetNextItemWidth(std::max(avail - 78.0f, 60.0f));

            if (ImGui::InputInt("##seed", &seedSigned, 0, 0))
            {
                options.Seed = static_cast<uint32_t>(seedSigned);
                changed = true;
            }

            ImGui::SameLine();

            if (ImGui::Button("Random", ImVec2{ 70.0f, 0.0f }))
            {
                uint64_t mixed = continuum::sphere::MixSeed64(static_cast<uint64_t>(options.Seed)
                                                              ^ static_cast<uint64_t>(timeSeconds * 1.0e6));
                options.Seed = static_cast<uint32_t>(mixed & 0x7fffffffu);
                changed = true;
            }

            ImGui::PopID();
        }

        static constexpr std::array<std::string_view, 2> k_PreviewOrders{ "Order 5 (fast)", "Order 6 (sharp)" };
        {
            ImGui::PushID("preview_grid_row");
            const dd::ui::PropertyRow row("Preview Grid", 0.0f);

            if (dd::ui::DrawSegmentedSelector("##preview_order", k_PreviewOrders, previewOrderChoice, 2))
            {
                options.Order = (previewOrderChoice == 0) ? 5u : 6u;
                changed = true;
            }

            ImGui::PopID();
        }

        changed |= DrawDialRow("##land_frac", "Land Fraction", "Target continental crust share at t = 0.",
                               "%.3f", "", 0.10, 0.85, defaults.LandFraction, outlineTint, options.LandFraction);

        if (DrawDialRow("##water_oceans", "Water Volume", "Ocean water inventory in Earth oceans (0.8 = our planet, 1.0 = Earth).",
                        "%.2f", "oceans", 0.05, 2.00, 0.80, dataColors.Get("Start.Sim"), waterOceans))
        {
            options.Planet.Water.Water = planet::Quantity<planet::MassUnit>{ waterOceans, planet::MassUnit::EarthOcean };
            options.World = planet::MakePlanetConstants(options.Planet);
            seaLevelDirty = true;
        }

        changed |= DrawIntDialRow("##terranes", "Ocean Terranes", "Buoyant plateaus placed in deep ocean basins.",
                                  0, 16, defaults.TerraneCount, outlineTint, options.TerraneCount);
    }

    if (dd::ui::DrawSectionFold("Continent Outline", true))
    {
        continuum::sphere::ContinentShapeSpec& s = options.ContinentShape;
        const continuum::sphere::ContinentShapeSpec& ds = defaults.ContinentShape;

        changed |= DrawDialRow("##craton_outline", "Craton Outline", "Blend from noise (0) to blocky craton edges (1).",
                               "%.2f", "", 0.0, 1.0, ds.CratonOutlineMix, cratonTint, s.CratonOutlineMix);
        changed |= DrawDialRow("##thick_spread", "Thick Spread", "Per-craton crust thickness variation (+/- km).",
                               "%.1f", "km", 0.0, 15.0, ds.CratonThickSpreadKm, cratonTint, s.CratonThickSpreadKm);
        changed |= DrawDialRow("##macro_freq", "Macro Freq", "Large-scale continent frequency (low = supercontinent).",
                               "%.2f", "", 0.4, 6.0, ds.MacroFreq, outlineTint, s.MacroFreq);
        changed |= DrawDialRow("##warp_amp", "Warp Amp", "Domain warp strength for outlines and cratons.",
                               "%.2f", "", 0.0, 1.5, ds.WarpAmp, outlineTint, s.WarpAmp);
        changed |= DrawDialRow("##warp_freq", "Warp Freq", "Domain warp spatial frequency.",
                               "%.2f", "", 0.4, 6.0, ds.WarpFreq, outlineTint, s.WarpFreq);
        changed |= DrawDialRow("##macro_weight", "Macro Weight", "Share of macro vs fine detail noise.",
                               "%.2f", "", 0.0, 1.0, ds.MacroWeight, outlineTint, s.MacroWeight);
        changed |= DrawDialRow("##detail_freq", "Detail Freq", "Unwarped high-frequency coastline detail.",
                               "%.2f", "", 1.0, 14.0, ds.DetailFreq, outlineTint, s.DetailFreq);
        changed |= DrawDialRow("##noise_gain", "Noise Gain", "Per-octave amplitude gain of outline fBm.",
                               "%.2f", "", 0.15, 0.85, ds.NoiseGain, outlineTint, s.NoiseGain);
        changed |= DrawDialRow("##coast_ramp", "Coast Ramp", "Distance over which coastal crust reaches interior depth.",
                               "%.0f", "km", 20.0, 600.0, ds.CoastRampKm, outlineTint, s.CoastRampKm);
    }

    if (dd::ui::DrawSectionFold("Cratons & Weak Belts", true))
    {
        continuum::sphere::TraitFieldSpec& t = options.TraitField;
        const continuum::sphere::TraitFieldSpec& dt = defaults.TraitField;

        changed |= DrawIntDialRow("##craton_count", "Craton Count", "Voronoi craton seeds across the sphere.",
                                  4, 160, dt.VoronoiCount, cratonTint, t.VoronoiCount);
        changed |= DrawDialRow("##belt_km", "Belt Width", "Half-width of weak suture belts between cratons.",
                               "%.0f", "km", 25.0, 1000.0, dt.VoronoiBeltKm, cratonTint, t.VoronoiBeltKm);
        changed |= DrawDialRow("##belt_share", "Belt Share", "Fraction of craton boundaries that carry a weak belt.",
                               "%.2f", "", 0.0, 1.0, dt.VoronoiBeltShare, cratonTint, t.VoronoiBeltShare);
        changed |= DrawDialRow("##belt_spread", "Belt Spread", "Log2 width spread across suture belts.",
                               "%.2f", "", 0.0, 3.0, dt.VoronoiBeltSpread, cratonTint, t.VoronoiBeltSpread);
        changed |= DrawDialRow("##mobile_share", "Mobile Share", "Share of cratons that start as weak mobile blocks.",
                               "%.2f", "", 0.0, 0.8, dt.VoronoiMobileShare, cratonTint, t.VoronoiMobileShare);
        changed |= DrawDialRow("##belt_trait", "Belt Trait", "Stiffness trait inside weak belts (-1 weak .. +1 stiff).",
                               "%.2f", "", -1.0, 0.5, dt.BeltTrait, cratonTint, t.BeltTrait);
        changed |= DrawDialRow("##trait_span", "Trait Span", "Log2 viscosity contrast between cratons and belts.",
                               "%.2f", "log2", 0.0, 4.0, defaults.TraitLog2Span, cratonTint, options.TraitLog2Span);
    }

    if (dd::ui::DrawSectionFold("Start Metrics", true))
    {
        const continuum::sphere::StartPreviewMetrics& m = preview.Metrics();
        dd::ui::DrawKeyValue("Dry Land", std::format("{:.1f}", preview.DryLandFraction() * 100.0), "%");
        dd::ui::DrawKeyValue("Flooded Shelf", std::format("{:.1f}", preview.FloodedShelfFraction() * 100.0), "%");
        dd::ui::DrawKeyValue("Crust Share", std::format("{:.1f}", m.LandFraction * 100.0), "%");
        dd::ui::DrawKeyValue("Sea Level", std::format("{:+.2f}", preview.SeaLevelKm()), "km");
        dd::ui::DrawKeyValue("Coast Roughness", std::format("{:.1f}", preview.DryCoastRoughness()), "L/sqrt(A)");
        dd::ui::DrawKeyValue("Crust Thick", std::format("{:.1f} / {:.1f} / {:.1f}",
                                                        m.MinLandThickKm, m.MeanLandThickKm, m.MaxLandThickKm), "km");
        dd::ui::DrawKeyValue("Mobile Land", std::format("{:.1f}", m.MobileLandFraction * 100.0), "%");
        dd::ui::DrawKeyValue("Seed Time", std::format("{:.1f}", preview.LastBuildMs()), "ms");

        if (preview.DryLandFraction() < 0.10 || preview.DryLandFraction() > 0.80)
        {
            dd::ui::DrawWarning("Dry land is outside 10-80%: adjust Land Fraction or Water Volume.");
        }

        if (options.TraitField.VoronoiCount < 8)
        {
            dd::ui::DrawWarning("Very few cratons: supercontinent breakup may be rigid.");
        }
    }

    if (dd::ui::DrawSectionFold("Run Tectonics", true))
    {
        static constexpr std::array<std::string_view, 2> k_SimOrders{ "Order 5 (~8s)", "Order 6 (~21s)" };
        {
            ImGui::PushID("sim_order_row");
            const dd::ui::PropertyRow row("Sim Order", 0.0f);
            (void)dd::ui::DrawSegmentedSelector("##sim_order", k_SimOrders, simOrderChoice, 2);
            ImGui::PopID();
        }

        (void)DrawDialRow("##sim_span", "Span", "Simulation duration in My (capture every 5 My).",
                          "%.0f", "My", 50.0, 600.0, 425.0, dataColors.Get("Start.Sim"), simSpanMy);

        const bool isRunning = runner.IsRunning();

        if (!isRunning)
        {
            if (ImGui::Button("Run Tectonics", ImVec2{ -1.0f, 30.0f }))
            {
                ++runCounter;
                const uint32_t simOrder = (simOrderChoice == 0) ? 5u : 6u;
                const std::filesystem::path runDir = captureRoot / std::format("run_{:03d}_s{}_o{}",
                                                                               runCounter, options.Seed, simOrder);
                std::string error;

                if (runner.Start(continuumExe, runDir, options, simOrder, simSpanMy, error))
                {
                    simFrames.clear();
                    selectedFrame = -1;
                    loadedFrame = -1;
                    followLatestFrame = true;
                    playingFrames = false;
                    viewportMode = ViewportMode::SimFrames;
                    Log(dd::ui::LogLevel::Info,
                        std::format("Started order {} run ({:.0f} My) -> {}", simOrder, simSpanMy, runDir.string()));
                }
                else
                {
                    Log(dd::ui::LogLevel::Error, error);
                }
            }
        }
        else
        {
            if (ImGui::Button("Stop Run", ImVec2{ -1.0f, 30.0f }))
            {
                runner.Stop();
                Log(dd::ui::LogLevel::Warning, "Stopped running tectonics process.");
            }
        }

        if (ImGui::Button("Copy CLI Flags", ImVec2{ -1.0f, 0.0f }))
        {
            const std::string flags = BuildCliFlags(options);
            ImGui::SetClipboardText(flags.c_str());
            Log(dd::ui::LogLevel::Info, std::format("Copied CLI flags: {}", flags));
        }
    }

    if (changed)
    {
        previewDirty = true;
    }

    ImGui::End();
}

void StartEditorUi::drawPresetRow()
{
    ImGui::TextUnformatted("Presets");
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float halfW = (ImGui::GetContentRegionAvail().x - spacing) * 0.5f;

    if (ImGui::Button("Default", ImVec2{ halfW, 0.0f }))
    {
        applyPreset(0);
    }

    ImGui::SameLine();

    if (ImGui::Button("Blocky Cratons", ImVec2{ halfW, 0.0f }))
    {
        applyPreset(1);
    }

    if (ImGui::Button("Highland Shields", ImVec2{ halfW, 0.0f }))
    {
        applyPreset(2);
    }

    ImGui::SameLine();

    if (ImGui::Button("Archipelago", ImVec2{ halfW, 0.0f }))
    {
        applyPreset(3);
    }
}

void StartEditorUi::applyPreset(int32_t preset_index)
{
    const uint32_t keepSeed = options.Seed;
    const uint32_t keepOrder = options.Order;
    options = defaults;
    options.Seed = keepSeed;
    options.Order = keepOrder;
    options.Planet.Water.Water = planet::Quantity<planet::MassUnit>{ waterOceans, planet::MassUnit::EarthOcean };
    options.World = planet::MakePlanetConstants(options.Planet);

    switch (preset_index)
    {
    case 1:
        options.ContinentShape.CratonOutlineMix = 0.75;
        options.ContinentShape.WarpAmp = 0.18;
        options.ContinentShape.CoastRampKm = 70.0;
        options.TraitField.VoronoiCount = 32;
        Log(dd::ui::LogLevel::Info, "Preset: Blocky Cratons.");
        break;
    case 2:
        options.ContinentShape.CratonOutlineMix = 0.60;
        options.ContinentShape.CratonThickSpreadKm = 8.0;
        options.ContinentShape.WarpAmp = 0.25;
        options.TraitField.VoronoiCount = 42;
        Log(dd::ui::LogLevel::Info, "Preset: Highland Shields (+/-8 km).");
        break;
    case 3:
        options.ContinentShape.MacroFreq = 3.2;
        options.ContinentShape.MacroWeight = 0.55;
        options.ContinentShape.CratonOutlineMix = 0.35;
        options.ContinentShape.CratonThickSpreadKm = 6.0;
        options.TraitField.VoronoiCount = 48;
        Log(dd::ui::LogLevel::Info, "Preset: Archipelago.");
        break;
    default:
        Log(dd::ui::LogLevel::Info, "Preset: Default (bit-exact baseline).");
        break;
    }

    viewportMode = ViewportMode::StartPreview;
    previewDirty = true;
}

void StartEditorUi::drawMapPanel()
{
    if (!ImGui::Begin(k_MapWindow, nullptr, ImGuiWindowFlags_None))
    {
        ImGui::End();
        return;
    }

    static constexpr std::array<std::string_view, 2> k_Modes{ "Start Preview", "Sim Frames" };
    int32_t modeIdx = (viewportMode == ViewportMode::SimFrames) ? 1 : 0;
    ImGui::SetNextItemWidth(240.0f);

    if (dd::ui::DrawSegmentedSelector("##view_mode", k_Modes, modeIdx, 2))
    {
        viewportMode = (modeIdx == 1) ? ViewportMode::SimFrames : ViewportMode::StartPreview;
    }

    if (viewportMode == ViewportMode::StartPreview)
    {
        ImGui::SameLine();
        static constexpr std::array<std::string_view, 4> k_Layers{ "Combined", "Crust", "Stiffness", "Cratons" };
        int32_t layerIdx = static_cast<int32_t>(previewLayer) - 1;
        ImGui::SetNextItemWidth(340.0f);

        if (dd::ui::DrawSegmentedSelector("##preview_layer", k_Layers, layerIdx, 4))
        {
            previewLayer = static_cast<PreviewLayer>(layerIdx + 1);
            previewDirty = true;
        }
    }
    else
    {
        ImGui::SameLine();

        if (simFrames.empty())
        {
            ImGui::TextUnformatted(runner.IsRunning() ? "Running tectonics... waiting for first frame" : "No sim frames yet.");
        }
        else
        {
            if (ImGui::Button(playingFrames ? "Pause" : "Play"))
            {
                playingFrames = !playingFrames;
                followLatestFrame = false;
            }

            ImGui::SameLine();
            ImGui::Checkbox("Follow", &followLatestFrame);
            ImGui::SameLine();
            const int32_t maxIdx = static_cast<int32_t>(simFrames.size()) - 1;
            const std::string label = (selectedFrame >= 0 && selectedFrame <= maxIdx)
                ? simFrames[static_cast<size_t>(selectedFrame)].Label
                : std::string{};
            ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - 90.0f, 120.0f));

            if (ImGui::SliderInt("##frame_scrub", &selectedFrame, 0, maxIdx, label.c_str()))
            {
                followLatestFrame = false;
                playingFrames = false;
            }

            ImGui::SameLine();
            ImGui::Text("%d/%d", selectedFrame + 1, static_cast<int32_t>(simFrames.size()));
        }
    }

    ImGui::Separator();

    ImTextureData* activeTex = (viewportMode == ViewportMode::SimFrames) ? simFrameTexture : previewTexture;
    const int32_t texW = (viewportMode == ViewportMode::SimFrames) ? simFrameWidth : k_PreviewWidth;
    const int32_t texH = (viewportMode == ViewportMode::SimFrames) ? simFrameHeight : k_PreviewHeight;

    if (activeTex != nullptr && activeTex->TexID != ImTextureID_Invalid && texW > 0 && texH > 0)
    {
        const ImVec2 avail = ImGui::GetContentRegionAvail();

        if (avail.x > 16.0f && avail.y > 16.0f)
        {
            const float aspect = static_cast<float>(texW) / static_cast<float>(texH);
            float drawW = avail.x;
            float drawH = drawW / aspect;

            if (drawH > avail.y)
            {
                drawH = avail.y;
                drawW = drawH * aspect;
            }

            const float padX = std::max((avail.x - drawW) * 0.5f, 0.0f);
            const float padY = std::max((avail.y - drawH) * 0.5f, 0.0f);
            ImGui::SetCursorPos(ImVec2{ ImGui::GetCursorPosX() + padX, ImGui::GetCursorPosY() + padY });
            ImGui::Image(activeTex->GetTexRef(), ImVec2{ drawW, drawH });
        }
    }

    ImGui::End();
}

void StartEditorUi::drawLogPanel()
{
    if (ImGui::Begin(k_LogWindow, nullptr, ImGuiWindowFlags_None))
    {
        log.Draw(0.0f);
    }

    ImGui::End();
}

void StartEditorUi::rebuildPreviewTexture()
{
    preview.RebuildStart(options);
    preview.RenderToRgba(previewLayer, previewRgba);
    uploadRgbaToTexture(previewTexture, k_PreviewWidth, k_PreviewHeight, previewRgba);
}

void StartEditorUi::updateSimPolling()
{
    SimCompletion done{};

    if (runner.ConsumeCompletion(done))
    {
        if (done.ExitCode == 0 && !done.Terminated)
        {
            Log(dd::ui::LogLevel::Info,
                std::format("Tectonics run finished cleanly -> {}", runner.OutputDirectory().string()));
        }
        else
        {
            Log(dd::ui::LogLevel::Error,
                std::format("Tectonics run ended (exit={}, terminated={})", done.ExitCode, done.Terminated));
        }

        if (runner.PollFrames(simFrames) && !simFrames.empty() && followLatestFrame)
        {
            selectedFrame = static_cast<int32_t>(simFrames.size()) - 1;
        }
    }

    if (runner.IsRunning() && (timeSeconds - lastPollTimeSec) >= k_PollIntervalSec)
    {
        lastPollTimeSec = timeSeconds;

        if (runner.PollFrames(simFrames) && !simFrames.empty() && followLatestFrame)
        {
            selectedFrame = static_cast<int32_t>(simFrames.size()) - 1;
        }
    }
}

void StartEditorUi::loadSelectedSimFrame()
{
    if (selectedFrame < 0 || selectedFrame >= static_cast<int32_t>(simFrames.size()))
    {
        return;
    }

    int32_t w = 0;
    int32_t h = 0;

    if (!SimRunRunner::LoadPngRgba(simFrames[static_cast<size_t>(selectedFrame)].Path, simFrameRgba, w, h))
    {
        return;
    }

    simFrameWidth = w;
    simFrameHeight = h;
    loadedFrame = selectedFrame;
    uploadRgbaToTexture(simFrameTexture, w, h, simFrameRgba);
}

void StartEditorUi::uploadRgbaToTexture(ImTextureData*& io_tex,
                                        int32_t width,
                                        int32_t height,
                                        std::span<const uint8_t> rgba)
{
    if (io_tex != nullptr && (io_tex->Width != width || io_tex->Height != height))
    {
        ImGui::UnregisterUserTexture(io_tex);
        io_tex->SetStatus(ImTextureStatus_WantDestroy);
        io_tex = nullptr;
    }

    if (io_tex == nullptr)
    {
        io_tex = IM_NEW(ImTextureData)();
        io_tex->Create(ImTextureFormat_RGBA32, width, height);
        ImGui::RegisterUserTexture(io_tex);
    }

    std::memcpy(io_tex->GetPixels(), rgba.data(), rgba.size());

    if (io_tex->Status == ImTextureStatus_OK)
    {
        const ImTextureRect fullRect
        {
            static_cast<unsigned short>(0),
            static_cast<unsigned short>(0),
            static_cast<unsigned short>(width),
            static_cast<unsigned short>(height),
        };
        io_tex->Updates.push_back(fullRect);
        io_tex->UpdateRect = fullRect;
        io_tex->SetStatus(ImTextureStatus_WantUpdates);
    }
}

namespace
{
    void BuildDefaultLayout(uint32_t dockspace_id, float width, float height)
    {
        ImGui::DockBuilderRemoveNode(dockspace_id);
        ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(dockspace_id, ImVec2{ width, height });

        ImGuiID leftId = 0u;
        ImGuiID rightId = 0u;
        ImGui::DockBuilderSplitNode(dockspace_id, ImGuiDir_Left, 0.27f, &leftId, &rightId);

        ImGuiID bottomId = 0u;
        ImGuiID mapId = 0u;
        ImGui::DockBuilderSplitNode(rightId, ImGuiDir_Down, 0.20f, &bottomId, &mapId);

        ImGui::DockBuilderDockWindow(k_DialsWindow, leftId);
        ImGui::DockBuilderDockWindow(k_MapWindow, mapId);
        ImGui::DockBuilderDockWindow(k_LogWindow, bottomId);
        ImGui::DockBuilderFinish(dockspace_id);
    }

    bool DrawDialRow(const char* id,
                     std::string_view label,
                     std::string_view doc,
                     std::string_view format,
                     std::string_view unit,
                     double min_val,
                     double max_val,
                     double default_val,
                     uint32_t tint,
                     double& io_value)
    {
        ImGui::PushID(id);
        const bool nonDefault = std::abs(io_value - default_val) > 1.0e-6;
        const dd::ui::PropertyRow row(dd::ui::RowSpec
        {
            .Label = label,
            .Doc = doc,
            .Badge = {},
            .Height = 0.0f,
            .NonDefault = nonDefault,
        });

        const dd::ui::LitDragParams drag
        {
            .Id = id,
            .Format = format,
            .Unit = unit,
            .Secondary = {},
            .Tint = tint,
            .Min = min_val,
            .Max = max_val,
            .HasBounds = true,
            .Logarithmic = false,
            .Speed = 0.0,
        };

        bool changed = dd::ui::DrawLitDrag(drag, &io_value);

        if (row.LabelRightClicked())
        {
            io_value = default_val;
            changed = true;
        }

        ImGui::PopID();
        return changed;
    }

    bool DrawIntDialRow(const char* id,
                        std::string_view label,
                        std::string_view doc,
                        int32_t min_val,
                        int32_t max_val,
                        int32_t default_val,
                        uint32_t tint,
                        int32_t& io_value)
    {
        double asDouble = static_cast<double>(io_value);

        if (!DrawDialRow(id, label, doc, "%.0f", "",
                         static_cast<double>(min_val),
                         static_cast<double>(max_val),
                         static_cast<double>(default_val),
                         tint, asDouble))
        {
            return false;
        }

        const int32_t rounded = std::clamp(static_cast<int32_t>(std::lround(asDouble)), min_val, max_val);

        if (rounded == io_value)
        {
            return false;
        }

        io_value = rounded;
        return true;
    }
}

}
