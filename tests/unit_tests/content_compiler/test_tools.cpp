#include <gtest/gtest.h>

#include "test_kinds.hpp"
#include "ArtifactStore.hpp"
#include "ChildWatchdog.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "Ingest.hpp"
#include "KindHealth.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "ScratchFolder.hpp"
#include "ToolKind.hpp"
#include "ToolRun.hpp"
#include "ToolTable.hpp"
#include "async/Scheduler.hpp"
#include "async/Task.hpp"
#include "async/WorkerThreads.hpp"
#include "content/Key.hpp"
#include "reflect/Describe.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

// last, because it defines a macro with the name Yield
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace tooltest
{
    constexpr uint64_t k_Megabyte = 1024ull * 1024ull;
    constexpr uint64_t k_ToolRam = 64 * k_Megabyte;

    struct RunParams
    {
        // The arguments of the helper, separated by spaces.
        std::string Arguments;
        std::string Input;
        std::string Output;
        // Only makes the recipe a different one.
        int32_t Tag{ 0 };
    };

    foundation::Task<cc::KindResult> RunHelper(const RunParams& params, cc::Inputs inputs, cc::Context& context);

    struct ToolUserKind
    {
        static constexpr std::string_view Name{ "tooltest.User" };
        static constexpr uint32_t Version{ 1 };
        static constexpr cc::StopUse StopUsage{ cc::StopUse::StopsEarly };
        static constexpr cc::ChildProcessRules ChildProcess{ .TimeoutSeconds = 20, .MaxCrashes = 3, .CrashWindowSeconds = 60 };
        using Params = RunParams;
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
            return k_ToolRam;
        }

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context)
        {
            return RunHelper(params, inputs, context);
        }
    };

    // ends its program after one second
    struct HastyKind : ToolUserKind
    {
        static constexpr std::string_view Name{ "tooltest.Hasty" };
        static constexpr cc::ChildProcessRules ChildProcess{ .TimeoutSeconds = 1, .MaxCrashes = 2, .CrashWindowSeconds = 60 };
    };

    struct NoRamKind : ToolUserKind
    {
        static constexpr std::string_view Name{ "tooltest.NoRam" };

        static uint64_t RamBytes(const Params&, const cc::Inputs&)
        {
            return 0;
        }
    };

    struct PlainKind
    {
        static constexpr std::string_view Name{ "tooltest.Plain" };
        static constexpr uint32_t Version{ 1 };
        using Params = RunParams;
        static constexpr std::array Slots = ToolUserKind::Slots;
        static constexpr std::array Outputs = ToolUserKind::Outputs;

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context)
        {
            return RunHelper(params, inputs, context);
        }
    };

    // Each of these breaks one rule of a kind that starts a program.
    struct NoTimeoutKind : ToolUserKind
    {
        static constexpr cc::ChildProcessRules ChildProcess{};
    };

    struct ShortWindowKind : ToolUserKind
    {
        static constexpr cc::ChildProcessRules ChildProcess{ .TimeoutSeconds = 20, .MaxCrashes = 3, .CrashWindowSeconds = 59 };
    };

    struct NoCrashesKind : ToolUserKind
    {
        static constexpr cc::ChildProcessRules ChildProcess{ .TimeoutSeconds = 20, .MaxCrashes = 0, .CrashWindowSeconds = 60 };
    };

    struct NeverStopsKind : ToolUserKind
    {
        static constexpr cc::StopUse StopUsage{ cc::StopUse::RunsToEnd };
    };

    struct UndeclaredToolKind : ToolUserKind
    {
        static constexpr std::array Slots
        {
            cc::Slot{ "Encoder", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes },
        };
    };

    struct OptionalToolKind : ToolUserKind
    {
        static constexpr std::array Slots
        {
            cc::Slot{ "Encoder", cc::SlotUse::Optional, cc::ArtifactKind::CpuBytes, cc::k_ToolPayload },
        };
    };

    // states ChildProcess and no RamBytes()
    struct UnlimitedKind : PlainKind
    {
        static constexpr cc::StopUse StopUsage{ cc::StopUse::StopsEarly };
        static constexpr cc::ChildProcessRules ChildProcess = ToolUserKind::ChildProcess;
    };
}

namespace foundation::reflect
{
    template<>
    struct Describe<tooltest::RunParams>
    {
        using T = tooltest::RunParams;

        static constexpr std::string_view Name = "tooltest.RunParams";
        static constexpr std::tuple Fields
        {
            Field<T, std::string>{ "Arguments", &T::Arguments },
            Field<T, std::string>{ "Input", &T::Input },
            Field<T, std::string>{ "Output", &T::Output },
            Field<T, int32_t>{ "Tag", &T::Tag },
        };
    };
}

namespace tooltest
{
    static_assert(cc::Kind<ToolUserKind>);
    static_assert(cc::Kind<HastyKind>);
    static_assert(cc::Kind<PlainKind>);
    static_assert(!cc::Kind<NoTimeoutKind>);
    static_assert(!cc::Kind<ShortWindowKind>);
    static_assert(!cc::Kind<NoCrashesKind>);
    static_assert(!cc::Kind<NeverStopsKind>);
    static_assert(!cc::Kind<UndeclaredToolKind>);
    static_assert(!cc::Kind<OptionalToolKind>);
    static_assert(!cc::Kind<UnlimitedKind>);

    foundation::Task<cc::KindResult> RunHelper(const RunParams& params, cc::Inputs inputs, cc::Context& context)
    {
        cc::ToolRun run;

        for (const auto part : params.Arguments | std::views::split(' '))
        {
            run.Arguments.emplace_back(part.begin(), part.end());
        }

        if (!params.Input.empty())
        {
            run.InputFiles.push_back(cc::ToolInputFile{ params.Input, std::as_bytes(std::span{ params.Input }) });
        }

        if (!params.Output.empty())
        {
            run.OutputFiles.push_back(params.Output);
        }

        cc::ToolResult result = co_await cc::RunTool(context, inputs.Get(0), std::move(run));

        if (result.Status != cc::KindStatus::Succeeded)
        {
            co_return cc::KindResult{ .Status = result.Status };
        }

        cc::Artifact text{ .Kind = cc::ArtifactKind::CpuBytes };

        if (params.Output.empty())
        {
            text.Bytes.append_range(std::as_bytes(std::span{ result.Stdout }));
        }
        else
        {
            text = std::move(result.Outputs[0]);
        }

        context.SetOutput(0, std::move(text));

        co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
    }

    constexpr std::chrono::seconds k_Deadline{ 30 };
    constexpr std::string_view k_Program{ "tool_helper.exe" };
    constexpr std::string_view k_Library{ "tool_helper_library.dll" };

    class ToolTest : public testing::Test
    {
    protected:
        void SetUp() override;
        void TearDown() override;

        [[nodiscard]] cc::ToolDescription Helper() const;
        [[nodiscard]] std::filesystem::path MakeToolFolder(std::string_view name) const;
        void AddKinds();
        // Makes the executor. Call it after the last change of the tools.
        void Start(int32_t worker_count);
        void Stop();
        // Returns the recipe of one run of the helper.
        [[nodiscard]] cc::RecipeId Recipe(std::string_view kind, const RunParams& params);
        bool TickUntil(const std::function<bool()>& is_done);
        bool Finish();
        [[nodiscard]] std::string TextOf(const cc::Root& root) const;
        [[nodiscard]] cc::Diagnostic ProblemOf(const cc::Root& root) const;
        [[nodiscard]] int32_t CountScratchEntries() const;

        UINT errorMode{ 0 };
        std::filesystem::path directory;
        std::unique_ptr<cc::ToolTable> toolTable{ std::make_unique<cc::ToolTable>() };
        cc::ToolTable& tools{ *toolTable };
        foundation::content::BlobKey helper;
        cc::KindRegistry registry;
        cc::RecipeTable recipes;
        std::vector<cc::IngestResult> graphs;
        std::unique_ptr<cc::ScratchFolder> scratch;
        std::unique_ptr<foundation::Scheduler> scheduler;
        std::unique_ptr<foundation::WorkerThreads> workers;
        std::unique_ptr<cc::Executor> executor;
    };

    void ToolTest::SetUp()
    {
        // The mode of an app that was started from the desktop. GoogleTest turns the dialogs off, and children inherit that.
        errorMode = SetErrorMode(0);
        const testing::TestInfo* const info = testing::UnitTest::GetInstance()->current_test_info();
        directory = std::filesystem::temp_directory_path() / std::format("cc_tools_{}_{}", info->name(), GetCurrentProcessId());
        std::filesystem::remove_all(directory);
        std::filesystem::create_directories(directory);
        AddKinds();
    }

    void ToolTest::TearDown()
    {
        Stop();
        // the table keeps the files open
        toolTable.reset();
        std::error_code error;
        std::filesystem::remove_all(directory, error);
        EXPECT_FALSE(error) << error.message();
        SetErrorMode(errorMode);
    }

    cc::ToolDescription ToolTest::Helper() const
    {
        return cc::ToolDescription
        {
            .Folder = std::filesystem::path{ TOOL_HELPER_FOLDER },
            .Program = std::string{ k_Program },
            .OtherFiles = { std::string{ k_Library } },
        };
    }

    std::filesystem::path ToolTest::MakeToolFolder(std::string_view name) const
    {
        const std::filesystem::path folder = directory / name;
        std::filesystem::create_directories(folder);

        for (const std::string_view file : { k_Program, k_Library })
        {
            std::filesystem::copy_file(std::filesystem::path{ TOOL_HELPER_FOLDER } / file, folder / file);
        }

        return folder;
    }

    void ToolTest::AddKinds()
    {
        ASSERT_TRUE(registry.Register<cc::ToolKind>().has_value());
        ASSERT_TRUE(registry.Register<ToolUserKind>().has_value());
        ASSERT_TRUE(registry.Register<HastyKind>().has_value());
        ASSERT_TRUE(registry.Register<NoRamKind>().has_value());
        ASSERT_TRUE(registry.Register<PlainKind>().has_value());
        registry.Freeze();
    }

    void ToolTest::Start(int32_t worker_count)
    {
        const std::expected<foundation::content::BlobKey, cc::Diagnostic> key = tools.Add(Helper());
        ASSERT_TRUE(key.has_value()) << key.error().Message;
        helper = *key;
        std::expected<std::unique_ptr<cc::ScratchFolder>, cc::Diagnostic> opened = cc::ScratchFolder::Open(directory / "scratch");
        ASSERT_TRUE(opened.has_value());
        scratch = std::move(*opened);
        scheduler = std::make_unique<foundation::Scheduler>();
        workers = std::make_unique<foundation::WorkerThreads>(*scheduler, worker_count);
        executor = std::make_unique<cc::Executor>(*scheduler, registry, recipes);
        executor->UseWorkers(*workers);
        executor->UseTools(tools, *scratch);
    }

    void ToolTest::Stop()
    {
        if (executor != nullptr)
        {
            executor->Shutdown();
            EXPECT_TRUE(TickUntil([this] { return executor->Idle(); }));
            scheduler->Tick();
        }

        executor.reset();
        workers.reset();
        scheduler.reset();
        scratch.reset();
    }

    cc::RecipeId ToolTest::Recipe(std::string_view kind, const RunParams& params)
    {
        cc::AuthoredGraph graph;
        graph.Nodes.push_back(cc::MakeToolNode(helper));
        const uint32_t user = cctest::AddNode(graph, kind, cc::ParamsBox::Make(params));
        cctest::Connect(graph, 0, "Tool", user, "Encoder");
        auto ingest = cc::Ingest(graph, registry, recipes);

        if (!ingest.has_value())
        {
            ADD_FAILURE() << ingest.error()[0].Message;
            return cc::RecipeId{};
        }

        graphs.push_back(std::move(*ingest));

        return graphs.back().NodeRecipes[user];
    }

    bool ToolTest::TickUntil(const std::function<bool()>& is_done)
    {
        const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + k_Deadline;

        while (!is_done())
        {
            if (std::chrono::steady_clock::now() > deadline)
            {
                return false;
            }

            scheduler->Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
        }

        return true;
    }

    bool ToolTest::Finish()
    {
        scheduler->Tick();

        return TickUntil([this] { return executor->Idle() && executor->RamInUse() == 0; });
    }

    std::string ToolTest::TextOf(const cc::Root& root) const
    {
        const cc::RootView view = root.View();

        if (view.State != cc::TargetState::Succeeded)
        {
            return view.Error.Code == cc::ContentErrorCode::Invalid ? "no result" : "failed: " + ProblemOf(root).Message;
        }

        const std::span<const std::byte> bytes = executor->Artifacts().Get(view.Outputs[0]).ReadBytes();

        return std::string{ reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    }

    cc::Diagnostic ToolTest::ProblemOf(const cc::Root& root) const
    {
        const cc::RootView view = root.View();

        if (view.State != cc::TargetState::Failed)
        {
            return cc::Diagnostic{ .Message = "the run did not fail" };
        }

        const std::span<const cc::Diagnostic> problems = executor->FailureDiagnostics(view.Error.Failure);

        return problems.empty() ? cc::Diagnostic{ .Message = "no diagnostic" } : problems[0];
    }

    int32_t ToolTest::CountScratchEntries() const
    {
        const std::filesystem::recursive_directory_iterator entries{ directory / "scratch" };

        // without the folder of this process
        return static_cast<int32_t>(std::distance(entries, std::filesystem::recursive_directory_iterator{})) - 1;
    }

    TEST_F(ToolTest, TheKeyComesFromEveryFileAndNotFromTheFolder)
    {
        const std::filesystem::path first = MakeToolFolder("first");
        const std::filesystem::path moved = MakeToolFolder("moved");
        const std::filesystem::path newLibrary = MakeToolFolder("newLibrary");
        std::ofstream{ newLibrary / k_Library, std::ios::binary | std::ios::app } << "x";
        cc::ToolDescription tool = Helper();

        tool.Folder = first;
        const auto key = tools.Add(tool);
        const auto again = tools.Add(tool);
        tool.Folder = moved;
        const auto movedKey = tools.Add(tool);
        tool.Folder = newLibrary;
        const auto newLibraryKey = tools.Add(tool);
        tool.OtherFiles.clear();
        const auto undeclared = tools.Add(tool);
        ASSERT_TRUE(key.has_value() && again.has_value() && movedKey.has_value() && newLibraryKey.has_value() && undeclared.has_value());

        EXPECT_EQ(*key, *again);
        EXPECT_EQ(*key, *movedKey);
        EXPECT_NE(*key, *newLibraryKey);
        EXPECT_NE(*key, *undeclared);
        EXPECT_NE(*newLibraryKey, *undeclared);
        EXPECT_NE(tools.FindProgram(*key), nullptr);
        EXPECT_EQ(tools.FindProgram(foundation::content::BlobKey{}), nullptr);
    }

    TEST_F(ToolTest, TheOrderOfTheFilesHasNoMeaningAndTheProgramAndTheNamesHaveOne)
    {
        const std::filesystem::path folder = MakeToolFolder("order");
        std::filesystem::copy_file(folder / k_Library, folder / "other.dll");
        const std::string program{ k_Program };
        const std::string library{ k_Library };

        const auto key = tools.Add({ folder, program, { library, "other.dll" } });
        const auto swapped = tools.Add({ folder, program, { "other.dll", library } });
        const auto otherProgram = tools.Add({ folder, library, { program, "other.dll" } });
        const auto oneName = tools.Add({ folder, program, { library } });
        const auto otherName = tools.Add({ folder, program, { "other.dll" } });
        ASSERT_TRUE(key.has_value() && swapped.has_value() && otherProgram.has_value() && oneName.has_value() && otherName.has_value());

        EXPECT_EQ(*key, *swapped);
        EXPECT_NE(*key, *otherProgram);
        EXPECT_NE(*oneName, *otherName);
    }

    TEST_F(ToolTest, AFileOutsideTheFolderAMissingFileAndADoubleOneAreRefused)
    {
        const std::string program{ k_Program };
        const std::filesystem::path folder = MakeToolFolder("bad");
        const std::string absolute = (folder / k_Library).string();

        for (const std::string& name : { std::string{ "missing.dll" }, std::string{ "../bad/tool_helper_library.dll" }, absolute,
                                         std::string{}, program })
        {
            const auto key = tools.Add({ folder, program, { name } });
            ASSERT_FALSE(key.has_value()) << name;
            EXPECT_EQ(key.error().Code, cc::DiagnosticCode::ToolNotReadable);
        }
    }

    TEST_F(ToolTest, NobodyCanReplaceAFileOfAToolInUse)
    {
        const std::filesystem::path folder = MakeToolFolder("locked");
        ASSERT_TRUE(tools.Add({ folder, std::string{ k_Program }, { std::string{ k_Library } } }).has_value());

        EXPECT_FALSE(std::ofstream(folder / k_Library, std::ios::binary | std::ios::app).is_open());
        std::error_code error;
        std::filesystem::remove(folder / k_Program, error);
        EXPECT_TRUE(error);
    }

    TEST_F(ToolTest, AProgramReadsItsInputAndWritesItsOutputInAFolderOfItsOwn)
    {
        Start(2);
        cc::Root marked{ *executor };
        cc::Root printed{ *executor };
        cc::Root listed{ *executor };
        marked.Retarget(Recipe(ToolUserKind::Name, { "mark in.txt out.txt", "in.txt", "out.txt" }), cc::Transience::Transient);
        printed.Retarget(Recipe(ToolUserKind::Name, { "print" }), cc::Transience::Transient);
        listed.Retarget(Recipe(ToolUserKind::Name, { "list names", "a.txt", "names" }), cc::Transience::Transient);
        ASSERT_TRUE(Finish());

        // the content of the input file is its name, and the DLL adds the mark
        EXPECT_EQ(TextOf(marked), "in.txt!");
        EXPECT_EQ(TextOf(printed), "printed");
        EXPECT_EQ(TextOf(listed), "a.txt;");
        EXPECT_EQ(CountScratchEntries(), 0);
    }

    TEST_F(ToolTest, AnErrorOfTheProgramFailsOnlyItsRow)
    {
        Start(2);

        // more than the limit of the kind, because an error is no crash
        for (int32_t tag = 0; tag < 5; ++tag)
        {
            cc::Root root{ *executor };
            root.Retarget(Recipe(ToolUserKind::Name, { .Arguments = "exit -1", .Tag = tag }), cc::Transience::Transient);
            ASSERT_TRUE(Finish());
            EXPECT_EQ(ProblemOf(root).Code, cc::DiagnosticCode::ToolFailed);
            EXPECT_NE(ProblemOf(root).Message.find("the helper gives up"), std::string::npos) << ProblemOf(root).Message;
        }

        EXPECT_TRUE(executor->BrokenKinds().empty());
        EXPECT_EQ(CountScratchEntries(), 0);
    }

    TEST_F(ToolTest, WhatAProgramDoesWrongIsReported)
    {
        Start(2);
        cc::Root noOutput{ *executor };
        cc::Root flood{ *executor };
        cc::Root badName{ *executor };
        cc::Root plain{ *executor };
        cc::Root noRam{ *executor };
        noOutput.Retarget(Recipe(ToolUserKind::Name, { .Arguments = "print", .Output = "never.txt" }), cc::Transience::Transient);
        flood.Retarget(Recipe(ToolUserKind::Name, { .Arguments = "flood 5000000" }), cc::Transience::Transient);
        badName.Retarget(Recipe(ToolUserKind::Name, { .Arguments = "print", .Output = "../out.txt" }), cc::Transience::Transient);
        plain.Retarget(Recipe(PlainKind::Name, { "print" }), cc::Transience::Transient);
        noRam.Retarget(Recipe(NoRamKind::Name, { "print" }), cc::Transience::Transient);
        ASSERT_TRUE(Finish());

        EXPECT_NE(ProblemOf(noOutput).Message.find("did not write \"never.txt\""), std::string::npos) << ProblemOf(noOutput).Message;
        EXPECT_NE(ProblemOf(flood).Message.find("use an output file"), std::string::npos) << ProblemOf(flood).Message;
        EXPECT_NE(ProblemOf(badName).Message.find("plain file name"), std::string::npos) << ProblemOf(badName).Message;
        EXPECT_NE(ProblemOf(plain).Message.find("states ChildProcess"), std::string::npos) << ProblemOf(plain).Message;
        EXPECT_NE(ProblemOf(noRam).Message.find("memory limit"), std::string::npos) << ProblemOf(noRam).Message;
    }

    TEST_F(ToolTest, AToolThatTheTableDoesNotHaveFails)
    {
        Start(1);
        helper = foundation::content::BlobKey{ .Low = 1, .High = 2 };
        cc::Root root{ *executor };
        root.Retarget(Recipe(ToolUserKind::Name, { "print" }), cc::Transience::Transient);
        ASSERT_TRUE(Finish());

        EXPECT_EQ(ProblemOf(root).Code, cc::DiagnosticCode::ToolNotReadable);
        // the cc.Tool node fails, and not the kind that uses it
        EXPECT_EQ(root.View().Error.Code, cc::ContentErrorCode::InputFailed);
        EXPECT_FALSE(cc::ReadToolArtifact(cc::Artifact{ .Kind = cc::ArtifactKind::CpuBytes }).has_value());
    }

    TEST_F(ToolTest, ACrashFailsItsRowAndTheOthersGoOn)
    {
        Start(2);
        cc::Root crashed{ *executor };
        cc::Root fine{ *executor };
        crashed.Retarget(Recipe(ToolUserKind::Name, { "crash" }), cc::Transience::Transient);
        fine.Retarget(Recipe(ToolUserKind::Name, { "print" }), cc::Transience::Transient);
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        ASSERT_TRUE(Finish());

        EXPECT_EQ(ProblemOf(crashed).Code, cc::DiagnosticCode::ToolCrashed);
        EXPECT_NE(ProblemOf(crashed).Message.find("0xC0000005"), std::string::npos) << ProblemOf(crashed).Message;
        EXPECT_NE(ProblemOf(crashed).Message.find("about to crash"), std::string::npos) << ProblemOf(crashed).Message;
        EXPECT_EQ(TextOf(fine), "printed");
        // Windows Error Reporting alone takes about four seconds
        EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds{ 3 });
        EXPECT_EQ(CountScratchEntries(), 0);
    }

    TEST_F(ToolTest, AMissingDllEndsTheProgramWithNoDialog)
    {
        const std::filesystem::path folder = MakeToolFolder("incomplete");
        std::filesystem::remove(folder / k_Library);
        Start(1);
        const auto incomplete = tools.Add({ folder, std::string{ k_Program }, {} });
        ASSERT_TRUE(incomplete.has_value());
        helper = *incomplete;
        cc::Root root{ *executor };
        root.Retarget(Recipe(HastyKind::Name, { "print" }), cc::Transience::Transient);
        ASSERT_TRUE(Finish());

        EXPECT_NE(ProblemOf(root).Message.find("a DLL is missing"), std::string::npos) << ProblemOf(root).Message;
    }

    TEST_F(ToolTest, TheStatedRamIsTheLimitOfTheProgram)
    {
        Start(1);
        cc::Root fits{ *executor };
        cc::Root tooLarge{ *executor };
        fits.Retarget(Recipe(ToolUserKind::Name, { "allocate 16" }), cc::Transience::Transient);
        tooLarge.Retarget(Recipe(ToolUserKind::Name, { "allocate 128" }), cc::Transience::Transient);
        ASSERT_TRUE(Finish());

        EXPECT_EQ(TextOf(fits), "");
        EXPECT_NE(ProblemOf(tooLarge).Message.find("memory limit of 64 MB"), std::string::npos) << ProblemOf(tooLarge).Message;
    }

    TEST_F(ToolTest, AProgramThatHangsIsEndedAndCountsAsACrash)
    {
        Start(2);
        cc::Root first{ *executor };
        cc::Root second{ *executor };
        first.Retarget(Recipe(HastyKind::Name, { "hang" }), cc::Transience::Transient);
        second.Retarget(Recipe(HastyKind::Name, { .Arguments = "hang", .Tag = 1 }), cc::Transience::Transient);
        ASSERT_TRUE(Finish());

        EXPECT_EQ(ProblemOf(first).Code, cc::DiagnosticCode::ToolTimedOut);
        EXPECT_EQ(ProblemOf(second).Code, cc::DiagnosticCode::ToolTimedOut);
        EXPECT_EQ(executor->BrokenKinds().size(), 1u);
        EXPECT_EQ(CountScratchEntries(), 0);
    }

    TEST_F(ToolTest, AProcessThatTheProgramLeftBehindBlocksNothing)
    {
        Start(1);
        cc::Root root{ *executor };
        root.Retarget(Recipe(ToolUserKind::Name, { "orphan" }), cc::Transience::Transient);
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        ASSERT_TRUE(Finish());

        EXPECT_EQ(TextOf(root), "");
        EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds{ 10 });
    }

    TEST_F(ToolTest, AProgramEndsWhenNobodyWantsItsResult)
    {
        Start(1);
        cc::Root root{ *executor };
        root.Retarget(Recipe(ToolUserKind::Name, { "hang" }), cc::Transience::Transient);
        ASSERT_TRUE(TickUntil([this] { return CountScratchEntries() == 1; }));
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        root.Clear();
        ASSERT_TRUE(Finish());

        EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds{ 5 });
        EXPECT_TRUE(executor->BrokenKinds().empty());
        EXPECT_EQ(CountScratchEntries(), 0);
    }

    TEST_F(ToolTest, AKindThatCrashesTooOftenStopsUntilItIsReset)
    {
        Start(1);

        for (int32_t tag = 0; tag < 3; ++tag)
        {
            EXPECT_TRUE(executor->BrokenKinds().empty());
            cc::Root root{ *executor };
            root.Retarget(Recipe(ToolUserKind::Name, { .Arguments = "crash", .Tag = tag }), cc::Transience::Transient);
            ASSERT_TRUE(Finish());
            EXPECT_EQ(ProblemOf(root).Code, cc::DiagnosticCode::ToolCrashed);
        }

        const std::optional<cc::KindId> kind = registry.Find(ToolUserKind::Name);
        EXPECT_EQ(executor->BrokenKinds(), std::vector<cc::KindId>{ *kind });

        // two good runs of the broken kind, and one of a kind that is not broken
        cc::Root first{ *executor };
        cc::Root second{ *executor };
        cc::Root other{ *executor };
        const uint64_t runsBefore = executor->RunsStarted();
        first.Retarget(Recipe(ToolUserKind::Name, { "print" }), cc::Transience::Transient);
        second.Retarget(Recipe(ToolUserKind::Name, { .Arguments = "print", .Tag = 1 }), cc::Transience::Transient);
        other.Retarget(Recipe(HastyKind::Name, { "print" }), cc::Transience::Transient);
        ASSERT_TRUE(Finish());

        EXPECT_EQ(first.View().Error.Code, cc::ContentErrorCode::KindBroken);
        EXPECT_EQ(ProblemOf(first).Code, cc::DiagnosticCode::KindBroken);
        EXPECT_EQ(first.View().Error.Failure, second.View().Error.Failure);
        EXPECT_EQ(TextOf(other), "printed");
        EXPECT_EQ(executor->RunsStarted(), runsBefore + 1);

        first.Retry();
        ASSERT_TRUE(Finish());
        EXPECT_EQ(first.View().Error.Code, cc::ContentErrorCode::KindBroken);

        executor->ResetBrokenKind(*kind);
        ASSERT_TRUE(Finish());
        EXPECT_EQ(TextOf(first), "printed");
        EXPECT_EQ(TextOf(second), "printed");
        EXPECT_TRUE(executor->BrokenKinds().empty());

        // the crashes before the reset are forgotten
        cc::Root again{ *executor };
        again.Retarget(Recipe(ToolUserKind::Name, { .Arguments = "crash", .Tag = 9 }), cc::Transience::Transient);
        ASSERT_TRUE(Finish());
        EXPECT_TRUE(executor->BrokenKinds().empty());
    }

    TEST_F(ToolTest, ARefusalKeepsItsReasonAfterTheUnusedRecipesAreFreed)
    {
        Start(1);

        for (int32_t tag = 0; tag < 3; ++tag)
        {
            cc::Root root{ *executor };
            root.Retarget(Recipe(ToolUserKind::Name, { .Arguments = "crash", .Tag = tag }), cc::Transience::Transient);
            ASSERT_TRUE(Finish());
        }

        graphs.clear();
        executor->FreeUnusedRecipes();
        cc::Root root{ *executor };
        root.Retarget(Recipe(ToolUserKind::Name, { "print" }), cc::Transience::Transient);
        ASSERT_TRUE(Finish());

        EXPECT_EQ(ProblemOf(root).Code, cc::DiagnosticCode::KindBroken);
    }

    TEST_F(ToolTest, RunsThatWaitForAWorkerDoNotStartAfterTheKindBreaks)
    {
        constexpr int32_t k_RunCount = 40;
        constexpr int32_t k_WorkerCount = 2;
        Start(k_WorkerCount);
        executor->SetRamBudget(k_RunCount * k_ToolRam);
        std::vector<std::unique_ptr<cc::Root>> roots;

        for (int32_t tag = 0; tag < k_RunCount; ++tag)
        {
            roots.push_back(std::make_unique<cc::Root>(*executor));
            roots.back()->Retarget(Recipe(ToolUserKind::Name, { .Arguments = "crash", .Tag = tag }), cc::Transience::Transient);
        }

        ASSERT_TRUE(Finish());
        // all of them had passed the first check
        EXPECT_EQ(executor->RunsStarted(), static_cast<uint64_t>(k_RunCount) + 1);

        const auto hasCrashed = [this](const std::unique_ptr<cc::Root>& root)
        {
            return ProblemOf(*root).Code == cc::DiagnosticCode::ToolCrashed;
        };
        const auto wasRefused = [](const std::unique_ptr<cc::Root>& root)
        {
            return root->View().Error.Code == cc::ContentErrorCode::KindBroken;
        };
        const auto crashes = std::ranges::count_if(roots, hasCrashed);
        EXPECT_GE(crashes, ToolUserKind::ChildProcess.MaxCrashes);
        // a worker takes its next run before the executor hears of the crash, once or twice
        EXPECT_LE(crashes, ToolUserKind::ChildProcess.MaxCrashes + 3 * k_WorkerCount);
        EXPECT_EQ(std::ranges::count_if(roots, wasRefused), k_RunCount - crashes);
    }

    TEST_F(ToolTest, ARunThatWasRefusedDuringAResetStartsAgain)
    {
        Start(1);
        executor->SetRamBudget(16 * k_ToolRam);
        std::vector<std::unique_ptr<cc::Root>> roots;

        for (int32_t tag = 0; tag < 3; ++tag)
        {
            roots.push_back(std::make_unique<cc::Root>(*executor));
            roots.back()->Retarget(Recipe(ToolUserKind::Name, { .Arguments = "crash", .Tag = tag }), cc::Transience::Transient);
        }

        // these wait behind the crashes for the only worker
        for (int32_t tag = 0; tag < 8; ++tag)
        {
            roots.push_back(std::make_unique<cc::Root>(*executor));
            roots.back()->Retarget(Recipe(ToolUserKind::Name, { .Arguments = "print", .Tag = tag }), cc::Transience::Transient);
        }

        ASSERT_TRUE(TickUntil([this] { return !executor->BrokenKinds().empty(); }));
        // the worker refuses what is left, and the executor does not look at it before the reset
        std::this_thread::sleep_for(std::chrono::milliseconds{ 500 });
        executor->ResetBrokenKind(*registry.Find(ToolUserKind::Name));
        ASSERT_TRUE(Finish());

        for (size_t index = 3; index < roots.size(); ++index)
        {
            EXPECT_EQ(TextOf(*roots[index]), "printed");
        }
    }

    TEST_F(ToolTest, TheScratchFolderOfAnEndedProcessIsDeletedAndOthersStay)
    {
        const std::filesystem::path parent = directory / "scratch";
        // the start time 1 cannot be the one of a process that runs
        const std::filesystem::path ended = parent / std::format("cc-run-{}-1", GetCurrentProcessId());
        const std::filesystem::path foreign = parent / "cc-run-notes";
        const std::filesystem::path similar = parent / std::format("cc-run-{}-1-copy", GetCurrentProcessId());

        for (const std::filesystem::path& folder : { ended, foreign, similar })
        {
            std::filesystem::create_directories(folder / "1");
        }

        const auto opened = cc::ScratchFolder::Open(parent);
        ASSERT_TRUE(opened.has_value());
        const std::filesystem::path run = (*opened)->NextRunFolder();
        EXPECT_NE(run, (*opened)->NextRunFolder());
        EXPECT_TRUE(std::filesystem::exists(run.parent_path()));

        // a second one of a process that runs, as another editor would do it
        const auto second = cc::ScratchFolder::Open(parent);
        EXPECT_TRUE(std::filesystem::exists(run.parent_path()));

        EXPECT_FALSE(std::filesystem::exists(ended));
        EXPECT_TRUE(std::filesystem::exists(foreign));
        EXPECT_TRUE(std::filesystem::exists(similar));
    }

    constexpr int64_t k_Second = 1'000'000'000;

    TEST(KindHealthTest, OnlyCrashesInsideTheWindowCount)
    {
        constexpr cc::ChildProcessRules k_Rules{ .TimeoutSeconds = 10, .MaxCrashes = 3, .CrashWindowSeconds = 60 };
        cc::KindHealth health;

        EXPECT_FALSE(health.NoteCrash(k_Rules, 100 * k_Second));
        EXPECT_FALSE(health.NoteCrash(k_Rules, 130 * k_Second));
        // the first one is 61 seconds old
        EXPECT_FALSE(health.NoteCrash(k_Rules, 161 * k_Second));
        EXPECT_TRUE(health.NoteCrash(k_Rules, 190 * k_Second));

        health.Break(cc::FailureId{ 7 });
        EXPECT_TRUE(health.IsBroken());
        EXPECT_FALSE(health.NoteCrash(k_Rules, 191 * k_Second));
        health.Reset();
        EXPECT_FALSE(health.IsBroken());
        EXPECT_FALSE(health.NoteCrash(k_Rules, 192 * k_Second));
    }

    TEST(ChildWatchdogTest, ALongGapCountsAsOneSecond)
    {
        cc::detail::ChildWatchdog watchdog{ 3, 0 };

        EXPECT_FALSE(watchdog.IsOver(k_Second / 2));
        // the laptop slept for an hour
        EXPECT_FALSE(watchdog.IsOver(3600 * k_Second));
        EXPECT_FALSE(watchdog.IsOver(3601 * k_Second));
        EXPECT_TRUE(watchdog.IsOver(3602 * k_Second));
    }

    TEST(ChildWatchdogTest, ManyShortLooksAddUpToTheTimeThatPassed)
    {
        cc::detail::ChildWatchdog watchdog{ 1, 0 };

        for (int64_t look = 1; look < 10; ++look)
        {
            EXPECT_FALSE(watchdog.IsOver(look * k_Second / 10)) << look;
        }

        EXPECT_TRUE(watchdog.IsOver(k_Second));
    }
}
