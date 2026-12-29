#include "FileBar.hpp"
#include "AskDialog.hpp"
#include "FileCommands.hpp"
#include "UiControls.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "containers/SmallVector.hpp"
#include <imgui.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

namespace noise_lab
{

namespace
{
    struct BarButton
    {
        FileCommand Command{ FileCommand::Invalid };
        const char* Id{ nullptr };
        std::string_view Label;
        std::string_view Tooltip;
    };

    constexpr std::array k_Buttons
    {
        BarButton{ FileCommand::New, "##new", "New", "Ctrl+N" },
        BarButton{ FileCommand::Open, "##open", "Open", "Ctrl+O" },
        BarButton{ FileCommand::Save, "##save", "Save", "Ctrl+S" },
        BarButton{ FileCommand::SaveAs, "##save_as", "Save as", "Ctrl+Shift+S" },
    };
}

std::optional<FileCommand> DrawFileBar(std::string_view name, bool is_changed)
{
    const dd::ui::UiTheme& theme = dd::ui::CurrentTheme();
    const float gap = dd::ui::Px(theme.Spacing.Space2);
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float middle = start.y + ImGui::GetContentRegionAvail().y * 0.5f;
    const float buttonHeight = dd::ui::Px(theme.Spacing.ControlHeight);
    ImGui::SetCursorScreenPos(ImVec2{ start.x, middle - buttonHeight * 0.5f });
    std::optional<FileCommand> pressed;

    for (const BarButton& button : k_Buttons)
    {
        const dd::ui::ButtonParams params
        {
            .Id = button.Id,
            .Label = button.Label,
            .Kind = dd::ui::ButtonKind::Ghost,
            .Tooltip = button.Tooltip,
        };

        if (dd::ui::DrawButton(params))
        {
            pressed = button.Command;
        }

        ImGui::SameLine(0.0f, dd::ui::Px(theme.Spacing.Space1));
    }

    const dd::ui::ResolvedFont font = dd::ui::ResolveFont(dd::ui::TextRole::Body);
    ImGui::PushFont(font.Font, font.Size);
    const ImVec2 size = ImGui::CalcTextSize(name.data(), name.data() + name.size());
    const float dividerX = ImGui::GetCursorScreenPos().x + dd::ui::Px(theme.Spacing.Space2);
    const float left = dividerX + dd::ui::Px(theme.Spacing.Space3);
    const ImVec2 windowPos = ImGui::GetWindowPos();
    const ImVec2 windowSize = ImGui::GetWindowSize();
    const float right = windowPos.x + windowSize.x - gap;
    ImDrawList* const list = ImGui::GetWindowDrawList();
    // Subtle vertical divider between file actions and document title.
    list->AddLine(ImVec2{ dividerX, middle - buttonHeight * 0.35f }, ImVec2{ dividerX, middle + buttonHeight * 0.35f },
                  theme.Colors.LineWeak, 1.0f);
    // Clip long document names cleanly at the right edge of the bar.
    list->PushClipRect(ImVec2{ left, start.y }, ImVec2{ right, start.y + windowSize.y }, true);
    list->AddText(ImVec2{ left, middle - size.y * 0.5f }, theme.Colors.TextValue, name.data(), name.data() + name.size());

    if (is_changed)
    {
        list->AddCircleFilled(ImVec2{ left + size.x + dd::ui::Px(9.0f), middle }, dd::ui::Px(3.0f), theme.Colors.Accent);
    }

    list->PopClipRect();
    // Bottom hairline separating the file bar from the canvas.
    list->AddLine(ImVec2{ windowPos.x, windowPos.y + windowSize.y - 1.0f },
                  ImVec2{ windowPos.x + windowSize.x, windowPos.y + windowSize.y - 1.0f }, theme.Colors.LineWeak, 1.0f);
    ImGui::PopFont();

    return pressed;
}

std::optional<FileCommand> PressedFileCommand()
{
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_S))
    {
        return FileCommand::SaveAs;
    }

    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S))
    {
        return FileCommand::Save;
    }

    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_O))
    {
        return FileCommand::Open;
    }

    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_N))
    {
        return FileCommand::New;
    }

    return std::nullopt;
}

std::optional<int32_t> DrawQuestion(const Question& question)
{
    foundation::SmallVector<std::string_view, 16> lines;
    lines.reserve(question.Lines.size());

    for (const std::string& line : question.Lines)
    {
        lines.push_back(line);
    }

    return dd::ui::DrawAskDialog(dd::ui::AskDialogParams
    {
        .Id = "##question",
        .Title = question.Title,
        .Lines = lines,
        .Buttons = question.Buttons,
        .CancelIndex = question.CancelIndex,
    });
}

}
