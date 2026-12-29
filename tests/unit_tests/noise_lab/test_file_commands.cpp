#include "DocumentFile.hpp"
#include "EditProposal.hpp"
#include "FileCommands.hpp"
#include "GraphDocument.hpp"
#include "KindRegistry.hpp"
#include "ParameterEdits.hpp"
#include "ParamsBox.hpp"
#include "RecoveryFolder.hpp"
#include "TextFile.hpp"
#include "process/ProcessIdentity.hpp"
#include "test_document_kinds.hpp"
#include <gtest/gtest.h>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace
{
    using noise_lab::FileCommand;
    using noise_lab::PickResult;

    constexpr int32_t k_Save = 0;
    constexpr int32_t k_DoNotSave = 1;
    constexpr int32_t k_Cancel = 2;

    cc::ParamsBox KeepParams(const cc::ParamsBox& node_params, const cc::ParamsBox&)
    {
        return node_params;
    }

    // Answers in the order of Answers, and then cancels.
    class ListedPicker final : public noise_lab::FilePicker
    {
    public:
        std::expected<std::filesystem::path, PickResult> PickOpen(const std::filesystem::path& folder) override
        {
            return next(folder);
        }

        std::expected<std::filesystem::path, PickResult> PickSave(const std::filesystem::path& folder,
                                                                  const std::filesystem::path& name) override
        {
            LastName = name;

            return next(folder);
        }

        std::deque<std::expected<std::filesystem::path, PickResult>> Answers;
        std::filesystem::path LastFolder;
        std::filesystem::path LastName;
        int32_t Calls{ 0 };

    private:
        std::expected<std::filesystem::path, PickResult> next(const std::filesystem::path& folder)
        {
            LastFolder = folder;
            ++Calls;

            if (Answers.empty())
            {
                return std::unexpected(PickResult::Cancelled);
            }

            const std::expected<std::filesystem::path, PickResult> answer = Answers.front();
            Answers.pop_front();

            return answer;
        }
    };

    class FileCommandsTest : public ::testing::Test
    {
    protected:
        FileCommandsTest()
        {
            doctest::RegisterDocumentKinds(kinds);
            settings = graphdoc::GraphSettings{ .Value = cc::ParamsBox::Make(doctest::ScaleParams{}), .Apply = &KeepParams };
            folder = std::filesystem::temp_directory_path() /
                     ("file commands " + std::to_string(foundation::process::CurrentProcess().Id));
            std::filesystem::remove_all(folder);
            std::filesystem::create_directories(folder / "recovery");
            document.emplace(kinds, settings);
            edits.emplace(*document, nullptr);
            StartFiles();
        }

        ~FileCommandsTest() override
        {
            std::error_code ignored;
            std::filesystem::remove_all(folder, ignored);
        }

        void StartFiles()
        {
            files.emplace(*document, *edits, picker, settings, graphdoc::RecoveryFolder{ folder / "recovery" });
        }

        void Add()
        {
            ASSERT_TRUE(document->AddNode("doc.Number", {}).has_value());
        }

        // A file with that many nodes, without touching the document.
        std::filesystem::path MakeFile(std::string_view name, int32_t node_count)
        {
            graphdoc::GraphDocument other{ kinds, settings };

            for (int32_t node = 0; node < node_count; ++node)
            {
                EXPECT_TRUE(other.AddNode("doc.Number", {}).has_value());
            }

            const std::filesystem::path path = folder / name;
            EXPECT_TRUE(cc::ReplaceTextFile(path, graphdoc::WriteDocumentJson(other).value()));

            return path;
        }

        size_t RecoveryFiles() const
        {
            return static_cast<size_t>(std::distance(std::filesystem::directory_iterator{ folder / "recovery" }, {}));
        }

        size_t Nodes() const
        {
            return document->Nodes().size();
        }

        std::filesystem::path folder;
        cc::KindRegistry kinds;
        graphdoc::GraphSettings settings;
        std::optional<graphdoc::GraphDocument> document;
        std::optional<noise_lab::ParameterEdits> edits;
        ListedPicker picker;
        std::optional<noise_lab::FileCommands> files;
    };
}

TEST_F(FileCommandsTest, SaveAsksForANameOnce)
{
    EXPECT_EQ(files->Name(), "Untitled");
    Add();
    EXPECT_TRUE(files->IsChanged());
    // the author changed their mind
    files->Run(FileCommand::Save);
    EXPECT_TRUE(files->IsChanged());
    EXPECT_EQ(files->Asked(), nullptr);

    const std::filesystem::path path = folder / "hills.noise.json";
    picker.Answers.push_back(path);
    files->Run(FileCommand::Save);
    EXPECT_FALSE(files->IsChanged());
    EXPECT_EQ(files->Name(), "hills");
    EXPECT_EQ(picker.LastName, "untitled.noise.json");
    Add();
    files->Run(FileCommand::Save);
    EXPECT_EQ(picker.Calls, 2);
    EXPECT_FALSE(files->IsChanged());

    picker.Answers.push_back(folder / "copy.json");
    files->Run(FileCommand::SaveAs);
    EXPECT_EQ(picker.LastFolder, folder);
    EXPECT_EQ(picker.LastName, "hills.noise.json");
    EXPECT_EQ(files->Name(), "copy");
    EXPECT_EQ(cc::ReadTextFile(path), cc::ReadTextFile(folder / "copy.json"));
}

TEST_F(FileCommandsTest, NothingReplacesUnsavedWorkWithoutAQuestion)
{
    const std::filesystem::path other = MakeFile("other.json", 3);

    for (const FileCommand command : { FileCommand::New, FileCommand::Open, FileCommand::Quit })
    {
        Add();
        const size_t before = Nodes();
        files->Run(command);
        ASSERT_NE(files->Asked(), nullptr);
        EXPECT_EQ(files->Asked()->Buttons.size(), 3u);
        // a second command does not change the question
        files->Run(FileCommand::New);
        files->Answer(k_Cancel);
        EXPECT_EQ(files->Asked(), nullptr);
        EXPECT_EQ(Nodes(), before);
        EXPECT_FALSE(files->MayQuit());
        EXPECT_TRUE(files->IsChanged());
    }

    EXPECT_EQ(picker.Calls, 0);
    // giving the work up, and then no file: the work is still there
    files->Run(FileCommand::Open);
    files->Answer(k_DoNotSave);
    EXPECT_EQ(picker.Calls, 1);
    EXPECT_EQ(Nodes(), 3u);
    EXPECT_TRUE(files->IsChanged());

    picker.Answers.push_back(other);
    files->Run(FileCommand::Open);
    files->Answer(k_DoNotSave);
    EXPECT_EQ(files->Name(), "other");
    EXPECT_FALSE(files->IsChanged());
    files->Run(FileCommand::New);
    EXPECT_EQ(files->Asked(), nullptr);
    EXPECT_EQ(Nodes(), 0u);
    files->Run(FileCommand::Quit);
    EXPECT_TRUE(files->MayQuit());
}

TEST_F(FileCommandsTest, TheCommandGoesOnAfterTheSave)
{
    Add();
    files->Run(FileCommand::Quit);
    // no name was chosen, so nothing was saved and the app stays
    files->Answer(k_Save);
    EXPECT_FALSE(files->MayQuit());
    EXPECT_TRUE(files->IsChanged());

    picker.Answers.push_back(folder / "no such folder" / "a.json");
    files->Run(FileCommand::Quit);
    files->Answer(k_Save);
    EXPECT_FALSE(files->MayQuit());
    ASSERT_NE(files->Asked(), nullptr);
    EXPECT_EQ(files->Asked()->Buttons.size(), 1u);
    files->Answer(0);

    picker.Answers.push_back(folder / "a.json");
    files->Run(FileCommand::Quit);
    files->Answer(k_Save);
    EXPECT_TRUE(files->MayQuit());
    EXPECT_TRUE(std::filesystem::exists(folder / "a.json"));
}

TEST_F(FileCommandsTest, AFileThatAnotherProgramChangedIsReplacedOnlyOnAnAnswer)
{
    const std::filesystem::path path = MakeFile("shared.json", 1);
    ASSERT_TRUE(files->OpenPath(path));
    MakeFile("shared.json", 5);
    const std::optional<std::string> theirs = cc::ReadTextFile(path);
    Add();
    files->Run(FileCommand::Quit);
    files->Answer(k_Save);
    ASSERT_NE(files->Asked(), nullptr);
    files->Answer(k_Cancel);
    EXPECT_EQ(cc::ReadTextFile(path), theirs);
    EXPECT_FALSE(files->MayQuit());

    // the first button saves under another name
    picker.Answers.push_back(folder / "mine.json");
    files->Run(FileCommand::Save);
    files->Answer(0);
    EXPECT_EQ(files->Name(), "mine");
    EXPECT_EQ(cc::ReadTextFile(path), theirs);

    ASSERT_TRUE(files->OpenPath(path));
    MakeFile("shared.json", 2);
    Add();
    files->Run(FileCommand::Save);
    files->Answer(1);
    EXPECT_FALSE(files->IsChanged());
    EXPECT_NE(cc::ReadTextFile(path), theirs);
}

TEST_F(FileCommandsTest, AFileWithProblemsOpensAsACopy)
{
    const std::filesystem::path path = MakeFile("future.json", 2);
    std::string text = cc::ReadTextFile(path).value();
    text.replace(text.find("doc.Number"), 10, "doc.Future");
    ASSERT_TRUE(cc::ReplaceTextFile(path, text));
    picker.Answers.push_back(path);
    files->Run(FileCommand::Open);
    ASSERT_NE(files->Asked(), nullptr);
    EXPECT_TRUE(files->Asked()->Lines.front().contains("doc.Future"));
    files->Answer(0);
    EXPECT_EQ(Nodes(), 1u);
    EXPECT_EQ(files->Name(), "Untitled");
    files->Run(FileCommand::Save);
    EXPECT_EQ(picker.Calls, 2);
    EXPECT_EQ(picker.LastFolder, folder);
    EXPECT_EQ(cc::ReadTextFile(path), text);

    // a file that does not open changes nothing
    ASSERT_TRUE(cc::ReplaceTextFile(path, "not a graph"));
    EXPECT_FALSE(files->OpenPath(path));
    EXPECT_NE(files->Asked(), nullptr);
    EXPECT_EQ(Nodes(), 1u);
}

TEST_F(FileCommandsTest, ADragIsFinishedBeforeTheSave)
{
    const graphdoc::NodeId node = document->AddNode("doc.Scale", {}).value();
    const dd::ui::EditProposal drag{ .TargetId = node.Value, .Path = "Factor", .Commit = dd::ui::CommitKind::Preview,
                                     .Value = int64_t{ 6 } };
    edits->Apply(std::span{ &drag, 1u }, true);
    ASSERT_TRUE(document->IsStepOpen());
    picker.Answers.push_back(folder / "drag.json");
    files->Run(FileCommand::Save);
    EXPECT_FALSE(document->IsStepOpen());
    EXPECT_FALSE(files->IsChanged());
    EXPECT_TRUE(cc::ReadTextFile(folder / "drag.json")->contains("\"Factor\": 6"));
}

TEST_F(FileCommandsTest, ACrashLosesNothingAndAGoodEndLeavesNothing)
{
    Add();
    files->Tick(0);
    EXPECT_EQ(RecoveryFiles(), 1u);
    files->Run(FileCommand::Quit);
    // a command that comes while the question is open must not take its answer
    files->Run(FileCommand::New);
    files->Answer(k_DoNotSave);
    EXPECT_TRUE(files->MayQuit());
    EXPECT_EQ(Nodes(), 1u);
    EXPECT_EQ(RecoveryFiles(), 0u);

    // the next run does not end well
    StartFiles();
    Add();
    Add();
    files->Tick(0);
    ASSERT_EQ(RecoveryFiles(), 1u);
    const std::filesystem::path left = std::filesystem::directory_iterator{ folder / "recovery" }->path();
    std::filesystem::rename(left, folder / "recovery" / "3999999996-77.recovery.json");
    const size_t before = Nodes();
    document.emplace(kinds, settings);
    edits.emplace(*document, nullptr);
    StartFiles();
    files->OfferLeftWork();
    ASSERT_NE(files->Asked(), nullptr);

    // later: it is offered again
    files->Answer(2);
    EXPECT_EQ(Nodes(), 0u);
    files->OfferLeftWork();
    files->Answer(0);
    EXPECT_EQ(Nodes(), before);
    EXPECT_TRUE(files->IsChanged());
    // its own copy, and not the old one
    EXPECT_EQ(RecoveryFiles(), 1u);
    files->OfferLeftWork();
    EXPECT_EQ(files->Asked(), nullptr);
}

TEST_F(FileCommandsTest, RecoveryBrokenClearsAfterSuccessfulRetry)
{
    Add();
    std::filesystem::remove_all(folder / "recovery");
    files->Tick(0);
    EXPECT_TRUE(files->IsKeepingBroken());

    std::filesystem::create_directories(folder / "recovery");
    files->Tick(graphdoc::k_RecoveryIntervalNanoseconds);
    EXPECT_FALSE(files->IsKeepingBroken());
    EXPECT_TRUE(files->IsChanged());
    EXPECT_EQ(RecoveryFiles(), 1u);
}

TEST_F(FileCommandsTest, PartialProblemRecoveryDeletesOldCrashFile)
{
    Add();
    Add();
    files->Tick(0);
    ASSERT_EQ(RecoveryFiles(), 1u);
    const std::filesystem::path left = std::filesystem::directory_iterator{ folder / "recovery" }->path();
    std::string text = cc::ReadTextFile(left).value();
    text.replace(text.find("doc.Number"), 10, "doc.Future");
    const std::filesystem::path deadFile = folder / "recovery" / "3999999996-88.recovery.json";
    ASSERT_TRUE(cc::ReplaceTextFile(deadFile, text));
    std::filesystem::remove(left);

    document.emplace(kinds, settings);
    edits.emplace(*document, nullptr);
    StartFiles();
    files->OfferLeftWork();
    ASSERT_NE(files->Asked(), nullptr);
    files->Answer(0);

    // Partial restore shows a problems notice and removes the old crash file so it does not re-prompt next launch.
    ASSERT_NE(files->Asked(), nullptr);
    files->Answer(0);
    EXPECT_EQ(Nodes(), 1u);
    EXPECT_FALSE(std::filesystem::exists(deadFile));
    EXPECT_EQ(RecoveryFiles(), 1u);
}
