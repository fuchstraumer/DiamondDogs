#include "ArtifactTable.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "ScratchFolder.hpp"
#include "ToolKind.hpp"
#include "ToolRun.hpp"
#include "ToolTable.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "async/Scheduler.hpp"
#include "async/Task.hpp"
#include "async/WorkerThreads.hpp"
#include "content/Key.hpp"
#include "imgui.h"
#include "reflect/Describe.hpp"
#include "verity/VerityIds.hpp"
#include "verity/ui/CookHealthPanel.hpp"
#include <gtest/gtest.h>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
class CookHealthPanelTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        imguiContext = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2{ 1024.0f, 768.0f };
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    }

    void TearDown() override
    {
        if (imguiContext != nullptr)
        {
            ImGui::DestroyContext(imguiContext);
            imguiContext = nullptr;
        }
    }

    void drawFrames(vy::ui::CookHealthPanel& panel,
                    cc::Executor& executor,
                    const cc::KindRegistry& registry,
                    int32_t frame_count) const
    {
        const dd::ui::UiTheme theme = dd::ui::MakeEditorTheme();
        dd::ui::Frame frame{};
        frame.Theme = &theme;

        for (int32_t frameIndex = 0; frameIndex < frame_count; ++frameIndex)
        {
            ImGui::NewFrame();
            dd::ui::FrameScope frameScope{ frame };

            if (ImGui::Begin("Cook Health Test"))
            {
                panel.Draw(executor, registry);
            }

            ImGui::End();
            ImGui::Render();
        }
    }

    ImGuiContext* imguiContext{ nullptr };
};

bool TickUntil(foundation::Scheduler& scheduler, const std::function<bool()>& is_done)
{
    constexpr std::chrono::seconds k_Deadline{ 30 };
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + k_Deadline;

    while (!is_done())
    {
        if (std::chrono::steady_clock::now() > deadline)
        {
            return false;
        }

        scheduler.Tick();
        std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
    }

    return true;
}
} // namespace

TEST_F(CookHealthPanelTest, HealthyExecutorShowsNoBrokenKindsAndDrawsCleanly)
{
    foundation::Scheduler scheduler;
    cc::KindRegistry registry;
    registry.Freeze();
    cc::RecipeTable recipes;
    cc::Executor executor{ scheduler, registry, recipes };

    vy::ui::CookHealthPanel panel;
    panel.Sync(executor, registry);
    EXPECT_FALSE(panel.HasBrokenKinds());
    EXPECT_EQ(panel.BrokenCount(), 0);
    EXPECT_TRUE(panel.BrokenEntries().empty());

    drawFrames(panel, executor, registry, 3);
    EXPECT_FALSE(panel.HasBrokenKinds());
    EXPECT_EQ(panel.BrokenCount(), 0);

    executor.Shutdown();
    EXPECT_TRUE(TickUntil(scheduler, [&executor] { return executor.Idle(); }));
}

#ifdef _WIN32
namespace
{
struct CrashToolParams
{
    std::string Arguments;
    int32_t Tag{ 0 };
};

foundation::Task<cc::KindResult> RunCrashTool(const CrashToolParams& params,
                                              cc::Inputs inputs,
                                              cc::Context& context)
{
    cc::ToolRun run;
    run.Arguments.push_back(params.Arguments);

    cc::ToolResult result = co_await cc::RunTool(context, inputs.Get(0), std::move(run));

    if (result.Status != cc::KindStatus::Succeeded)
    {
        co_return cc::KindResult{ .Status = result.Status };
    }

    cc::Artifact output{ .Kind = cc::ArtifactKind::CpuBytes };
    const std::span<const std::byte> bytes = std::as_bytes(std::span{ result.Stdout });
    output.Bytes.assign(bytes.begin(), bytes.end());
    context.SetOutput(0, std::move(output));
    co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
}

struct CrashableToolKind
{
    static constexpr std::string_view Name{ "vy_ui_test.CrashTool" };
    static constexpr uint32_t Version{ 1 };
    static constexpr cc::StopUse StopUsage{ cc::StopUse::StopsEarly };
    static constexpr cc::ChildProcessRules ChildProcess{
        .TimeoutSeconds = 20,
        .MaxCrashes = 2,
        .CrashWindowSeconds = 60,
    };
    using Params = CrashToolParams;
    static constexpr std::array Slots
    {
        cc::Slot{ "Encoder", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, cc::k_ToolPayload },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ "Text", cc::ArtifactKind::CpuBytes },
    };

    static uint64_t RamBytes(const Params&, const cc::Inputs&)
    {
        return 64ull * 1024ull * 1024ull;
    }

    static foundation::Task<cc::KindResult> Run(const Params& params,
                                                cc::Inputs inputs,
                                                cc::Context& context)
    {
        return RunCrashTool(params, std::move(inputs), context);
    }
};
} // namespace

namespace foundation::reflect
{
template<>
struct Describe<CrashToolParams>
{
    using T = CrashToolParams;
    static constexpr std::string_view Name = "vy_ui_test.CrashToolParams";
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "Arguments", &T::Arguments, {} },
        Field<T, int32_t>{ "Tag", &T::Tag, {} },
    };
};
} // namespace foundation::reflect

namespace
{
cc::RecipeId MakeCrashToolRecipe(const foundation::content::BlobKey& helper_key,
                                 const CrashToolParams& params,
                                 const cc::KindRegistry& registry,
                                 cc::RecipeTable& recipes,
                                 std::vector<cc::IngestResult>& graphs)
{
    cc::AuthoredGraph graph;
    graph.Nodes.push_back(cc::MakeToolNode(helper_key));
    graph.Nodes.push_back(cc::AuthoredNode{
        .KindName = std::string{ CrashableToolKind::Name },
        .Params = cc::ParamsBox::Make(params),
    });
    graph.Edges.push_back(cc::AuthoredEdge{
        .FromNode = 0,
        .FromOutput = "Tool",
        .ToNode = 1,
        .ToSlot = "Encoder",
    });

    std::expected<cc::IngestResult, std::vector<cc::Diagnostic>> ingested = cc::Ingest(graph, registry, recipes);

    if (!ingested.has_value())
    {
        ADD_FAILURE() << ingested.error()[0].Message;
        return cc::RecipeId{};
    }

    graphs.push_back(std::move(*ingested));
    return graphs.back().NodeRecipes[1];
}
} // namespace

TEST_F(CookHealthPanelTest, BrokenChildProcessKindSurfacesAndRecoversViaReset)
{
    static_assert(cc::Kind<CrashableToolKind>);

    const vy::AssetId unique = vy::GenerateAssetId();
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path() / ("vy_ui_cook_health_" + unique.ShortHex());
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);

    cc::KindRegistry registry;
    ASSERT_TRUE(registry.Register<cc::ToolKind>().has_value());
    ASSERT_TRUE(registry.Register<CrashableToolKind>().has_value());
    registry.Freeze();

    const std::optional<cc::KindId> kindId = registry.Find(CrashableToolKind::Name);
    ASSERT_TRUE(kindId.has_value());

    std::unique_ptr<cc::ToolTable> toolTable = std::make_unique<cc::ToolTable>();
    const cc::ToolDescription toolDesc{
        .Folder = std::filesystem::path{ VERITY_UI_TOOL_HELPER_FOLDER },
        .Program = "tool_helper.exe",
        .OtherFiles = { "tool_helper_library.dll" },
    };
    const std::expected<foundation::content::BlobKey, cc::Diagnostic> helperKey = toolTable->Add(toolDesc);
    ASSERT_TRUE(helperKey.has_value()) << helperKey.error().Message;

    std::expected<std::unique_ptr<cc::ScratchFolder>, cc::Diagnostic> openedScratch =
        cc::ScratchFolder::Open(directory / "scratch");
    ASSERT_TRUE(openedScratch.has_value());
    std::unique_ptr<cc::ScratchFolder> scratch = std::move(*openedScratch);

    cc::RecipeTable recipes;
    std::vector<cc::IngestResult> graphs;
    std::unique_ptr<foundation::Scheduler> scheduler = std::make_unique<foundation::Scheduler>();
    std::unique_ptr<foundation::WorkerThreads> workers = std::make_unique<foundation::WorkerThreads>(*scheduler, 1);
    std::unique_ptr<cc::Executor> executor = std::make_unique<cc::Executor>(*scheduler, registry, recipes);
    executor->UseWorkers(*workers);
    executor->UseTools(*toolTable, *scratch);

    auto finish = [&]
    {
        scheduler->Tick();
        return TickUntil(*scheduler, [&] { return executor->Idle() && executor->RamInUse() == 0; });
    };

    // Crash twice to exceed CrashableToolKind::ChildProcess.MaxCrashes.
    for (int32_t tag = 0; tag < 2; ++tag)
    {
        cc::Root crashRoot{ *executor };
        crashRoot.Retarget(
            MakeCrashToolRecipe(*helperKey, { .Arguments = "crash", .Tag = tag }, registry, recipes, graphs),
            cc::Transience::Transient);
        ASSERT_TRUE(finish());
    }

    ASSERT_EQ(executor->BrokenKinds().size(), 1u);

    vy::ui::CookHealthPanel panel;
    panel.Sync(*executor, registry);
    ASSERT_TRUE(panel.HasBrokenKinds());
    ASSERT_EQ(panel.BrokenCount(), 1);
    EXPECT_EQ(panel.BrokenEntries()[0].Id, *kindId);
    EXPECT_EQ(panel.BrokenEntries()[0].KindName, CrashableToolKind::Name);

    drawFrames(panel, *executor, registry, 3);
    EXPECT_EQ(panel.BrokenCount(), 1);

    EXPECT_TRUE(panel.ResetKind(*executor, *kindId));
    EXPECT_FALSE(panel.ResetKind(*executor, *kindId));
    EXPECT_TRUE(executor->BrokenKinds().empty());
    EXPECT_FALSE(panel.HasBrokenKinds());
    EXPECT_EQ(panel.BrokenCount(), 0);

    // Subsequent valid run succeeds after reset.
    {
        cc::Root goodRoot{ *executor };
        goodRoot.Retarget(
            MakeCrashToolRecipe(*helperKey, { .Arguments = "print", .Tag = 100 }, registry, recipes, graphs),
            cc::Transience::Transient);
        ASSERT_TRUE(finish());
        ASSERT_EQ(goodRoot.View().State, cc::TargetState::Succeeded);
        const std::span<const std::byte> bytes = executor->Artifacts().Get(goodRoot.View().Outputs[0]).ReadBytes();
        const std::string text{ reinterpret_cast<const char*>(bytes.data()), bytes.size() };
        EXPECT_EQ(text, "printed");
    }

    // Second cycle: trigger break again and clear via ResetAll.
    for (int32_t tag = 200; tag < 202; ++tag)
    {
        cc::Root crashRoot{ *executor };
        crashRoot.Retarget(
            MakeCrashToolRecipe(*helperKey, { .Arguments = "crash", .Tag = tag }, registry, recipes, graphs),
            cc::Transience::Transient);
        ASSERT_TRUE(finish());
    }

    panel.Sync(*executor, registry);
    ASSERT_EQ(panel.BrokenCount(), 1);
    EXPECT_EQ(panel.ResetAll(*executor), 1);
    EXPECT_TRUE(executor->BrokenKinds().empty());
    EXPECT_EQ(panel.BrokenCount(), 0);

    executor->Shutdown();
    EXPECT_TRUE(TickUntil(*scheduler, [&] { return executor->Idle(); }));
    scheduler->Tick();

    executor.reset();
    workers.reset();
    scheduler.reset();
    scratch.reset();
    toolTable.reset();

    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
}
#endif
