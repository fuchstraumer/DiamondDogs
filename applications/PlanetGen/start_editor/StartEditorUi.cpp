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
    constexpr const char* k_DialsWindow = "Start dials";
    constexpr const char* k_MapWindow = "Planet map";
    constexpr const char* k_LogWindow = "Output log";
    constexpr int32_t k_LogCapacity = 1024;
    constexpr double k_PollIntervalSec = 0.20;
    constexpr double k_PlaybackFps = 10.0;
    constexpr std::array<std::string_view, 8> k_PresetNames
    {
        "Default",
        "Earthlike",
        "Tethys",
        "Archipelago",
        "Broken Pangaea",
        "Scattered cratons",
        "Blocky cratons",
        "Highland shields",
    };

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
        mantleDirty = false;
        seaLevelDirty = false;
    }
    else if (mantleDirty)
    {
        preview.RebuildMantle(options);
        preview.RenderToRgba(previewLayer, showMantleOverlay, previewRgba);
        uploadRgbaToTexture(previewTexture, k_PreviewWidth, k_PreviewHeight, previewRgba);
        mantleDirty = false;
    }
    else if (seaLevelDirty)
    {
        preview.UpdateSeaLevel(options.World.WaterVolumeKm3);
        preview.RenderToRgba(previewLayer, showMantleOverlay, previewRgba);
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
    const ImGuiID dockspaceId = ImHashStr("PlanetStartEditor.Dockspace.v2");

    if (!layoutBuilt)
    {
        const ImGuiDockNode* node = ImGui::DockBuilderGetNode(dockspaceId);
        const bool hasAllWindows = (ImGui::FindWindowSettingsByID(ImHashStr(k_DialsWindow)) != nullptr)
                                   && (ImGui::FindWindowSettingsByID(ImHashStr(k_MapWindow)) != nullptr)
                                   && (ImGui::FindWindowSettingsByID(ImHashStr(k_LogWindow)) != nullptr);

        if (node == nullptr || node->IsLeafNode() || !hasAllWindows)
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
    const uint32_t simTint = dataColors.Get("Start.Sim");
    const float footerHeight = dd::ui::Px((theme.Spacing.ControlHeight * 4.0f) + (theme.Spacing.Space2 * 5.0f));

    {
        const dd::ui::PanelBody body("##dials_body", footerHeight);

        drawPresetRow();

        if (dd::ui::DrawSectionFold("Seed & grid", true))
        {
            {
                const dd::ui::PropertyRow row(dd::ui::RowSpec
                {
                    .Label = "Seed",
                    .Doc = "Master seed for continents, cratons, and mantle convection.",
                    .Badge = {},
                    .Height = dd::ui::Px(theme.Spacing.ControlHeight),
                    .NonDefault = (options.Seed != defaults.Seed),
                });
                int32_t seedSigned = static_cast<int32_t>(options.Seed);
                const dd::ui::IntFieldResult res = dd::ui::DrawIntField(dd::ui::IntFieldParams
                {
                    .Id = "##seed",
                    .ActionIcon = dd::ui::IconKind::Dice,
                    .ActionTooltip = "Randomize seed",
                    .Min = 0,
                    .Max = 0,
                    .HasBounds = false,
                },
                                                                        &seedSigned);

                if (res.Changed)
                {
                    options.Seed = static_cast<uint32_t>(seedSigned);
                    changed = true;
                }

                if (res.ActionClicked)
                {
                    const uint64_t mixed = continuum::sphere::MixSeed64(static_cast<uint64_t>(options.Seed)
                                                                        ^ static_cast<uint64_t>(timeSeconds * 1.0e6));
                    options.Seed = static_cast<uint32_t>(mixed & 0x7fffffffu);
                    changed = true;
                }
            }

            static constexpr std::array<std::string_view, 3> k_PreviewOrders{ "Order 5", "Order 6", "Order 7" };
            {
                const dd::ui::PropertyRow row("Preview grid", dd::ui::Px(theme.Spacing.ControlHeight));

                if (dd::ui::DrawSegmentedSelector("##preview_order", k_PreviewOrders, previewOrderChoice, 3))
                {
                    options.Order = static_cast<uint32_t>(5 + std::clamp(previewOrderChoice, 0, 2));
                    changed = true;
                }
            }

            changed |= DrawDialRow("##land_frac", "Land fraction", "Target continental crust share at t = 0.",
                                   "%.3f", "", 0.10, 0.85, defaults.LandFraction, outlineTint, options.LandFraction);

            if (DrawDialRow("##water_oceans", "Water volume", "Ocean water inventory in Earth oceans (0.8 = our planet, 1.0 = Earth).",
                            "%.2f", "oceans", 0.05, 2.00, 0.80, simTint, waterOceans))
            {
                options.Planet.Water.Water = planet::Quantity<planet::MassUnit>{ waterOceans, planet::MassUnit::EarthOcean };
                options.World = planet::MakePlanetConstants(options.Planet);
                seaLevelDirty = true;
            }

            changed |= DrawIntDialRow("##terranes", "Ocean terranes", "Buoyant plateaus placed in deep ocean basins.",
                                      0, 32, defaults.TerraneCount, outlineTint, options.TerraneCount);
        }

        if (dd::ui::DrawSectionFold("Continent outline", true))
        {
            continuum::sphere::ContinentShapeSpec& s = options.ContinentShape;
            const continuum::sphere::ContinentShapeSpec& ds = defaults.ContinentShape;

            changed |= DrawDialRow("##craton_outline", "Craton outline", "Blend from noise (0) to blocky craton edges (1).",
                                   "%.2f", "", 0.0, 1.0, ds.CratonOutlineMix, cratonTint, s.CratonOutlineMix);
            changed |= DrawDialRow("##craton_isolation", "Craton isolation", "Carve ocean channels along craton sutures to separate starting blocks.",
                                   "%.2f", "", 0.0, 1.0, ds.CratonIsolation, cratonTint, s.CratonIsolation);
            changed |= DrawDialRow("##thick_spread", "Thickness spread", "Per-craton crust thickness variation (+/- km).",
                                   "%.1f", "km", 0.0, 15.0, ds.CratonThickSpreadKm, cratonTint, s.CratonThickSpreadKm);
            changed |= DrawDialRow("##macro_freq", "Macro frequency", "Large-scale continent frequency (low = supercontinent).",
                                   "%.2f", "", 0.4, 6.0, ds.MacroFreq, outlineTint, s.MacroFreq);
            changed |= DrawDialRow("##warp_amp", "Warp amplitude", "Domain warp strength for outlines and cratons.",
                                   "%.2f", "", 0.0, 1.5, ds.WarpAmp, outlineTint, s.WarpAmp);
            changed |= DrawDialRow("##warp_freq", "Warp frequency", "Domain warp spatial frequency.",
                                   "%.2f", "", 0.4, 6.0, ds.WarpFreq, outlineTint, s.WarpFreq);
            changed |= DrawDialRow("##macro_weight", "Macro weight", "Share of macro vs fine detail noise.",
                                   "%.2f", "", 0.0, 1.0, ds.MacroWeight, outlineTint, s.MacroWeight);
            changed |= DrawDialRow("##detail_freq", "Detail frequency", "Unwarped high-frequency coastline detail.",
                                   "%.2f", "", 1.0, 14.0, ds.DetailFreq, outlineTint, s.DetailFreq);
            changed |= DrawDialRow("##noise_gain", "Noise gain", "Per-octave amplitude gain of outline fBm.",
                                   "%.2f", "", 0.15, 0.85, ds.NoiseGain, outlineTint, s.NoiseGain);
            changed |= DrawDialRow("##coast_ramp", "Coast ramp", "Distance over which coastal crust reaches interior depth.",
                                   "%.0f", "km", 20.0, 600.0, ds.CoastRampKm, outlineTint, s.CoastRampKm);
        }

        if (dd::ui::DrawSectionFold("Cratons & weak belts", true))
        {
            continuum::sphere::TraitFieldSpec& t = options.TraitField;
            const continuum::sphere::TraitFieldSpec& dt = defaults.TraitField;

            changed |= DrawIntDialRow("##craton_count", "Craton count", "Voronoi craton seeds across the sphere.",
                                      4, 160, dt.VoronoiCount, cratonTint, t.VoronoiCount);
            changed |= DrawDialRow("##belt_km", "Belt width", "Half-width of weak suture belts between cratons.",
                                   "%.0f", "km", 25.0, 1000.0, dt.VoronoiBeltKm, cratonTint, t.VoronoiBeltKm);
            changed |= DrawDialRow("##belt_share", "Belt share", "Fraction of craton boundaries that carry a weak belt.",
                                   "%.2f", "", 0.0, 1.0, dt.VoronoiBeltShare, cratonTint, t.VoronoiBeltShare);
            changed |= DrawDialRow("##belt_spread", "Belt spread", "Log2 width spread across suture belts.",
                                   "%.2f", "", 0.0, 3.0, dt.VoronoiBeltSpread, cratonTint, t.VoronoiBeltSpread);
            changed |= DrawDialRow("##mobile_share", "Mobile share", "Share of cratons that start as weak mobile blocks.",
                                   "%.2f", "", 0.0, 0.8, dt.VoronoiMobileShare, cratonTint, t.VoronoiMobileShare);
            changed |= DrawDialRow("##belt_trait", "Belt stiffness", "Stiffness trait inside weak belts (-1 weak .. +1 stiff).",
                                   "%.2f", "", -1.0, 0.5, dt.BeltTrait, cratonTint, t.BeltTrait);
            changed |= DrawDialRow("##trait_span", "Viscosity contrast", "Log2 viscosity contrast between cratons and belts.",
                                   "%.2f", "log2", 0.0, 4.0, defaults.TraitLog2Span, cratonTint, options.TraitLog2Span);
        }

        if (dd::ui::DrawSectionFold("Mantle drive", true))
        {
            continuum::sphere::DriveShapeSpec& d = options.DriveShape;
            const continuum::sphere::DriveShapeSpec& dd = defaults.DriveShape;
            bool mChanged = false;

            mChanged |= DrawIntDialRow("##drive_cells", "Convection cells", "Mantle convection cells per wave (more cells = more separate continents).",
                                       4, 16, dd.CellCount, simTint, d.CellCount);
            mChanged |= DrawDialRow("##drive_wave_my", "Wave period", "Duration of each mantle convection wave in My.",
                                    "%.0f", "My", 60.0, 450.0, dd.WaveMy, simTint, d.WaveMy);
            mChanged |= DrawDialRow("##drive_wave_blend", "State blend", "Crossfade smoothness between mantle waves (0 = sharp, 1 = continuous roll).",
                                    "%.2f", "", 0.0, 1.0, dd.WaveBlend, simTint, d.WaveBlend);
            mChanged |= DrawDialRow("##drive_speed", "Drive speed", "Multiplier on mantle flow speed (lower = less drift, more islands survive).",
                                    "%.2f", "x", 0.1, 2.0, dd.SpeedScale, simTint, d.SpeedScale);
            mChanged |= DrawIntDialRow("##drive_hotspots", "Hotspot plumes", "Number of drifting mantle plumes.",
                                       0, 24, dd.HotspotCount, simTint, d.HotspotCount);
            mChanged |= DrawDialRow("##hotspot_scale", "Hotspot volume", "Lava of one hotspot eruption.",
                                    "%.2f", "x", 0.0, 5.0, defaults.HotspotScale, simTint, options.HotspotScale);
            mChanged |= DrawDialRow("##hotspot_frequency", "Hotspot frequency", "How often hotspots erupt (lower = volcanoes farther apart).",
                                    "%.2f", "x", 0.1, 5.0, dd.HotspotFrequency, simTint, d.HotspotFrequency);
            mChanged |= DrawIntDialRow("##drive_lips", "Flood basalt traps", "Flood basalt LIP eruptions per convection wave.",
                                       0, 8, dd.LipPerWave, simTint, d.LipPerWave);

            if (mChanged)
            {
                presetEdited = true;
                mantleDirty = true;
            }
        }

        if (dd::ui::DrawSectionFold("Start metrics", true))
        {
            const continuum::sphere::StartPreviewMetrics& m = preview.Metrics();
            dd::ui::DrawKeyValue("Dry land", std::format("{:.1f}", preview.DryLandFraction() * 100.0), "%");
            dd::ui::DrawKeyValue("Flooded shelf", std::format("{:.1f}", preview.FloodedShelfFraction() * 100.0), "%");
            dd::ui::DrawKeyValue("Crust share", std::format("{:.1f}", m.LandFraction * 100.0), "%");
            dd::ui::DrawKeyValue("Sea level", std::format("{:+.2f}", preview.SeaLevelKm()), "km");
            dd::ui::DrawKeyValue("Coast roughness", std::format("{:.1f}", preview.DryCoastRoughness()), "L/sqrt(A)");
            dd::ui::DrawKeyValue("Crust thickness", std::format("{:.1f} / {:.1f} / {:.1f}",
                                                                m.MinLandThickKm, m.MeanLandThickKm, m.MaxLandThickKm), "km");
            dd::ui::DrawKeyValue("Mobile land", std::format("{:.1f}", m.MobileLandFraction * 100.0), "%");
            dd::ui::DrawKeyValue("Seed time", std::format("{:.1f}", preview.LastBuildMs()), "ms");

            if (preview.DryLandFraction() < 0.10 || preview.DryLandFraction() > 0.80)
            {
                dd::ui::DrawWarning("Dry land is outside 10-80%: adjust Land fraction or Water volume.");
            }

            if (options.TraitField.VoronoiCount < 8)
            {
                dd::ui::DrawWarning("Very few cratons: supercontinent breakup may be rigid.");
            }
        }
    }

    {
        const dd::ui::PanelFooter footer("##dials_footer");
        static constexpr std::array<std::string_view, 3> k_SimOrders{ "O5 (~8s)", "O6 (~21s)", "O7 (~2m)" };

        {
            const dd::ui::PropertyRow row("Sim order", dd::ui::Px(theme.Spacing.ControlHeight));
            (void)dd::ui::DrawSegmentedSelector("##sim_order", k_SimOrders, simOrderChoice, 3);
        }

        (void)DrawDialRow("##sim_span", "Span", "Simulation duration in My (capture every 5 My).",
                          "%.0f", "My", 50.0, 600.0, 425.0, simTint, simSpanMy);

        ImGui::Dummy(ImVec2{ 0.0f, dd::ui::Px(theme.Spacing.Space1) });

        const bool isRunning = runner.IsRunning();

        if (!isRunning)
        {
            if (dd::ui::DrawButton(dd::ui::ButtonParams
            {
                .Id = "##run_tectonics",
                .Label = "Run tectonics",
                .Kind = dd::ui::ButtonKind::Primary,
                .Icon = dd::ui::IconKind::Play,
                .Width = -1.0f,
                .Height = 30.0f,
            }))
            {
                ++runCounter;
                const uint32_t simOrder = static_cast<uint32_t>(5 + std::clamp(simOrderChoice, 0, 2));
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
            if (dd::ui::DrawButton(dd::ui::ButtonParams
            {
                .Id = "##stop_run",
                .Label = "Stop run",
                .Kind = dd::ui::ButtonKind::Primary,
                .Icon = dd::ui::IconKind::Pause,
                .Width = -1.0f,
                .Height = 30.0f,
            }))
            {
                runner.Stop();
                Log(dd::ui::LogLevel::Warning, "Stopped running tectonics process.");
            }
        }

        if (dd::ui::DrawButton(dd::ui::ButtonParams
        {
            .Id = "##copy_cli",
            .Label = "Copy CLI flags",
            .Kind = dd::ui::ButtonKind::Ghost,
            .Icon = dd::ui::IconKind::Copy,
            .Width = -1.0f,
            .Height = 0.0f,
        }))
        {
            const std::string flags = BuildCliFlags(options);
            ImGui::SetClipboardText(flags.c_str());
            Log(dd::ui::LogLevel::Info, std::format("Copied CLI flags: {}", flags));
        }
    }

    if (changed)
    {
        presetEdited = true;
        previewDirty = true;
    }

    ImGui::End();
}

void StartEditorUi::drawPresetRow()
{
    const std::string previewText = presetEdited
        ? std::format("{} (edited)", k_PresetNames[static_cast<size_t>(activePreset)])
        : std::string{ k_PresetNames[static_cast<size_t>(activePreset)] };
    int32_t chosen = activePreset;

    if (dd::ui::DrawChoiceRow(dd::ui::ChoiceRowParams
    {
        .Id = "##preset",
        .Label = "Preset",
        .Doc = "Starting continent archetype preset.",
        .PreviewOverride = previewText,
        .NonDefault = (activePreset != 0 || presetEdited),
    },
                              k_PresetNames,
                              chosen))
    {
        applyPreset(chosen);
    }
}

void StartEditorUi::applyPreset(int32_t preset_index)
{
    const uint32_t keepSeed = options.Seed;
    const uint32_t keepOrder = options.Order;
    options = defaults;
    options.Seed = keepSeed;
    options.Order = keepOrder;
    waterOceans = 0.80;
    activePreset = std::clamp(preset_index, 0, static_cast<int32_t>(k_PresetNames.size()) - 1);
    presetEdited = false;

    switch (activePreset)
    {
    case 1:
        options.LandFraction = 0.42;
        waterOceans = 0.95;
        options.TerraneCount = 14;
        options.ContinentShape.CratonThickSpreadKm = 5.0;
        options.ContinentShape.CratonOutlineMix = 0.65;
        options.ContinentShape.CratonIsolation = 0.65;
        options.TraitField.VoronoiCount = 16;
        options.DriveShape.CellCount = 12;
        options.DriveShape.WaveMy = 191.0;
        options.DriveShape.WaveBlend = 0.78;
        options.DriveShape.HotspotCount = 10;
        Log(dd::ui::LogLevel::Info, "Preset: Earthlike (12 cells, 0.78 blend, isolated cratons).");
        break;
    case 2:
        options.LandFraction = 0.456;
        waterOceans = 0.85;
        options.TerraneCount = 12;
        options.ContinentShape.CratonOutlineMix = 0.40;
        options.ContinentShape.CratonIsolation = 0.80;
        options.TraitField.VoronoiCount = 32;
        options.TraitField.VoronoiBeltShare = 0.48;
        options.TraitField.VoronoiMobileShare = 0.35;
        options.DriveShape.CellCount = 12;
        options.DriveShape.WaveMy = 150.0;
        options.DriveShape.WaveBlend = 0.85;
        options.DriveShape.HotspotCount = 12;
        Log(dd::ui::LogLevel::Info, "Preset: Tethys (inland seas, 32 cratons, fast 150 My waves).");
        break;
    case 3:
        options.LandFraction = 0.32;
        waterOceans = 1.05;
        options.TerraneCount = 24;
        options.ContinentShape.MacroFreq = 3.4;
        options.ContinentShape.MacroWeight = 0.50;
        options.ContinentShape.CratonOutlineMix = 0.45;
        options.ContinentShape.CratonIsolation = 0.80;
        options.ContinentShape.CratonThickSpreadKm = 6.0;
        options.TraitField.VoronoiCount = 48;
        options.DriveShape.CellCount = 14;
        options.DriveShape.WaveMy = 140.0;
        options.DriveShape.WaveBlend = 0.85;
        options.DriveShape.SpeedScale = 0.50;
        options.DriveShape.HotspotCount = 18;
        options.HotspotScale = 2.5;
        Log(dd::ui::LogLevel::Info, "Preset: Archipelago (0.5x drift, 18 hotspots at 2.5x volume).");
        break;
    case 4:
        options.LandFraction = 0.48;
        waterOceans = 0.80;
        options.TerraneCount = 8;
        options.ContinentShape.MacroFreq = 1.0;
        options.ContinentShape.CratonOutlineMix = 0.55;
        options.ContinentShape.CratonIsolation = 0.25;
        options.ContinentShape.CratonThickSpreadKm = 4.0;
        options.TraitField.VoronoiCount = 20;
        options.TraitField.VoronoiBeltShare = 0.85;
        options.TraitField.VoronoiMobileShare = 0.25;
        options.DriveShape.CellCount = 9;
        options.DriveShape.WaveMy = 220.0;
        options.DriveShape.WaveBlend = 0.70;
        options.DriveShape.HotspotCount = 8;
        Log(dd::ui::LogLevel::Info, "Preset: Broken Pangaea (supercontinent breakup along weak belts).");
        break;
    case 5:
        options.LandFraction = 0.42;
        waterOceans = 0.95;
        options.TerraneCount = 14;
        options.ContinentShape.CratonOutlineMix = 0.65;
        options.ContinentShape.CratonIsolation = 0.65;
        options.ContinentShape.CratonThickSpreadKm = 5.0;
        options.TraitField.VoronoiCount = 16;
        options.DriveShape.CellCount = 10;
        options.DriveShape.WaveBlend = 0.75;
        options.DriveShape.HotspotCount = 10;
        Log(dd::ui::LogLevel::Info, "Preset: Scattered cratons (isolated blocks, 10 mantle cells, 0.75 blend).");
        break;
    case 6:
        options.ContinentShape.CratonOutlineMix = 0.75;
        options.ContinentShape.WarpAmp = 0.18;
        options.ContinentShape.CoastRampKm = 70.0;
        options.TraitField.VoronoiCount = 32;
        Log(dd::ui::LogLevel::Info, "Preset: Blocky cratons.");
        break;
    case 7:
        options.ContinentShape.CratonOutlineMix = 0.60;
        options.ContinentShape.CratonThickSpreadKm = 8.0;
        options.ContinentShape.WarpAmp = 0.25;
        options.TraitField.VoronoiCount = 42;
        Log(dd::ui::LogLevel::Info, "Preset: Highland shields (+/-8 km).");
        break;
    default:
        Log(dd::ui::LogLevel::Info, "Preset: Default (bit-exact baseline).");
        break;
    }

    options.Planet.Water.Water = planet::Quantity<planet::MassUnit>{ waterOceans, planet::MassUnit::EarthOcean };
    options.World = planet::MakePlanetConstants(options.Planet);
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

    static constexpr std::array<std::string_view, 2> k_Modes{ "Start preview", "Sim frames" };
    int32_t modeIdx = (viewportMode == ViewportMode::SimFrames) ? 1 : 0;

    if (dd::ui::DrawViewTabs("##view_mode", k_Modes, modeIdx))
    {
        viewportMode = (modeIdx == 1) ? ViewportMode::SimFrames : ViewportMode::StartPreview;
    }

    ImGui::SameLine(0.0f, dd::ui::Px(theme.Spacing.Space3));

    if (viewportMode == ViewportMode::StartPreview)
    {
        static constexpr std::array<std::string_view, 5> k_Layers{ "Combined", "Crust", "Stiffness", "Cratons", "Mantle" };
        int32_t layerIdx = static_cast<int32_t>(previewLayer) - 1;

        if (dd::ui::DrawSegmentedSelector("##preview_layer", k_Layers, layerIdx, 5))
        {
            previewLayer = static_cast<PreviewLayer>(layerIdx + 1);
            preview.RenderToRgba(previewLayer, showMantleOverlay, previewRgba);
            uploadRgbaToTexture(previewTexture, k_PreviewWidth, k_PreviewHeight, previewRgba);
        }

        if (previewLayer != PreviewLayer::MantleDrive)
        {
            ImGui::SameLine(0.0f, dd::ui::Px(theme.Spacing.Space3));

            if (dd::ui::DrawToggle("##show_mantle", "Mantle overlay", &showMantleOverlay))
            {
                preview.RenderToRgba(previewLayer, showMantleOverlay, previewRgba);
                uploadRgbaToTexture(previewTexture, k_PreviewWidth, k_PreviewHeight, previewRgba);
            }
        }
    }
    else
    {
        if (simFrames.empty())
        {
            dd::ui::DrawNote(runner.IsRunning() ? "Running tectonics... waiting for first frame." : "No sim frames yet.");
        }
        else
        {
            if (dd::ui::DrawButton(dd::ui::ButtonParams
            {
                .Id = "##play_pause",
                .Label = playingFrames ? "Pause" : "Play",
                .Kind = dd::ui::ButtonKind::Secondary,
                .Icon = playingFrames ? dd::ui::IconKind::Pause : dd::ui::IconKind::Play,
                .Width = 0.0f,
                .Height = 0.0f,
            }))
            {
                playingFrames = !playingFrames;
                followLatestFrame = false;
            }

            ImGui::SameLine(0.0f, dd::ui::Px(theme.Spacing.Space2));
            (void)dd::ui::DrawToggle("##follow_latest", "Follow", &followLatestFrame);
            ImGui::SameLine(0.0f, dd::ui::Px(theme.Spacing.Space2));

            const int32_t frameCount = static_cast<int32_t>(simFrames.size());
            const std::string_view frameLabel = (selectedFrame >= 0 && selectedFrame < frameCount)
                ? std::string_view{ simFrames[static_cast<size_t>(selectedFrame)].Label }
                : std::string_view{};

            if (dd::ui::DrawScrubber(dd::ui::ScrubberParams
            {
                .Id = "##frame_scrub",
                .FrameLabel = frameLabel,
                .FrameCount = frameCount,
                .Width = 0.0f,
            },
                                     &selectedFrame))
            {
                followLatestFrame = false;
                playingFrames = false;
            }
        }
    }

    ImGui::Dummy(ImVec2{ 0.0f, dd::ui::Px(theme.Spacing.Space1) });

    const ImVec2 canvasMin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();

    if (avail.x > dd::ui::Px(16.0f) && avail.y > dd::ui::Px(16.0f))
    {
        const ImVec2 canvasMax{ canvasMin.x + avail.x, canvasMin.y + avail.y };
        ImGui::GetWindowDrawList()->AddRectFilled(canvasMin,
                                                  canvasMax,
                                                  theme.Colors.Chrome,
                                                  dd::ui::Px(theme.Spacing.Radius));

        ImTextureData* activeTex = (viewportMode == ViewportMode::SimFrames) ? simFrameTexture : previewTexture;
        const int32_t texW = (viewportMode == ViewportMode::SimFrames) ? simFrameWidth : k_PreviewWidth;
        const int32_t texH = (viewportMode == ViewportMode::SimFrames) ? simFrameHeight : k_PreviewHeight;

        if (activeTex != nullptr && activeTex->TexID != ImTextureID_Invalid && texW > 0 && texH > 0)
        {
            const float pad = dd::ui::Px(theme.Spacing.Space2);
            const float innerW = std::max(avail.x - (2.0f * pad), 1.0f);
            const float innerH = std::max(avail.y - (2.0f * pad), 1.0f);
            const float aspect = static_cast<float>(texW) / static_cast<float>(texH);
            float drawW = innerW;
            float drawH = drawW / aspect;

            if (drawH > innerH)
            {
                drawH = innerH;
                drawW = drawH * aspect;
            }

            const float offsetX = pad + std::max((innerW - drawW) * 0.5f, 0.0f);
            const float offsetY = pad + std::max((innerH - drawH) * 0.5f, 0.0f);
            ImGui::SetCursorScreenPos(ImVec2{ canvasMin.x + offsetX, canvasMin.y + offsetY });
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
    preview.RenderToRgba(previewLayer, showMantleOverlay, previewRgba);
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
        const bool nonDefault = std::abs(io_value - default_val) > 1.0e-6;
        const dd::ui::PropertyRow row(dd::ui::RowSpec
        {
            .Label = label,
            .Doc = doc,
            .Badge = {},
            .Height = dd::ui::Px(dd::ui::CurrentTheme().Spacing.ControlHeight),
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
