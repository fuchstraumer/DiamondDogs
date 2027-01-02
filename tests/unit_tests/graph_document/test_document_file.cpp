#include "DocumentFile.hpp"
#include "GraphDocument.hpp"
#include "KindRegistry.hpp"
#include "RecoveryFolder.hpp"
#include "TextFile.hpp"
#include "process/ProcessIdentity.hpp"
#include "test_document_kinds.hpp"
#include <gtest/gtest.h>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace
{
    using graphdoc::DocumentFile;
    using graphdoc::EditResult;
    using graphdoc::GraphSettings;
    using graphdoc::NodeId;
    using graphdoc::Overwrite;
    using graphdoc::RecoveryFolder;
    using graphdoc::SaveResult;

    constexpr int64_t k_Second = 1'000'000'000;

    class DocumentFileTest : public ::testing::Test
    {
    protected:
        DocumentFileTest()
        {
            doctest::RegisterDocumentKinds(registry);
            document.emplace(registry);
            file.emplace(registry, GraphSettings{}, *document);
            // the shards of this program run at the same time, and the name has letters outside of ASCII
            folder = std::filesystem::temp_directory_path() /
                     std::filesystem::path{ u8"graph document \u00e4\u732b " +
                                            ToU8(std::to_string(foundation::process::CurrentProcess().Id)) };
            std::filesystem::remove_all(folder);
            std::filesystem::create_directories(folder);
            path = folder / "small.json";
        }

        ~DocumentFileTest() override
        {
            std::error_code ignored;
            std::filesystem::remove_all(folder, ignored);
        }

        static std::u8string ToU8(const std::string& text)
        {
            return std::u8string{ text.begin(), text.end() };
        }

        NodeId Add()
        {
            return document->AddNode("doc.Number", {}).value();
        }

        SaveResult Save(const std::filesystem::path& target, Overwrite overwrite)
        {
            return file->Save(*document, target, overwrite).Result;
        }

        int32_t FilesIn(const std::filesystem::path& where) const
        {
            return static_cast<int32_t>(std::distance(std::filesystem::directory_iterator{ where }, {}));
        }

        // As if another run of the program had written the file of this one and then ended.
        void LeaveBehind(std::string_view owner)
        {
            for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ folder })
            {
                if (entry.path().filename().u8string().ends_with(u8".recovery.json"))
                {
                    std::filesystem::rename(entry.path(), folder / std::format("{}.recovery.json", owner));

                    return;
                }
            }

            ADD_FAILURE() << "no recovery file";
        }

        cc::KindRegistry registry;
        std::optional<graphdoc::GraphDocument> document;
        std::optional<DocumentFile> file;
        std::filesystem::path folder;
        std::filesystem::path path;
    };
}

TEST_F(DocumentFileTest, AnUndoToTheSavedTextIsUnchanged)
{
    EXPECT_FALSE(file->IsChanged(*document));
    const NodeId node = Add();
    EXPECT_TRUE(file->IsChanged(*document));
    ASSERT_EQ(Save(path, Overwrite::OnlyOwnText), SaveResult::Success);
    EXPECT_FALSE(file->IsChanged(*document));
    EXPECT_EQ(file->Path(), path);

    ASSERT_EQ(document->MoveNode(node, { 5.0f, 5.0f }), EditResult::Success);
    EXPECT_TRUE(file->IsChanged(*document));
    EXPECT_TRUE(document->Undo());
    EXPECT_FALSE(file->IsChanged(*document));
    EXPECT_TRUE(document->Redo());
    EXPECT_TRUE(file->IsChanged(*document));

    // a drag that comes back to its start
    EXPECT_TRUE(document->Undo());
    EXPECT_FALSE(file->IsChanged(*document));
    document->BeginStep();
    EXPECT_FALSE(file->IsChanged(*document));
    ASSERT_EQ(document->MoveNode(node, { 7.0f, 5.0f }), EditResult::Success);
    EXPECT_TRUE(file->IsChanged(*document));
    ASSERT_EQ(document->MoveNode(node, {}), EditResult::Success);
    document->EndStep();
    EXPECT_FALSE(file->IsChanged(*document));
}

TEST_F(DocumentFileTest, SaveThenOpenAndNew)
{
    Add();
    Add();
    ASSERT_EQ(Save(path, Overwrite::OnlyOwnText), SaveResult::Success);
    const std::string text = cc::ReadTextFile(path).value();
    file->New(*document);
    EXPECT_TRUE(document->Nodes().empty());
    EXPECT_TRUE(file->Path().empty());
    EXPECT_FALSE(file->IsChanged(*document));

    const graphdoc::OpenOutcome opened = file->Open(*document, path);
    EXPECT_TRUE(opened.IsOpen);
    EXPECT_TRUE(opened.Problems.empty());
    EXPECT_EQ(document->Nodes().size(), 2u);
    EXPECT_EQ(file->Path(), path);
    EXPECT_FALSE(file->IsChanged(*document));

    // an unchanged document is not written again
    std::filesystem::last_write_time(path, std::filesystem::file_time_type{ std::chrono::hours{ 1 } });
    const auto before = std::filesystem::last_write_time(path);
    ASSERT_EQ(Save(path, Overwrite::OnlyOwnText), SaveResult::Success);
    EXPECT_EQ(std::filesystem::last_write_time(path), before);
    // but a file that someone deleted is
    std::filesystem::remove(path);
    ASSERT_EQ(Save(path, Overwrite::OnlyOwnText), SaveResult::Success);
    EXPECT_EQ(cc::ReadTextFile(path), text);
    EXPECT_EQ(FilesIn(folder), 1);
}

TEST_F(DocumentFileTest, AFileThatCannotBeUsedLeavesTheDocumentAlone)
{
    const NodeId node = Add();
    ASSERT_EQ(Save(path, Overwrite::OnlyOwnText), SaveResult::Success);

    for (const std::filesystem::path& bad : { folder / "missing.json", folder })
    {
        const graphdoc::OpenOutcome opened = file->Open(*document, bad);
        EXPECT_FALSE(opened.IsOpen);
        ASSERT_EQ(opened.Problems.size(), 1u);
        EXPECT_EQ(opened.Problems.front().Kind, graphdoc::FileProblemKind::NotReadable);
    }

    ASSERT_TRUE(cc::ReplaceTextFile(folder / "other.json", "{}"));
    EXPECT_FALSE(file->Open(*document, folder / "other.json").IsOpen);
    EXPECT_NE(document->Find(node), nullptr);
    EXPECT_EQ(file->Path(), path);
    EXPECT_TRUE(document->CanUndo());

    const graphdoc::SaveOutcome failed = file->Save(*document, folder / "no folder" / "x.json", Overwrite::Always);
    EXPECT_EQ(failed.Result, SaveResult::Failed);
    EXPECT_FALSE(failed.Message.empty());
    EXPECT_EQ(file->Path(), path);
}

TEST_F(DocumentFileTest, AFileWithProblemsDoesNotGetReplaced)
{
    Add();
    ASSERT_EQ(Save(path, Overwrite::OnlyOwnText), SaveResult::Success);
    std::string text = cc::ReadTextFile(path).value();
    text.replace(text.find("doc.Number"), 10, "doc.Future");
    ASSERT_TRUE(cc::ReplaceTextFile(path, text));

    const graphdoc::OpenOutcome opened = file->Open(*document, path);
    EXPECT_TRUE(opened.IsOpen);
    EXPECT_EQ(opened.Problems.size(), 1u);
    EXPECT_TRUE(document->Nodes().empty());
    EXPECT_TRUE(file->Path().empty());
    EXPECT_EQ(Save(path, Overwrite::OnlyOwnText), SaveResult::ChangedOnDisk);
    EXPECT_EQ(cc::ReadTextFile(path), text);
}

TEST_F(DocumentFileTest, AChangeOfAnotherProgramIsNotOverwritten)
{
    Add();
    ASSERT_EQ(Save(path, Overwrite::OnlyOwnText), SaveResult::Success);
    ASSERT_TRUE(cc::ReplaceTextFile(path, "someone else"));
    EXPECT_EQ(Save(path, Overwrite::OnlyOwnText), SaveResult::ChangedOnDisk);
    Add();
    EXPECT_EQ(Save(path, Overwrite::OnlyOwnText), SaveResult::ChangedOnDisk);
    EXPECT_EQ(cc::ReadTextFile(path), "someone else");
    EXPECT_TRUE(file->IsChanged(*document));
    EXPECT_EQ(Save(path, Overwrite::Always), SaveResult::Success);
    EXPECT_NE(cc::ReadTextFile(path), "someone else");
    EXPECT_EQ(Save(path, Overwrite::OnlyOwnText), SaveResult::Success);
}

TEST_F(DocumentFileTest, OnlyChangedWorkIsKept)
{
    RecoveryFolder recovery{ folder };
    EXPECT_TRUE(recovery.Tick(*file, *document, 0));
    EXPECT_EQ(FilesIn(folder), 0);

    Add();
    EXPECT_TRUE(recovery.Tick(*file, *document, 0));
    EXPECT_EQ(FilesIn(folder), 1);
    // this run has not ended, so nobody offers its work
    EXPECT_FALSE(recovery.FindLeftWork().has_value());

    // no more than once in an interval, and not in the middle of a drag
    std::filesystem::remove(std::filesystem::directory_iterator{ folder }->path());
    const NodeId node = Add();
    EXPECT_TRUE(recovery.Tick(*file, *document, k_Second / 2));
    EXPECT_EQ(FilesIn(folder), 0);
    document->BeginStep();
    ASSERT_EQ(document->MoveNode(node, { 1.0f, 1.0f }), EditResult::Success);
    EXPECT_TRUE(recovery.Tick(*file, *document, 2 * k_Second));
    EXPECT_EQ(FilesIn(folder), 0);
    // but at once if memory is low
    EXPECT_TRUE(recovery.KeepNow(*file, *document));
    EXPECT_EQ(FilesIn(folder), 1);
    document->EndStep();

    ASSERT_EQ(Save(path, Overwrite::OnlyOwnText), SaveResult::Success);
    EXPECT_TRUE(recovery.Tick(*file, *document, 3 * k_Second));
    EXPECT_EQ(FilesIn(folder), 1);
    EXPECT_TRUE(std::filesystem::exists(path));
}

TEST_F(DocumentFileTest, WorkOfARunThatEndedComesBack)
{
    RecoveryFolder recovery{ folder };
    Add();
    ASSERT_EQ(Save(path, Overwrite::OnlyOwnText), SaveResult::Success);
    Add();
    const std::string text = graphdoc::WriteDocumentJson(*document).value();
    ASSERT_TRUE(recovery.Tick(*file, *document, 0));
    LeaveBehind("3999999996-77");

    // a new run of the program
    RecoveryFolder next{ folder };
    graphdoc::GraphDocument other{ registry };
    DocumentFile otherFile{ registry, GraphSettings{}, other };
    const std::optional<graphdoc::LeftWork> work = next.FindLeftWork();
    ASSERT_TRUE(work.has_value());
    EXPECT_EQ(work->DocumentPath, path);
    const graphdoc::OpenOutcome restored = otherFile.Restore(other, work->DocumentText, work->DocumentPath);
    EXPECT_TRUE(restored.IsOpen);
    EXPECT_TRUE(restored.Problems.empty());
    EXPECT_EQ(graphdoc::WriteDocumentJson(other).value(), text);
    EXPECT_EQ(otherFile.Path(), path);
    EXPECT_TRUE(otherFile.IsChanged(other));

    // the new run keeps the work itself before it deletes the old file
    EXPECT_TRUE(next.KeepNow(otherFile, other));
    next.Delete(*work);
    EXPECT_FALSE(next.FindLeftWork().has_value());
    EXPECT_EQ(FilesIn(folder), 2);
    EXPECT_EQ(otherFile.Save(other, path, Overwrite::OnlyOwnText).Result, SaveResult::Success);
    EXPECT_TRUE(next.Tick(otherFile, other, 0));
    EXPECT_EQ(FilesIn(folder), 1);
}

TEST_F(DocumentFileTest, TheNewestLeftWorkComesFirstAndOtherFilesAreIgnored)
{
    RecoveryFolder recovery{ folder };
    Add();
    ASSERT_TRUE(recovery.KeepNow(*file, *document));
    LeaveBehind("3999999996-77");
    std::filesystem::last_write_time(folder / "3999999996-77.recovery.json",
                                     std::filesystem::file_time_type::clock::now() - std::chrono::hours{ 1 });
    Add();
    ASSERT_TRUE(recovery.KeepNow(*file, *document));
    LeaveBehind("3999999992-78");
    ASSERT_TRUE(cc::ReplaceTextFile(folder / "3999999988-79.recovery.json", "torn"));
    ASSERT_TRUE(cc::ReplaceTextFile(folder / "notes.recovery.json", "{}"));

    const std::optional<graphdoc::LeftWork> work = recovery.FindLeftWork();
    ASSERT_TRUE(work.has_value());
    EXPECT_EQ(work->File.filename(), "3999999992-78.recovery.json");
    EXPECT_TRUE(work->DocumentPath.empty());
}

TEST_F(DocumentFileTest, WithoutAFolderNothingIsKept)
{
    RecoveryFolder recovery{ {} };
    Add();
    EXPECT_TRUE(recovery.Tick(*file, *document, 0));
    EXPECT_TRUE(recovery.KeepNow(*file, *document));
    EXPECT_FALSE(recovery.FindLeftWork().has_value());
    recovery.Forget();
}
