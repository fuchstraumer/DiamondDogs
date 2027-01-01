#include "SvarogApp.hpp"
#include "EditorShell.hpp"
#include "ImGuiModule.hpp"
#include "InputFrame.hpp"
#include "OutputLog.hpp"
#include "SvarogGizmo.hpp"
#include "SvarogViewport.hpp"
#include "ToolLine.hpp"
#include "ToolReply.hpp"
#include "ToolRegistry.hpp"
#include "ToolResult.hpp"
#include "ToolServer.hpp"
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
#include "verity/ui/WorldEditSession.hpp"
#include "world/WorldSave.hpp"
#include "world/WorldTypes.hpp"
#include <array>
#include <cstdint>
#include <cstdio>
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

    shell.Draw(Delegate<void()>::Create<SvarogApp, &SvarogApp::drawPanels>(this));

    // the panels may have edited the level
    viewport.SyncWorld(host, activeLevelId, typeRegistry, *editSession);
    viewport.BuildScene(selectedItemId);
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
        viewport.MarkOverlayDirty();
        shell.Log(dd::ui::LogLevel::Info,
                  std::format("undo: {}", undone.Succeeded() ? "ok" : "noop"));
    }

    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false))
    {
        const vy::CommitResult redone = editSession->Redo();
        viewport.MarkOverlayDirty();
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
            viewport.MarkOverlayDirty();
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
    viewport.Interact(*editSession, outlinerPanel, selectedItemId, gizmo);

    outlinerPanel.SelectItem(selectedItemId);
    outlinerPanel.Draw(host, activeLevelId, editSession.get());
    selectedItemId = outlinerPanel.SelectedItemId();

    // the browser panel draws into the current window
    if (hasReadIndex)
    {
        if (ImGui::Begin("Asset Browser"))
        {
            browserPanel.Draw(readIndex, shell.Theme());
        }

        ImGui::End();
    }

    drawPrimitivesPanel();
    drawToolbarPanel();

    inspectorPanel.Draw(host, typeRegistry, selectedItemId, editSession.get(), inspector);
}

void SvarogApp::drawToolbarPanel()
{
    if (!ImGui::Begin("Svarog"))
    {
        ImGui::End();
        return;
    }

    if (ImGui::Button("Undo"))
    {
        (void)editSession->Undo();
        viewport.MarkOverlayDirty();
    }

    ImGui::SameLine();

    if (ImGui::Button("Redo"))
    {
        (void)editSession->Redo();
        viewport.MarkOverlayDirty();
    }

    ImGui::Separator();

    if (ImGui::RadioButton("Select (Q)", gizmo.Mode() == GizmoMode::Select))
    {
        gizmo.SetMode(GizmoMode::Select);
    }

    if (ImGui::RadioButton("Translate (W)", gizmo.Mode() == GizmoMode::Translate))
    {
        gizmo.SetMode(GizmoMode::Translate);
    }

    if (ImGui::RadioButton("Rotate (E)", gizmo.Mode() == GizmoMode::Rotate))
    {
        gizmo.SetMode(GizmoMode::Rotate);
    }

    ImGui::Separator();

    if (ImGui::Button("Save State"))
    {
        saveWorldStateToDisk();
    }

    ImGui::SameLine();

    if (ImGui::Button("Load State"))
    {
        loadWorldStateFromDisk();
    }

    ImGui::SameLine();

    if (ImGui::Button("Reset Layout"))
    {
        shell.ResetLayout();
    }

    ImGui::Text("Items: %d", viewport.LoweredBoxCount());
    ImGui::End();
}

void SvarogApp::drawPrimitivesPanel()
{
    if (!ImGui::Begin("Primitives"))
    {
        ImGui::End();
        return;
    }

    ImGui::TextUnformatted("Click to spawn or drag onto viewport:");
    ImGui::Spacing();

    const std::array<world::PrimitiveShape, 4> shapes
    {
        world::PrimitiveShape::Box,
        world::PrimitiveShape::Prism,
        world::PrimitiveShape::Cylinder,
        world::PrimitiveShape::Sphere,
    };

    for (const world::PrimitiveShape shape : shapes)
    {
        const std::string_view label = world::ToString(shape);

        if (ImGui::Button(std::string{ label }.c_str(), ImVec2{ -1.0f, 0.0f }))
        {
            const vy::ui::SpawnItemResult spawned = outlinerPanel.SpawnPrimitive(*editSession, shape, viewport.SpawnPosition());

            if (spawned.Succeeded())
            {
                selectedItemId = spawned.ItemId;
                viewport.MarkOverlayDirty();
            }
        }

        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None))
        {
            ImGui::SetDragDropPayload(k_PrimitiveDragPayloadType, &shape, sizeof(shape));
            ImGui::Text("Spawn %.*s", static_cast<int>(label.size()), label.data());
            ImGui::EndDragDropSource();
        }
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
        shell.Log(dd::ui::LogLevel::Info, std::format("saved state: {}", stateFilePath.string()));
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
        shell.Log(dd::ui::LogLevel::Info, std::format("loaded state: {}", stateFilePath.string()));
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

        ImGuiID centerId = dockspace_id;
        ImGuiID leftId = ImGui::DockBuilderSplitNode(centerId, ImGuiDir_Left, 0.20f, nullptr, &centerId);
        ImGuiID rightId = ImGui::DockBuilderSplitNode(centerId, ImGuiDir_Right, 0.24f, nullptr, &centerId);
        ImGuiID bottomId = ImGui::DockBuilderSplitNode(centerId, ImGuiDir_Down, 0.22f, nullptr, &centerId);

        ImGuiID leftBottomId = ImGui::DockBuilderSplitNode(leftId, ImGuiDir_Down, 0.35f, nullptr, &leftId);
        ImGuiID leftMidId = ImGui::DockBuilderSplitNode(leftId, ImGuiDir_Down, 0.45f, nullptr, &leftId);

        ImGuiID rightTopId = ImGui::DockBuilderSplitNode(rightId, ImGuiDir_Up, 0.22f, nullptr, &rightId);

        ImGui::DockBuilderDockWindow("Level Outliner", leftId);
        ImGui::DockBuilderDockWindow("Primitives", leftMidId);
        ImGui::DockBuilderDockWindow("Asset Browser", leftBottomId);

        ImGui::DockBuilderDockWindow("Svarog", rightTopId);
        ImGui::DockBuilderDockWindow("Asset Inspector", rightId);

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
