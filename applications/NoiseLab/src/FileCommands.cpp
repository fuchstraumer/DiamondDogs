#include "FileCommands.hpp"
#include "DocumentFile.hpp"
#include "GraphDocument.hpp"
#include "ParameterEdits.hpp"
#include "RecoveryFolder.hpp"
#include <algorithm>
#include <chrono>
#include <format>
#include <utility>

namespace noise_lab
{

namespace
{
    constexpr size_t k_MostProblemLines = 12;

    // The names of the buttons, in the order of Question::Buttons.
    constexpr int32_t k_First = 0;
    constexpr int32_t k_Second = 1;

    [[nodiscard]] std::string TextOf(const std::filesystem::path& path);
    // The file name without its extensions.
    [[nodiscard]] std::string ShortNameOf(const std::filesystem::path& path);
    [[nodiscard]] std::string AgeOf(std::filesystem::file_time_type time);
}

FileCommands::FileCommands(graphdoc::GraphDocument& _document, ParameterEdits& parameter_edits, FilePicker& _picker,
                           const graphdoc::GraphSettings& defaults, graphdoc::RecoveryFolder _recovery) :
    document{ &_document },
    parameterEdits{ &parameter_edits },
    picker{ &_picker },
    file{ _document.Kinds(), defaults, _document },
    recovery{ std::move(_recovery) }
{
}

void FileCommands::MarkUnchanged()
{
    file.MarkUnchanged(*document);
}

void FileCommands::OfferLeftWork()
{
    std::optional<graphdoc::LeftWork> work = recovery.FindLeftWork();

    if (!work.has_value() || Asked() != nullptr)
    {
        return;
    }

    const std::string name = work->DocumentPath.empty() ? "An unsaved graph" : TextOf(work->DocumentPath);
    const std::string age = AgeOf(work->KeptAt);
    ask(AskLeftWork{ .Work = std::move(*work) }, Question
    {
        .Title = "Restore unsaved work?",
        .Lines = { "NoiseLab closed before this graph was saved:", std::format("{}, modified {}", name, age) },
        .Buttons = { "Restore", "Delete", "Later" },
        .CancelIndex = 2,
    });
}

void FileCommands::Run(FileCommand command)
{
    if (Asked() != nullptr)
    {
        return;
    }

    parameterEdits->Finish();

    switch (command)
    {
    case FileCommand::Save:
        save(FileCommand::Invalid);
        break;
    case FileCommand::SaveAs:
        saveAs(FileCommand::Invalid);
        break;
    case FileCommand::New:
    case FileCommand::Open:
    case FileCommand::Quit:
        proceed(command);
        break;
    case FileCommand::Invalid:
        break;
    }
}

bool FileCommands::OpenPath(const std::filesystem::path& path)
{
    parameterEdits->Finish();
    const graphdoc::OpenOutcome opened = file.Open(*document, path);
    const std::string name = TextOf(path.filename());

    if (!opened.IsOpen)
    {
        notifyProblems(std::format("{} did not open", name), opened.Problems);

        return false;
    }

    if (path.has_parent_path())
    {
        lastFolder = path.parent_path();
    }

    if (!opened.Problems.empty())
    {
        notifyProblems(std::format("{} opened with problems", name), opened.Problems);
        question.Lines.push_back("The original file is unchanged. This graph opened as an unnamed copy; Save will prompt for a path.");
    }

    return true;
}

bool FileCommands::SaveTo(const std::filesystem::path& path)
{
    parameterEdits->Finish();
    const graphdoc::SaveOutcome saved = file.Save(*document, path, graphdoc::Overwrite::Always);

    return saved.Result == graphdoc::SaveResult::Success;
}

const Question* FileCommands::Asked() const noexcept
{
    return std::holds_alternative<NothingAsked>(state) ? nullptr : &question;
}

void FileCommands::Answer(int32_t button)
{
    // the answer can lead to the next question
    const State asked = std::exchange(state, NothingAsked{});

    if (const AskUnsaved* const unsaved = std::get_if<AskUnsaved>(&asked))
    {
        answer(*unsaved, button);
    }
    else if (const AskOverwrite* const overwrite = std::get_if<AskOverwrite>(&asked))
    {
        answer(*overwrite, button);
    }
    else if (const AskLeftWork* const left = std::get_if<AskLeftWork>(&asked))
    {
        answer(*left, button);
    }
}

void FileCommands::Tick(int64_t now_nanoseconds)
{
    [[maybe_unused]] const bool ok = recovery.Tick(file, *document, now_nanoseconds);
}

void FileCommands::KeepNow()
{
    [[maybe_unused]] const bool ok = recovery.KeepNow(file, *document);
}

bool FileCommands::MayQuit() const noexcept
{
    return mayQuit;
}

bool FileCommands::IsChanged()
{
    return file.IsChanged(*document);
}

std::string FileCommands::Name() const
{
    return file.Path().empty() ? "Untitled" : ShortNameOf(file.Path());
}

const std::filesystem::path& FileCommands::Path() const noexcept
{
    return file.Path();
}

bool FileCommands::IsKeepingBroken() const noexcept
{
    return recovery.IsBroken();
}

void FileCommands::ask(State next, Question text)
{
    state = std::move(next);
    question = std::move(text);
}

void FileCommands::notify(std::string title, std::vector<std::string> lines)
{
    ask(ShowNotice{}, Question
    {
        .Title = std::move(title),
        .Lines = std::move(lines),
        .Buttons = { "Close" },
        .CancelIndex = 0,
    });
}

void FileCommands::notifyProblems(std::string title, std::span<const graphdoc::FileProblem> problems)
{
    std::vector<std::string> lines;
    const size_t shown = std::min(problems.size(), k_MostProblemLines);

    for (const graphdoc::FileProblem& problem : problems.first(shown))
    {
        lines.push_back(problem.Message);
    }

    if (problems.size() > shown)
    {
        lines.push_back(std::format("And {} more.", problems.size() - shown));
    }

    notify(std::move(title), std::move(lines));
}

void FileCommands::proceed(FileCommand command)
{
    const bool replacesDocument =
        command == FileCommand::New || command == FileCommand::Open || command == FileCommand::Quit;

    if (replacesDocument && file.IsChanged(*document))
    {
        ask(AskUnsaved{ .Then = command }, Question
        {
            .Title = std::format("Save changes to {}?", Name()),
            .Lines = { "Without saving, the changes are lost." },
            .Buttons = { "Save", "Don't save", "Cancel" },
            .CancelIndex = 2,
        });

        return;
    }

    switch (command)
    {
    case FileCommand::New:
        file.New(*document);
        break;
    case FileCommand::Open:
        openWithPicker();
        break;
    case FileCommand::Quit:
        recovery.Forget();
        mayQuit = true;
        break;
    default:
        break;
    }
}

void FileCommands::openWithPicker()
{
    const std::expected<std::filesystem::path, PickResult> picked = picker->PickOpen(lastFolder);

    if (picked.has_value())
    {
        [[maybe_unused]] const bool isOpen = OpenPath(*picked);
    }
    else if (picked.error() == PickResult::Failed)
    {
        notify("The file dialog did not open", { "Start NoiseLab with --file=<path> to open a file." });
    }
}

void FileCommands::save(FileCommand then)
{
    if (file.Path().empty())
    {
        saveAs(then);
    }
    else
    {
        write(file.Path(), graphdoc::Overwrite::OnlyOwnText, then);
    }
}

void FileCommands::saveAs(FileCommand then)
{
    const std::filesystem::path name =
        file.Path().empty() ? std::filesystem::path{ std::format("untitled.{}", k_FileExtension) } : file.Path().filename();
    const std::expected<std::filesystem::path, PickResult> picked = picker->PickSave(lastFolder, name);

    if (picked.has_value())
    {
        // the dialog has asked already if the file exists
        write(*picked, graphdoc::Overwrite::Always, then);
    }
    else if (picked.error() == PickResult::Failed)
    {
        notify("The file dialog did not open", { "The graph was not saved." });
    }
}

void FileCommands::write(const std::filesystem::path& path, graphdoc::Overwrite overwrite, FileCommand then)
{
    graphdoc::SaveOutcome saved = file.Save(*document, path, overwrite);

    switch (saved.Result)
    {
    case graphdoc::SaveResult::Success:
        if (path.has_parent_path())
        {
            lastFolder = path.parent_path();
        }

        proceed(then);
        break;
    case graphdoc::SaveResult::ChangedOnDisk:
        ask(AskOverwrite{ .Then = then }, Question
        {
            .Title = std::format("Replace {}?", Name()),
            .Lines = { "Another program modified this file after it was opened. Replacing it will discard those changes." },
            .Buttons = { "Save as...", "Replace", "Cancel" },
            .CancelIndex = 2,
        });
        break;
    default:
        notify(std::format("{} was not saved", TextOf(path.filename())), { std::move(saved.Message) });
        break;
    }
}

void FileCommands::answer(const AskUnsaved& asked, int32_t button)
{
    if (button == k_First)
    {
        save(asked.Then);
    }
    else if (button == k_Second)
    {
        // the author gave the changes up, so they must not come back at the next start
        recovery.Forget();

        switch (asked.Then)
        {
        case FileCommand::New:
            file.New(*document);
            break;
        case FileCommand::Open:
            openWithPicker();
            break;
        case FileCommand::Quit:
            mayQuit = true;
            break;
        default:
            break;
        }
    }
}

void FileCommands::answer(const AskOverwrite& asked, int32_t button)
{
    if (button == k_First)
    {
        saveAs(asked.Then);
    }
    else if (button == k_Second)
    {
        write(file.Path(), graphdoc::Overwrite::Always, asked.Then);
    }
}

void FileCommands::answer(const AskLeftWork& asked, int32_t button)
{
    if (button == k_First)
    {
        parameterEdits->Finish();
        const graphdoc::OpenOutcome restored = file.Restore(*document, asked.Work.DocumentText, asked.Work.DocumentPath);

        if (restored.IsOpen && asked.Work.DocumentPath.has_parent_path())
        {
            lastFolder = asked.Work.DocumentPath.parent_path();
        }

        // Write this session's recovery copy before deleting the previous crash file, including partial restores
        // so the old crash file does not re-prompt on every subsequent launch.
        if (restored.IsOpen && recovery.KeepNow(file, *document))
        {
            recovery.Delete(asked.Work);
        }

        if (!restored.Problems.empty())
        {
            notifyProblems(restored.IsOpen ? "Graph restored with problems" : "Graph could not be restored",
                           restored.Problems);
        }
    }
    else if (button == k_Second)
    {
        recovery.Delete(asked.Work);
    }
}

namespace
{
    std::string TextOf(const std::filesystem::path& path)
    {
        // path::string() throws on some characters under Windows code pages
        const std::u8string text = path.u8string();

        return std::string{ text.begin(), text.end() };
    }

    std::string ShortNameOf(const std::filesystem::path& path)
    {
        const std::string name = TextOf(path.filename());
        const std::string longEnding = std::format(".{}", k_FileExtension);

        return name.size() > longEnding.size() && name.ends_with(longEnding)
                   ? name.substr(0, name.size() - longEnding.size())
                   : TextOf(path.stem());
    }

    std::string AgeOf(std::filesystem::file_time_type time)
    {
        const auto age = std::chrono::file_clock::now() - time;
        const int64_t minutes = std::chrono::duration_cast<std::chrono::minutes>(age).count();

        if (minutes < 1)
        {
            return "just now";
        }

        if (minutes < 120)
        {
            return minutes == 1 ? "1 minute ago" : std::format("{} minutes ago", minutes);
        }

        const int64_t hours = minutes / 60;

        return hours < 48 ? std::format("{} hours ago", hours) : std::format("{} days ago", hours / 24);
    }
}

}
