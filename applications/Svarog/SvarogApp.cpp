#include "SvarogApp.hpp"
#include "EditorShell.hpp"
#include "ImGuiModule.hpp"
#include "InputFrame.hpp"
#include "OutputLog.hpp"
#include "SvarogGizmo.hpp"
#include "SvarogGraph.hpp"
#include "SvarogMeshes.hpp"
#include "SvarogViewport.hpp"
#include "ToolLine.hpp"
#include "ToolReply.hpp"
#include "ToolRegistry.hpp"
#include "ToolResult.hpp"
#include "ToolServer.hpp"
#include "UiControls.hpp"
#include "UiFrame.hpp"
#include "UiLayout.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "reflect/TypeInfo.hpp"
#include "utility/Delegate.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/AssetIndex.hpp"
#include "verity/Committer.hpp"
#include "verity/Proposal.hpp"
#include "verity/PrototypeFlatten.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityAssets.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include "verity/tools/VerityTools.hpp"
#include "verity/ui/LevelOutlinerPanel.hpp"
#include "verity/ui/WorldEditSession.hpp"
#include "world/WorldSave.hpp"
#include "world/WorldTypes.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace svarog
{
namespace
{
    constexpr std::string_view k_StateFileName{ "svarog_state.json" };

    void BuildSvarogLayout(uint32_t dockspace_id, float width, float height);
    [[nodiscard]] std::filesystem::path MakeTempProjectPath();

    const std::array<dd::ui::EditorWorkspace, 1> k_Workspaces
    {
        dd::ui::EditorWorkspace
        {
            .Name = "Svarog",
            .BuildLayout = &BuildSvarogLayout,
        },
    };

    class LogReplySink final : public agent::ReplySink
    {
    public:
        explicit LogReplySink(dd::ui::EditorShell& _shell) noexcept :
            shell{ _shell }
        {
        }

        void Finish(int64_t /*request_id*/, std::string result_json) override
        {
            shell.Log(dd::ui::LogLevel::Info, result_json);
        }

        void Fail(int64_t /*request_id*/, agent::ToolResult failure) override
        {
            shell.Log(dd::ui::LogLevel::Error,
                      std::format("{}: {}", agent::ToString(failure.Code), failure.Message));
        }

    private:
        dd::ui::EditorShell& shell;
    };

    [[nodiscard]] bool EncodeAndSubmitAsset(vy::VerityHost& host,
                                            const vy::ProposerId& proposer,
                                            std::string_view description,
                                            const vy::AssetId& asset_id,
                                            std::string_view type_name,
                                            std::string_view logical_path,
                                            std::string_view name,
                                            const foundation::reflect::TypeInfo& type_info,
                                            const void* value);
} // namespace

SvarogApp::SvarogApp(const SvarogOptions& _options,
                     const ImGuiFontSet& fonts,
                     const SceneGeometry& geometry) :
    options{ _options },
    inspector{ widgetRegistry },
    shell{ fonts,
           std::span<const dd::ui::EditorWorkspace>{ k_Workspaces },
           dd::ui::EditorShell::k_DefaultLogCapacity,
           dd::ui::EditorShell::k_DefaultHistoryCapacity },
    viewport{ geometry }
{
    widgetRegistry.RegisterBuiltins();
    shell.SetTheme(options.Theme);
    shell.UseStatusBar();
    outlinerPanel.SetIconProvider(Delegate<dd::ui::IconKind(const vy::AssetId&)>::Create<SvarogApp, &SvarogApp::iconOfItem>(this));

    shell.SetCommandHint("describe | call vy.snapshot | call vy.undo ProposerName=...");
    shell.SetCommandHandler(
        Delegate<void(std::string_view)>::Create<SvarogApp, &SvarogApp::handleCommandLine>(this));
    browserPanel.SetOnOpen(
        Delegate<void(const vy::IndexedAsset&)>::Create<SvarogApp, &SvarogApp::handleAssetOpened>(this));
}

SvarogApp::~SvarogApp()
{
    Shutdown();
}

bool SvarogApp::Initialize()
{
    if (initialized)
    {
        return true;
    }

    const vy::RegisterResult registered = vy::RegisterBuiltinAssetTypes(typeRegistry);

    if (!registered.Succeeded())
    {
        std::cerr << "Svarog: failed to register built-in Verity asset types\n";
        return false;
    }

    if (!openOrSeedProject())
    {
        return false;
    }

    editSession = std::make_unique<vy::ui::WorldEditSession>(
        host,
        vy::ProposerId{ .Kind = vy::ProposerKind::User, .Name = "SvarogEditor" });

    if (!findOrSeedStarterLevel())
    {
        Shutdown();
        return false;
    }

    applyLevelSettings();

    const vy::IndexResult idxResult = host.OpenReadOnlyIndex(readIndex);
    hasReadIndex = idxResult.Succeeded();

    if (hasReadIndex)
    {
        (void)browserPanel.SyncHost(host, readIndex);
    }

    verityTools = std::make_unique<vy::tools::VerityToolSet>(host);
    const agent::ToolResultCode toolCode = verityTools->RegisterAll(toolRegistry);

    if (toolCode != agent::ToolResultCode::Success)
    {
        shell.Log(dd::ui::LogLevel::Warning,
                  std::format("VerityToolSet register returned {}", agent::ToString(toolCode)));
    }

    toolRegistry.Freeze();

    if (options.ToolPort.has_value())
    {
        const agent::ToolServerResult serverResult = toolServer.Start(*options.ToolPort);

        if (serverResult == agent::ToolServerResult::Success)
        {
            std::cout << "Svarog tool server listening on 127.0.0.1:" << toolServer.Port() << "\n";
            shell.Log(dd::ui::LogLevel::Info,
                      std::format("tool server listening on 127.0.0.1:{}", toolServer.Port()));
        }
        else
        {
            std::cerr << "Svarog: tool server failed to start: " << agent::ToString(serverResult) << "\n";
            shell.Log(dd::ui::LogLevel::Error,
                      std::format("tool server failed: {}", agent::ToString(serverResult)));
        }
    }

    viewport.SyncWorld(host, activeLevelId, typeRegistry, *editSession);
    outlinerPanel.RefreshFromHost(host, activeLevelId);

    if (!outlinerPanel.Items().empty())
    {
        selectedItemId = outlinerPanel.Items().front().Id;
        outlinerPanel.SelectItem(selectedItemId);
    }

    initialized = true;
    shell.Log(dd::ui::LogLevel::Info, std::format("project open: {}", projectRoot.string()));
    return true;
}

void SvarogApp::Shutdown()
{
    if (!initialized && !host.IsOpen())
    {
        return;
    }

    toolServer.Stop();
    verityTools.reset();
    editSession.reset();

    if (hasReadIndex)
    {
        readIndex.Close();
        hasReadIndex = false;
    }

    if (host.IsOpen())
    {
        host.FlushAll();
        host.Close();
    }

    if (ownsTempProject && !projectRoot.empty())
    {
        std::error_code removeEc;
        std::filesystem::remove_all(projectRoot, removeEc);
        ownsTempProject = false;
    }

    initialized = false;
}

void SvarogApp::Tick(const input::InputFrame& input_frame, float delta_seconds)
{
    if (!initialized)
    {
        return;
    }

    if (verityTools != nullptr)
    {
        verityTools->Pump();
    }

    if (toolServer.Port() >= 0)
    {
        toolServer.Pump(toolRegistry, 8);
    }

    if (hasReadIndex)
    {
        (void)browserPanel.SyncHost(host, readIndex);
    }

    viewport.UpdateCamera(input_frame, delta_seconds);
    handleShortcuts();
    viewport.SyncWorld(host, activeLevelId, typeRegistry, *editSession);

    const int32_t boxCount = viewport.LoweredBoxCount();

    if (boxCount != lastStatusBoxCount)
    {
        char statusBuffer[32]{};
        const int written = std::snprintf(statusBuffer, sizeof(statusBuffer), "%d items", boxCount);
        shell.SetStatusText(std::string_view{ statusBuffer, written > 0 ? static_cast<size_t>(written) : 0u });
        lastStatusBoxCount = boxCount;
    }

    shell.Draw(Delegate<void()>::Create<SvarogApp, &SvarogApp::drawPanels>(this));

    // the panels may have edited the level
    viewport.SyncWorld(host, activeLevelId, typeRegistry, *editSession);
    viewport.BuildScene(selectedItemId, shell.Theme().Colors.Backdrop);
}

const std::filesystem::path& SvarogApp::ProjectRoot() const noexcept
{
    return projectRoot;
}

int32_t SvarogApp::ActiveToolPort() const noexcept
{
    return toolServer.Port();
}

const SceneFrameData& SvarogApp::Scene() const noexcept
{
    return viewport.Scene();
}

bool SvarogApp::openOrSeedProject()
{
    if (options.ProjectDir.empty())
    {
        projectRoot = MakeTempProjectPath();
        ownsTempProject = true;
    }
    else
    {
        projectRoot = options.ProjectDir;
        ownsTempProject = false;
    }

    std::error_code dirEc;
    std::filesystem::create_directories(projectRoot / "assets", dirEc);

    if (dirEc)
    {
        std::cerr << "Svarog: failed to create project directory '" << projectRoot.string()
                  << "': " << dirEc.message() << "\n";
        return false;
    }

    stateFilePath = projectRoot / k_StateFileName;

    vy::HostOptions hostOptions{};
    hostOptions.WriteDebounceMs = 200;
    hostOptions.EnableFileWatcher = true;
    hostOptions.EnableIndexWriter = true;
    hostOptions.AllowReadOnlyFallback = false;

    const vy::HostOpenResult opened = host.Open(projectRoot, typeRegistry, hostOptions);

    if (!opened.Succeeded())
    {
        std::cerr << "Svarog: VerityHost::Open failed for '" << projectRoot.string() << "'\n";
        return false;
    }

    return true;
}

bool SvarogApp::findOrSeedStarterLevel()
{
    {
        const vy::SnapshotHandle handle = host.ReadSnapshot();

        if (handle.IsValid())
        {
            for (const vy::AssetSnapshot* asset : handle->ListSortedById())
            {
                if (asset != nullptr && asset->Document.Header.Type == vy::k_WorldLevelTypeName)
                {
                    activeLevelId = asset->Document.Header.Id;
                    return true;
                }
            }
        }
    }

    const vy::ProposerId seedProposer{ .Kind = vy::ProposerKind::System, .Name = "SvarogSeed" };

    const vy::AssetId frameId = vy::GenerateAssetId();
    world::Frame frame{};
    frame.Shape = world::FlatPlaneFrame{ .ExtentMeters = 1000.0 };

    if (!EncodeAndSubmitAsset(host,
                              seedProposer,
                              "seed flat plane frame",
                              frameId,
                              vy::k_WorldFrameTypeName,
                              "world/flat_plane",
                              "FlatPlane",
                              foundation::reflect::GetTypeInfo<world::Frame>(),
                              &frame))
    {
        std::cerr << "Svarog: failed to seed world.Frame\n";
        return false;
    }

    const vy::AssetId levelId = vy::GenerateAssetId();
    world::Level level{};
    level.Frame = vy::Ref<world::Frame>{ .Id = frameId };
    level.StartPose = world::CameraPose
    {
        .Position = math::Double3{ 6.0, 4.5, 9.0 },
        .YawDeg = 35.0f,
        .PitchDeg = -22.0f,
    };
    level.TimeOfDayHours = timeOfDayHours;

    if (!EncodeAndSubmitAsset(host,
                              seedProposer,
                              "seed sandbox level",
                              levelId,
                              vy::k_WorldLevelTypeName,
                              "world/sandbox",
                              "Sandbox",
                              foundation::reflect::GetTypeInfo<world::Level>(),
                              &level))
    {
        std::cerr << "Svarog: failed to seed world.Level\n";
        return false;
    }

    activeLevelId = levelId;

    struct StarterSpec
    {
        const char* Name;
        world::PrimitiveShape Shape;
        math::Double3 Position;
        math::Float3 Color;
    };

    const std::array<StarterSpec, 4> starters
    {
        StarterSpec{ "Starter Box", world::PrimitiveShape::Box, math::Double3{ -3.0, 0.5, 0.0 }, math::Float3{ 0.85f, 0.42f, 0.36f } },
        StarterSpec{ "Starter Prism", world::PrimitiveShape::Prism, math::Double3{ -1.0, 0.5, 0.0 }, math::Float3{ 0.90f, 0.72f, 0.34f } },
        StarterSpec{ "Starter Cylinder", world::PrimitiveShape::Cylinder, math::Double3{ 1.0, 0.5, 0.0 }, math::Float3{ 0.42f, 0.78f, 0.52f } },
        StarterSpec{ "Starter Sphere", world::PrimitiveShape::Sphere, math::Double3{ 3.0, 0.5, 0.0 }, math::Float3{ 0.38f, 0.64f, 0.92f } },
    };

    for (int32_t i = 0; i < static_cast<int32_t>(starters.size()); ++i)
    {
        const StarterSpec& spec = starters[static_cast<size_t>(i)];
        world::PlacedItem item{};
        item.Position = spec.Position;
        world::PlaceholderBoxPayload payload{};
        payload.Shape = spec.Shape;
        payload.Color = spec.Color;
        item.Payload = payload;

        const vy::ui::SpawnItemResult spawned =
            editSession->SpawnItem(activeLevelId, spec.Name, item, vy::ui::MakeSortKey(i + 1));

        if (!spawned.Succeeded())
        {
            std::cerr << "Svarog: failed to seed starter primitive '" << spec.Name << "'\n";
            return false;
        }
    }

    return true;
}

void SvarogApp::applyLevelSettings()
{
    const vy::SnapshotHandle handle = host.ReadSnapshot();

    if (!handle.IsValid())
    {
        return;
    }

    const vy::FlattenedAssetResult flattened = vy::FlattenAsset(*handle, activeLevelId, typeRegistry);
    world::Level level{};
    std::vector<vy::AssetRefRecord> refs;
    std::vector<vy::BlobRef> blobs;
    std::vector<vy::VerityDiagnostic> diagnostics;

    if (!flattened.Succeeded() ||
        vy::DecodeTypedDataErased(foundation::reflect::GetTypeInfo<world::Level>(),
                                  &level,
                                  flattened.FlattenedDataJson,
                                  refs,
                                  blobs,
                                  diagnostics) != vy::VerityCode::Success)
    {
        shell.Log(dd::ui::LogLevel::Warning, "the level's start pose and time of day could not be read");
        return;
    }

    viewport.Camera().SetPose(level.StartPose);
    timeOfDayHours = level.TimeOfDayHours;
}

void SvarogApp::handleShortcuts()
{
    const ImGuiIO& io = ImGui::GetIO();

    // a focused panel sets WantCaptureKeyboard; only a text field should block shortcuts
    if (io.WantTextInput)
    {
        return;
    }

    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false))
    {
        const vy::CommitResult undone = editSession->Undo();
        shell.Log(dd::ui::LogLevel::Info,
                  std::format("undo: {}", undone.Succeeded() ? "ok" : "noop"));
    }

    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false))
    {
        const vy::CommitResult redone = editSession->Redo();
        shell.Log(dd::ui::LogLevel::Info,
                  std::format("redo: {}", redone.Succeeded() ? "ok" : "noop"));
    }

    // while the camera flies, WASD and QE belong to it
    if (!io.KeyCtrl && !io.KeyAlt && !viewport.Camera().IsFlying())
    {
        if (ImGui::IsKeyPressed(ImGuiKey_Q, false))
        {
            gizmo.SetMode(GizmoMode::Select);
        }

        if (ImGui::IsKeyPressed(ImGuiKey_W, false))
        {
            gizmo.SetMode(GizmoMode::Translate);
        }

        if (ImGui::IsKeyPressed(ImGuiKey_E, false))
        {
            gizmo.SetMode(GizmoMode::Rotate);
        }

        if (ImGui::IsKeyPressed(ImGuiKey_F, false))
        {
            viewport.FocusOn(selectedItemId);
        }
    }

    // the asset browser can select a level or a frame, which this key must not delete
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && viewport.IsPlacedItem(selectedItemId))
    {
        const vy::CommitResult deleted = editSession->DeleteItem(selectedItemId);

        if (deleted.Succeeded())
        {
            selectedItemId = vy::AssetId{};
            outlinerPanel.SelectItem(selectedItemId);
        }
    }
}

void SvarogApp::handleCommandLine(std::string_view line)
{
    shell.Log(dd::ui::LogLevel::Info, std::format("> {}", line));
    LogReplySink sink{ shell };
    agent::RunToolLine(toolRegistry, line, sink, 1);
}

void SvarogApp::handleAssetOpened(const vy::IndexedAsset& asset)
{
    if (asset.Id.IsValid())
    {
        selectedItemId = asset.Id;
        outlinerPanel.SelectItem(asset.Id);
    }
}

void SvarogApp::drawPanels()
{
    drawMainMenu();
    viewport.SetViewRect(shell.CentralRect());
    viewport.Interact(*editSession, outlinerPanel, selectedItemId, gizmo);

    outlinerPanel.SelectItem(selectedItemId);
    outlinerPanel.Draw(host, activeLevelId, editSession.get());

    // the outliner lists placed items only, so it drops a level or a frame that Content opened
    bool showsOtherAsset = false;

    if (selectedItemId.IsValid() && !viewport.IsPlacedItem(selectedItemId))
    {
        const vy::SnapshotHandle snapshot = host.ReadSnapshot();
        showsOtherAsset = snapshot.IsValid() && snapshot->Find(selectedItemId) != nullptr;
    }

    if (outlinerPanel.SelectedItemId().IsValid() || !showsOtherAsset)
    {
        selectedItemId = outlinerPanel.SelectedItemId();
    }

    // the browser panel draws into the current window
    if (hasReadIndex)
    {
        const dd::ui::CompactScope compact{};

        if (ImGui::Begin("Content"))
        {
            browserPanel.Draw(readIndex, shell.Theme());
        }

        ImGui::End();
    }

    drawPrimitivesPanel();
    drawViewportToolbar();

    // both bottom tabs must exist before one can be chosen
    if (contentFocusFrames > 0 && --contentFocusFrames == 0)
    {
        ImGui::SetWindowFocus("Content");
    }

    inspectorPanel.Draw(host, typeRegistry, selectedItemId, editSession.get(), inspector);
}

void SvarogApp::drawMainMenu()
{
    if (!ImGui::BeginMainMenuBar())
    {
        return;
    }

    if (ImGui::BeginMenu("File"))
    {
        if (ImGui::MenuItem("Save view"))
        {
            saveWorldStateToDisk();
        }

        if (ImGui::MenuItem("Load view"))
        {
            loadWorldStateFromDisk();
        }

        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Edit"))
    {
        if (ImGui::MenuItem("Undo", "Ctrl+Z"))
        {
            (void)editSession->Undo();
        }

        if (ImGui::MenuItem("Redo", "Ctrl+Y"))
        {
            (void)editSession->Redo();
        }

        ImGui::Separator();

        if (ImGui::BeginMenu("Editor"))
        {
            if (ImGui::BeginMenu("Color theme"))
            {
                constexpr std::array<dd::ui::ThemeName, 4> k_Themes
                {
                    dd::ui::ThemeName::GildedInk,
                    dd::ui::ThemeName::DeepSpace,
                    dd::ui::ThemeName::Fjord,
                    dd::ui::ThemeName::Slate,
                };

                for (const dd::ui::ThemeName theme : k_Themes)
                {
                    const std::string_view themeName = dd::ui::ToString(theme);
                    char label[32]{};
                    const size_t copyLen = std::min(themeName.size(), sizeof(label) - 1u);
                    std::memcpy(label, themeName.data(), copyLen);

                    if (ImGui::MenuItem(label, nullptr, shell.ActiveTheme() == theme))
                    {
                        shell.SetTheme(theme);
                    }
                }

                ImGui::EndMenu();
            }

            ImGui::EndMenu();
        }

        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("View"))
    {
        if (ImGui::MenuItem("Reset layout"))
        {
            shell.ResetLayout();
            contentFocusFrames = 2;
        }

        ImGui::EndMenu();
    }

    ImGui::EndMainMenuBar();
}

dd::ui::IconKind SvarogApp::iconOfItem(const vy::AssetId& item_id)
{
    switch (viewport.ShapeOf(item_id))
    {
    case world::PrimitiveShape::Prism:
        return dd::ui::IconKind::Prism;
    case world::PrimitiveShape::Cylinder:
        return dd::ui::IconKind::Cylinder;
    case world::PrimitiveShape::Sphere:
        return dd::ui::IconKind::Sphere;
    default:
        return dd::ui::IconKind::Box;
    }
}

void SvarogApp::drawViewportToolbar()
{
    const dd::ui::Rect central = shell.CentralRect();

    if (central.IsEmpty())
    {
        return;
    }

    struct Tool
    {
        const char* Id;
        std::string_view Key;
        dd::ui::IconKind Icon;
        GizmoMode Mode;
        std::string_view Tooltip;
    };

    constexpr std::array<Tool, 3> k_Tools
    {
        Tool{ "##select", "Q", dd::ui::IconKind::Select, GizmoMode::Select, "Select (Q)" },
        Tool{ "##move", "W", dd::ui::IconKind::Move, GizmoMode::Translate, "Move (W)" },
        Tool{ "##rotate", "E", dd::ui::IconKind::Rotate, GizmoMode::Rotate, "Rotate (E)" },
    };
    constexpr ImGuiWindowFlags k_Overlay = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking |
                                           ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize |
                                           ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoMove;
    const float inset = dd::ui::Px(shell.Theme().Spacing.Space2);
    const float padding = dd::ui::Px(shell.Theme().Spacing.Space1);

    ImGui::SetNextWindowPos(ImVec2{ central.MinX + inset, central.MinY + inset });
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{ padding, padding });
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dd::ui::Px(shell.Theme().Spacing.Radius));

    if (ImGui::Begin("##viewport_toolbar", nullptr, k_Overlay))
    {
        for (const Tool& tool : k_Tools)
        {
            const bool active = gizmo.Mode() == tool.Mode;

            if (dd::ui::DrawButton(dd::ui::ButtonParams
                {
                    .Id = tool.Id,
                    .Label = tool.Key,
                    .Kind = active ? dd::ui::ButtonKind::Primary : dd::ui::ButtonKind::Ghost,
                    .Icon = tool.Icon,
                    .Tooltip = tool.Tooltip,
                }))
            {
                gizmo.SetMode(tool.Mode);
            }

            ImGui::SameLine();
        }

        if (dd::ui::DrawButton(dd::ui::ButtonParams
            {
                .Id = "##focus",
                .Label = "F",
                .Kind = dd::ui::ButtonKind::Ghost,
                .Icon = dd::ui::IconKind::Focus,
                .Tooltip = "Focus on the selection (F)",
            }))
        {
            viewport.FocusOn(selectedItemId);
        }

        ImGui::SameLine(0.0f, dd::ui::Px(shell.Theme().Spacing.Space4));

        if (dd::ui::DrawButton(dd::ui::ButtonParams
            {
                .Id = "##undo",
                .Kind = dd::ui::ButtonKind::Ghost,
                .Icon = dd::ui::IconKind::Undo,
                .Tooltip = "Undo (Ctrl+Z)",
            }))
        {
            (void)editSession->Undo();
        }

        ImGui::SameLine();

        if (dd::ui::DrawButton(dd::ui::ButtonParams
            {
                .Id = "##redo",
                .Kind = dd::ui::ButtonKind::Ghost,
                .Icon = dd::ui::IconKind::Redo,
                .Tooltip = "Redo (Ctrl+Y)",
            }))
        {
            (void)editSession->Redo();
        }
    }

    ImGui::End();
    ImGui::PopStyleVar(2);
}

void SvarogApp::drawPrimitivesPanel()
{
    if (!ImGui::Begin("Place"))
    {
        ImGui::End();
        return;
    }

    struct Entry
    {
        world::PrimitiveShape Shape;
        dd::ui::IconKind Icon;
    };

    constexpr std::array<Entry, 4> k_Entries
    {
        Entry{ world::PrimitiveShape::Box, dd::ui::IconKind::Box },
        Entry{ world::PrimitiveShape::Prism, dd::ui::IconKind::Prism },
        Entry{ world::PrimitiveShape::Cylinder, dd::ui::IconKind::Cylinder },
        Entry{ world::PrimitiveShape::Sphere, dd::ui::IconKind::Sphere },
    };

    const dd::ui::TileParams tileSize{};
    const float step = dd::ui::Px(tileSize.Width) + ImGui::GetStyle().ItemSpacing.x;
    const int32_t columns = std::max(1, static_cast<int32_t>(ImGui::GetContentRegionAvail().x / step));

    for (int32_t index = 0; index < static_cast<int32_t>(k_Entries.size()); ++index)
    {
        const Entry& entry = k_Entries[static_cast<size_t>(index)];
        const std::string_view label = world::ToString(entry.Shape);

        if (index % columns != 0)
        {
            ImGui::SameLine();
        }

        ImGui::PushID(index);

        if (dd::ui::DrawTile(dd::ui::TileParams
            {
                .Id = "##place",
                .Label = label,
                .Icon = entry.Icon,
                .Tooltip = "Click to place, or drag into the view",
            }))
        {
            const vy::ui::SpawnItemResult spawned =
                outlinerPanel.SpawnPrimitive(*editSession, entry.Shape, viewport.SpawnPosition());

            if (spawned.Succeeded())
            {
                selectedItemId = spawned.ItemId;
            }
        }

        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None))
        {
            ImGui::SetDragDropPayload(k_PrimitiveDragPayloadType, &entry.Shape, sizeof(entry.Shape));
            ImGui::Text("Place %.*s", static_cast<int>(label.size()), label.data());
            ImGui::EndDragDropSource();
        }

        ImGui::PopID();
    }

    ImGui::End();
}

void SvarogApp::saveWorldStateToDisk()
{
    const world::WorldSaveState state
    {
        .LevelId = activeLevelId,
        .Pose = viewport.Camera().Pose(),
        .TimeOfDayHours = timeOfDayHours,
    };
    const world::WorldSaveError saved = world::SaveWorldState(stateFilePath, state);

    if (saved == world::WorldSaveError::Success)
    {
        shell.Log(dd::ui::LogLevel::Info, std::format("saved view: {}", stateFilePath.string()));
    }
    else
    {
        shell.Log(dd::ui::LogLevel::Error,
                  std::format("save failed: {}", world::ToString(saved)));
    }
}

void SvarogApp::loadWorldStateFromDisk()
{
    const std::expected<world::WorldSaveState, world::WorldSaveError> loaded =
        world::LoadWorldState(stateFilePath);

    if (loaded.has_value())
    {
        viewport.Camera().SetPose(loaded->Pose);
        timeOfDayHours = loaded->TimeOfDayHours;
        shell.Log(dd::ui::LogLevel::Info, std::format("loaded view: {}", stateFilePath.string()));
    }
    else
    {
        shell.Log(dd::ui::LogLevel::Error,
                  std::format("load failed: {}", world::ToString(loaded.error())));
    }
}

namespace
{
    void BuildSvarogLayout(uint32_t dockspace_id, float width, float height)
    {
        ImGui::DockBuilderRemoveNode(dockspace_id);
        ImGui::DockBuilderAddNode(dockspace_id,
                                  static_cast<ImGuiDockNodeFlags>(ImGuiDockNodeFlags_DockSpace) |
                                      static_cast<ImGuiDockNodeFlags>(ImGuiDockNodeFlags_PassthruCentralNode));
        ImGui::DockBuilderSetNodeSize(dockspace_id, ImVec2{ width, height });

        // Unreal's arrangement: placing on the left, outliner over details on the right, content and log below
        // sizes, not shares of the window, so that a reset in a large window matches the first launch
        constexpr float k_RightWidth = 370.0f;
        constexpr float k_BottomHeight = 260.0f;
        constexpr float k_PlaceWidth = 104.0f;
        constexpr float k_OutlinerFraction = 0.32f;
        constexpr float k_LargestFraction = 0.4f;

        const float dpiScale = ImGui::GetStyle().FontScaleDpi;
        const float rightFraction = std::min(k_RightWidth * dpiScale / width, k_LargestFraction);
        const float bottomFraction = std::min(k_BottomHeight * dpiScale / height, k_LargestFraction);

        ImGuiID centerId = dockspace_id;
        ImGuiID rightId = ImGui::DockBuilderSplitNode(centerId, ImGuiDir_Right, rightFraction, nullptr, &centerId);
        const ImGuiID bottomId =
            ImGui::DockBuilderSplitNode(centerId, ImGuiDir_Down, bottomFraction, nullptr, &centerId);
        const float placeFraction = (k_PlaceWidth * dpiScale) / (width * (1.0f - rightFraction));
        const ImGuiID leftId =
            ImGui::DockBuilderSplitNode(centerId, ImGuiDir_Left, placeFraction, nullptr, &centerId);
        const ImGuiID outlinerId =
            ImGui::DockBuilderSplitNode(rightId, ImGuiDir_Up, k_OutlinerFraction, nullptr, &rightId);

        ImGui::DockBuilderDockWindow("Place", leftId);
        ImGui::DockBuilderDockWindow("Outliner", outlinerId);
        ImGui::DockBuilderDockWindow("Details", rightId);
        ImGui::DockBuilderDockWindow("Content", bottomId);
        ImGui::DockBuilderDockWindow("Output log", bottomId);
        ImGui::DockBuilderFinish(dockspace_id);
    }

    std::filesystem::path MakeTempProjectPath()
    {
        const vy::AssetId suffix = vy::GenerateAssetId();
        return std::filesystem::temp_directory_path() / ("svarog_sandbox_" + suffix.ShortHex());
    }

    bool EncodeAndSubmitAsset(vy::VerityHost& host,
                              const vy::ProposerId& proposer,
                              std::string_view description,
                              const vy::AssetId& asset_id,
                              std::string_view type_name,
                              std::string_view logical_path,
                              std::string_view name,
                              const foundation::reflect::TypeInfo& type_info,
                              const void* value)
    {
        const vy::EncodeDataResult encoded = vy::EncodeTypedDataErased(type_info, value);

        if (!encoded.Succeeded())
        {
            return false;
        }

        vy::OpCreateAsset createOp{};
        createOp.Asset = asset_id;
        createOp.Type = std::string{ type_name };
        createOp.LogicalPath = std::string{ logical_path };
        createOp.Name = std::string{ name };
        createOp.InitialDataJson = encoded.DataJson;

        vy::Proposal proposal{};
        proposal.Proposer = proposer;
        proposal.Description = std::string{ description };
        proposal.Ops.push_back(std::move(createOp));

        const vy::CommitResult result = host.GetCommitter().Submit(proposal);
        return result.Succeeded();
    }
} // namespace
} // namespace svarog
