#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_FILE_COMMANDS_HPP
#define DIAMOND_DOGS_NOISE_LAB_FILE_COMMANDS_HPP
#include "DocumentFile.hpp"
#include "GraphDocumentTypes.hpp"
#include "RecoveryFolder.hpp"
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace graphdoc
{
    class GraphDocument;
}

namespace noise_lab
{

class ParameterEdits;

// "planet.noise.json"
inline constexpr std::string_view k_FileExtension{ "noise.json" };

enum class PickResult : uint8_t
{
    Invalid = 0,
    Cancelled,
    // The system could not ask.
    Failed,
};

/** Asks the author for a file. The app does it with the dialogs of the system, and a test with a list. */
class FilePicker
{
public:
    virtual ~FilePicker() = default;
    [[nodiscard]] virtual std::expected<std::filesystem::path, PickResult> PickOpen(const std::filesystem::path& folder) = 0;
    [[nodiscard]] virtual std::expected<std::filesystem::path, PickResult> PickSave(const std::filesystem::path& folder,
                                                                                    const std::filesystem::path& name) = 0;
};

enum class FileCommand : uint8_t
{
    Invalid = 0,
    New,
    Open,
    Save,
    SaveAs,
    Quit,
};

/** What the author must answer before anything else happens. The first button is the usual answer. */
struct Question
{
    std::string Title;
    std::vector<std::string> Lines;
    std::vector<std::string_view> Buttons;
    // The button that changes nothing.
    int32_t CancelIndex{ 0 };
};

/** New, open, save and quit, with the questions that keep the author from losing work. It knows no window and no ImGui:
 * the app shows Asked() and passes the answer back. */
class FileCommands
{
public:
    // All references must outlive this object.
    FileCommands(graphdoc::GraphDocument& _document, ParameterEdits& parameter_edits, FilePicker& _picker,
                 const graphdoc::GraphSettings& defaults, graphdoc::RecoveryFolder _recovery);

    /** Takes the document as it is now for the saved one, for a graph that the app itself made. */
    void MarkUnchanged();
    /** Asks about work of a run that did not end well. Call it once at the start. */
    void OfferLeftWork();
    /** Does the command, or asks first. Ignored while a question is open. Can block in a dialog of the system. */
    void Run(FileCommand command);
    /** Opens a file without a dialog, for a command line. Problems become a question. Returns false if nothing opened. */
    [[nodiscard]] bool OpenPath(const std::filesystem::path& path);
    /** Saves without a question, for a command line. */
    [[nodiscard]] bool SaveTo(const std::filesystem::path& path);

    // Null if there is no question.
    [[nodiscard]] const Question* Asked() const noexcept;
    void Answer(int32_t button);

    /** Keeps changed work for a crash. Call it once per frame. */
    void Tick(int64_t now_nanoseconds);
    /** Keeps changed work at once, when memory is low or the app must end. */
    void KeepNow();

    [[nodiscard]] bool MayQuit() const noexcept;
    [[nodiscard]] bool IsChanged();
    /** "planet", or "Untitled". */
    [[nodiscard]] std::string Name() const;
    // Empty if the document was never saved.
    [[nodiscard]] const std::filesystem::path& Path() const noexcept;
    /** True while changed work cannot be kept for a crash. */
    [[nodiscard]] bool IsKeepingBroken() const noexcept;

private:
    // Each state has only what its answer needs.
    struct NothingAsked
    {
    };

    struct AskUnsaved
    {
        FileCommand Then{ FileCommand::Invalid };
    };

    struct AskOverwrite
    {
        FileCommand Then{ FileCommand::Invalid };
    };

    struct AskLeftWork
    {
        graphdoc::LeftWork Work;
    };

    struct ShowNotice
    {
    };

    using State = std::variant<NothingAsked, AskUnsaved, AskOverwrite, AskLeftWork, ShowNotice>;

    void ask(State next, Question text);
    void notify(std::string title, std::vector<std::string> lines);
    void notifyProblems(std::string title, std::span<const graphdoc::FileProblem> problems);
    // The document can be replaced now.
    void proceed(FileCommand command);
    void openWithPicker();
    // Then goes on with the command that waited for the save.
    void save(FileCommand then);
    void saveAs(FileCommand then);
    void write(const std::filesystem::path& path, graphdoc::Overwrite overwrite, FileCommand then);
    void answer(const AskUnsaved& asked, int32_t button);
    void answer(const AskOverwrite& asked, int32_t button);
    void answer(const AskLeftWork& asked, int32_t button);

    graphdoc::GraphDocument* document{ nullptr };
    ParameterEdits* parameterEdits{ nullptr };
    FilePicker* picker{ nullptr };
    graphdoc::DocumentFile file;
    graphdoc::RecoveryFolder recovery;
    // Where the next dialog starts, also after a file that was opened as a copy.
    std::filesystem::path lastFolder;
    State state;
    Question question;
    bool mayQuit{ false };
    bool isKeepingBroken{ false };
};

}

#endif // !DIAMOND_DOGS_NOISE_LAB_FILE_COMMANDS_HPP
