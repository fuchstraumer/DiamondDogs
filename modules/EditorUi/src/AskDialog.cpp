#include "AskDialog.hpp"
#include "UiControls.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include <algorithm>
#include <cassert>

namespace
{
    constexpr float k_DialogWidth = 420.0f;
    constexpr float k_MaxTextHeight = 260.0f;

    // In the current font.
    [[nodiscard]] float ParagraphsHeight(std::span<const std::string_view> lines, float width);
    void DrawParagraphs(std::span<const std::string_view> lines);
    // The buttons stand at the right end of their row.
    [[nodiscard]] std::optional<int32_t> DrawButtons(std::span<const std::string_view> buttons);
}

namespace dd::ui
{
    std::optional<int32_t> DrawAskDialog(const AskDialogParams& params)
    {
        assert(params.Id != nullptr && !params.Buttons.empty() && params.CancelIndex >= 0 &&
               params.CancelIndex < static_cast<int32_t>(params.Buttons.size()));

        const bool opensNow = !ImGui::IsPopupOpen(params.Id);

        if (opensNow)
        {
            ImGui::OpenPopup(params.Id);
        }

        const UiTheme& theme = CurrentTheme();
        const float margin = Px(theme.Spacing.PanelMargin);
        const ImGuiViewport& viewport = *ImGui::GetMainViewport();
        const float width = std::min(Px(k_DialogWidth), viewport.WorkSize.x);
        ImGui::SetNextWindowPos(viewport.GetWorkCenter(), ImGuiCond_Always, ImVec2{ 0.5f, 0.5f });
        ImGui::SetNextWindowSize(ImVec2{ width, 0.0f });
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{ margin, margin });
        ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, WithAlpha(theme.Colors.Chrome, 0.6f));
        const bool isOpen = ImGui::BeginPopupModal(params.Id, nullptr,
                                                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav);
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();

        if (!isOpen)
        {
            return std::nullopt;
        }

        DrawPanelTitle(params.Title);
        DrawParagraphs(params.Lines);
        ImGui::Dummy(ImVec2{ 0.0f, Px(theme.Spacing.Space3) });
        std::optional<int32_t> chosen = DrawButtons(params.Buttons);

        // the key that led to this question can still be down in its first frame
        if (!opensNow && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        {
            chosen = params.CancelIndex;
        }
        else if (!opensNow && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))
        {
            chosen = 0;
        }

        if (chosen.has_value())
        {
            ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();

        return chosen;
    }
}

namespace
{
    float ParagraphsHeight(std::span<const std::string_view> lines, float width)
    {
        const float gap = dd::ui::Px(dd::ui::CurrentTheme().Spacing.Space1);
        float height = 0.0f;

        for (const std::string_view line : lines)
        {
            height += ImGui::CalcTextSize(line.data(), line.data() + line.size(), false, width).y + gap;
        }

        return height;
    }

    void DrawParagraphs(std::span<const std::string_view> lines)
    {
        const dd::ui::UiTheme& theme = dd::ui::CurrentTheme();
        const dd::ui::ResolvedFont font = dd::ui::ResolveFont(dd::ui::TextRole::Row);
        const float maxHeight = dd::ui::Px(k_MaxTextHeight);
        ImGui::PushFont(font.Font, font.Size);
        const float height = ParagraphsHeight(lines, ImGui::GetContentRegionAvail().x);
        ImGui::PushStyleColor(ImGuiCol_Text, theme.Colors.TextLabel);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2{ 0.0f, dd::ui::Px(theme.Spacing.Space1) });
        // a child window with room to spare, so that only a long list gets a scroll bar
        ImGui::BeginChild("##text", ImVec2{ 0.0f, std::min(height + 2.0f, maxHeight) });
        ImGui::PushTextWrapPos(0.0f);

        for (const std::string_view line : lines)
        {
            ImGui::TextUnformatted(line.data(), line.data() + line.size());
        }

        ImGui::PopTextWrapPos();
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        ImGui::PopFont();
    }

    std::optional<int32_t> DrawButtons(std::span<const std::string_view> buttons)
    {
        const dd::ui::UiTheme& theme = dd::ui::CurrentTheme();
        const dd::ui::ResolvedFont font = dd::ui::ResolveFont(dd::ui::TextRole::Row);
        const float gap = dd::ui::Px(theme.Spacing.Space2);
        const float padding = dd::ui::Px(theme.Spacing.Space3) * 2.0f;
        float total = gap * static_cast<float>(buttons.size() - 1);
        ImGui::PushFont(font.Font, font.Size);

        for (const std::string_view label : buttons)
        {
            // the natural width of DrawButton
            const float width = ImGui::CalcTextSize(label.data(), label.data() + label.size()).x;
            total += std::max(width + padding, dd::ui::Px(theme.Spacing.ControlHeight));
        }

        ImGui::PopFont();
        const float room = ImGui::GetContentRegionAvail().x;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(room - total, 0.0f));
        std::optional<int32_t> chosen;

        for (int32_t index = 0; index < static_cast<int32_t>(buttons.size()); ++index)
        {
            ImGui::PushID(index);
            const dd::ui::ButtonParams button
            {
                .Id = "##button",
                .Label = buttons[static_cast<size_t>(index)],
                .Kind = index == 0 ? dd::ui::ButtonKind::Primary : dd::ui::ButtonKind::Secondary,
            };

            if (dd::ui::DrawButton(button))
            {
                chosen = index;
            }

            ImGui::PopID();
            ImGui::SameLine(0.0f, gap);
        }

        ImGui::NewLine();

        return chosen;
    }
}
