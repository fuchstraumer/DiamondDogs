#include "UiControls.hpp"
#include "UiFrame.hpp"
#include "ImGuiModule.hpp"
#include "containers/SmallVector.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <format>
#include <string>

namespace
{
    [[nodiscard]] bool HasActiveImGuiWindow() noexcept;
    [[nodiscard]] float TextWidth(dd::ui::TextRole role,
                                  std::string_view text);
    [[nodiscard]] float LineHeight(dd::ui::TextRole role);
    void PutText(ImDrawList* draw_list,
                 dd::ui::TextRole role,
                 const ImVec2& position,
                 uint32_t color,
                 std::string_view text);
    void PutTextRight(ImDrawList* draw_list,
                      dd::ui::TextRole role,
                      const ImVec2& right_position,
                      uint32_t color,
                      std::string_view text);
    void TextItem(dd::ui::TextRole role,
                  uint32_t color,
                  std::string_view text);
    void DrawSliderTooltip(std::string_view label,
                           std::string_view hint);
    [[nodiscard]] int32_t DrawOptionRow(const char* id,
                                        std::string_view label,
                                        std::span<const std::string_view> options,
                                        std::span<const bool> on,
                                        int32_t columns,
                                        uint32_t selected_color);
    [[nodiscard]] bool DrawSliderRowImpl(const dd::ui::SliderParams& params,
                                         bool centered,
                                         float* value);
    void FormatValue(double value,
                     std::string_view format,
                     foundation::SmallVector<char, 64>& out);
}

namespace dd::ui
{
    void DrawSectionHeader(std::string_view label)
    {
        if (!HasActiveImGuiWindow())
        {
            return;
        }

        ImGui::Dummy(ImVec2{ 0.0f, dd::ui::Px(dd::ui::CurrentTheme().Spacing.Space2) });

        ImDrawList* drawList = ImGui::GetWindowDrawList();
        const ImVec2 position = ImGui::GetCursorScreenPos();
        const float availWidth = std::max(ImGui::GetContentRegionAvail().x, 0.0f);
        const float labelHeight = LineHeight(TextRole::Caption);

        PutText(drawList, TextRole::Caption, position, dd::ui::CurrentTheme().Colors.TextLabel, label);

        const float lineStart = position.x + TextWidth(TextRole::Caption, label) + dd::ui::Px(dd::ui::CurrentTheme().Spacing.Space2);
        const float lineY = position.y + 0.5f * labelHeight;
        const float lineEnd = position.x + availWidth;

        if (lineStart < lineEnd)
        {
            drawList->AddLineH(lineStart, lineEnd, lineY, dd::ui::CurrentTheme().Colors.LineWeak, 1.0f);
        }

        ImGui::Dummy(ImVec2{ availWidth, labelHeight + dd::ui::Px(dd::ui::CurrentTheme().Spacing.Space1) });
    }

    void DrawKeyValue(std::string_view label,
                      std::string_view value,
                      std::string_view unit)
    {
        if (!HasActiveImGuiWindow())
        {
            return;
        }

        ImDrawList* drawList = ImGui::GetWindowDrawList();
        const ImVec2 position = ImGui::GetCursorScreenPos();
        const float availWidth = std::max(ImGui::GetContentRegionAvail().x, 0.0f);
        const float rowHeight = dd::ui::Px(dd::ui::CurrentTheme().Spacing.KeyValueHeight);
        const float centerY = position.y + 0.5f * rowHeight;
        const float bodyHeight = LineHeight(TextRole::Row);

        PutText(drawList,
                TextRole::Row,
                ImVec2{ position.x, centerY - 0.5f * bodyHeight },
                dd::ui::CurrentTheme().Colors.TextLabel,
                label);

        float rightEdge = position.x + availWidth;

        if (!unit.empty())
        {
            const float smallHeight = LineHeight(TextRole::Unit);
            const ImVec2 unitPos{ rightEdge, centerY - 0.5f * smallHeight };
            PutTextRight(drawList, TextRole::Unit, unitPos, dd::ui::CurrentTheme().Colors.TextHint, unit);
            rightEdge -= TextWidth(TextRole::Unit, unit) + dd::ui::Px(dd::ui::CurrentTheme().Spacing.Space1);
        }

        PutTextRight(drawList,
                     TextRole::Row,
                     ImVec2{ rightEdge, centerY - 0.5f * bodyHeight },
                     dd::ui::CurrentTheme().Colors.TextValue,
                     value);

        const float dummyHeight = std::max(rowHeight - ImGui::GetStyle().ItemSpacing.y, 0.0f);
        ImGui::Dummy(ImVec2{ availWidth, dummyHeight });
    }

    bool DrawLitDrag(const LitDragParams& params,
                     double* value)
    {
        if (value == nullptr || params.Id == nullptr || !HasActiveImGuiWindow())
        {
            return false;
        }

        const UiTheme& theme = CurrentTheme();
        const ImGuiID id = ImGui::GetID(params.Id);
        const bool typing = ImGui::TempInputIsActive(id);
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        const ImVec2 fieldMin = ImGui::GetCursorScreenPos();
        const float width = std::max(ImGui::CalcItemWidth(), 1.0f);
        const ImVec2 fieldMax{ fieldMin.x + width, fieldMin.y + ImGui::GetFrameHeight() };
        const uint32_t tint = params.Tint != 0u ? params.Tint : IM_COL32(255, 255, 255, 255);
        const bool bounded = params.HasBounds && params.Max > params.Min;

        drawList->AddRectFilled(fieldMin, fieldMax, theme.Colors.FieldRest);

        if (!typing)
        {
            drawList->AddRectFilled(fieldMin, fieldMax, WithAlpha(tint, 0.05f));

            if (bounded)
            {
                double fraction = (*value - params.Min) / (params.Max - params.Min);

                if (params.Logarithmic && params.Min > 0.0 && *value > 0.0)
                {
                    fraction = std::log(*value / params.Min) / std::log(params.Max / params.Min);
                }

                fraction = std::clamp(fraction, 0.0, 1.0);
                const float thumbX = fieldMin.x + static_cast<float>(fraction) * width;
                const float halfThumb = Px(1.0f);
                drawList->AddRectFilled(fieldMin, ImVec2{ thumbX, fieldMax.y }, WithAlpha(tint, 0.14f));
                drawList->AddRectFilled(ImVec2{ std::max(thumbX - halfThumb, fieldMin.x), fieldMin.y },
                                        ImVec2{ std::min(thumbX + halfThumb, fieldMax.x), fieldMax.y },
                                        WithAlpha(tint, 0.85f));
            }
        }

        const bool fixedFormat = params.Format.size() == 4 && params.Format[0] == '%' && params.Format[3] == 'f';
        const std::string editFormat = fixedFormat ? std::string{ params.Format } : std::string{ "%.6g" };

        const double speed = params.Speed > 0.0 ? params.Speed
                                                : bounded ? (params.Max - params.Min) / std::max(2.0 * width, 1.0)
                                                          : 0.01;
        const double* minPointer = bounded ? &params.Min : nullptr;
        const double* maxPointer = bounded ? &params.Max : nullptr;
        ImGuiSliderFlags flags = ImGuiSliderFlags_NoRoundToFormat;

        if (bounded)
        {
            flags |= ImGuiSliderFlags_AlwaysClamp;
        }

        if (params.Logarithmic)
        {
            flags |= ImGuiSliderFlags_Logarithmic;
        }

        // the drag widget draws no frame and, except while typing, no text: the field above is its look
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text, typing ? theme.Colors.TextValue : IM_COL32(0, 0, 0, 0));
        const bool changed = ImGui::DragScalar(params.Id,
                                               ImGuiDataType_Double,
                                               value,
                                               static_cast<float>(speed),
                                               minPointer,
                                               maxPointer,
                                               editFormat.c_str(),
                                               flags);
        ImGui::PopStyleColor(5);

        const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();

        if (!typing)
        {
            foundation::SmallVector<char, 64> valueText;
            FormatValue(*value, params.Format, valueText);
            const std::string_view shown{ valueText.data() };
            const float padding = Px(theme.Spacing.Space2);
            const float valueY = 0.5f * (fieldMin.y + fieldMax.y) - 0.5f * LineHeight(TextRole::Row);
            PutText(drawList, TextRole::Row, ImVec2{ fieldMin.x + padding, valueY }, theme.Colors.TextValue, shown);

            if (!params.Unit.empty())
            {
                const float unitX = fieldMin.x + padding + TextWidth(TextRole::Row, shown) + Px(theme.Spacing.Space1);
                const float unitY = 0.5f * (fieldMin.y + fieldMax.y) - 0.5f * LineHeight(TextRole::Unit);
                PutText(drawList, TextRole::Unit, ImVec2{ unitX, unitY }, theme.Colors.TextHint, params.Unit);
            }

            if (!params.Secondary.empty())
            {
                const float secondaryY = 0.5f * (fieldMin.y + fieldMax.y) - 0.5f * LineHeight(TextRole::Unit);
                PutTextRight(drawList,
                             TextRole::Unit,
                             ImVec2{ fieldMax.x - padding, secondaryY },
                             theme.Colors.TextHint,
                             params.Secondary);
            }
        }

        if (hot)
        {
            drawList->AddRect(fieldMin, fieldMax, theme.Colors.Accent, 0.0f, Px(1.0f), 0);
        }

        return changed;
    }

    bool DrawSectionFold(std::string_view label,
                         bool default_open)
    {
        if (!HasActiveImGuiWindow())
        {
            return default_open;
        }

        const UiTheme& theme = CurrentTheme();
        ImGui::PushID(label.data(), label.data() + label.size());
        const ImGuiID stateId = ImGui::GetID("##fold_state");
        ImGuiStorage* storage = ImGui::GetStateStorage();
        bool open = storage->GetBool(stateId, default_open);

        ImGui::Dummy(ImVec2{ 0.0f, Px(theme.Spacing.Space2) });
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        const ImVec2 position = ImGui::GetCursorScreenPos();
        const float availWidth = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
        const float labelHeight = LineHeight(TextRole::Caption);

        if (ImGui::InvisibleButton("##fold", ImVec2{ availWidth, std::max(labelHeight, 1.0f) }))
        {
            open = !open;
            storage->SetBool(stateId, open);
        }

        const uint32_t color = ImGui::IsItemHovered() ? theme.Colors.TextValue : theme.Colors.TextLabel;
        const float arrowSize = Px(7.0f);
        const ImVec2 arrowCenter{ position.x + 0.5f * arrowSize, position.y + 0.5f * labelHeight };

        if (open)
        {
            drawList->AddTriangleFilled(ImVec2{ arrowCenter.x - 0.5f * arrowSize, arrowCenter.y - 0.25f * arrowSize },
                                        ImVec2{ arrowCenter.x + 0.5f * arrowSize, arrowCenter.y - 0.25f * arrowSize },
                                        ImVec2{ arrowCenter.x, arrowCenter.y + 0.35f * arrowSize },
                                        color);
        }
        else
        {
            drawList->AddTriangleFilled(ImVec2{ arrowCenter.x - 0.25f * arrowSize, arrowCenter.y - 0.5f * arrowSize },
                                        ImVec2{ arrowCenter.x + 0.35f * arrowSize, arrowCenter.y },
                                        ImVec2{ arrowCenter.x - 0.25f * arrowSize, arrowCenter.y + 0.5f * arrowSize },
                                        color);
        }

        const float textX = position.x + arrowSize + Px(theme.Spacing.Space1);
        PutText(drawList, TextRole::Caption, ImVec2{ textX, position.y }, color, label);

        const float lineStart = textX + TextWidth(TextRole::Caption, label) + Px(theme.Spacing.Space2);
        const float lineEnd = position.x + availWidth;

        if (lineStart < lineEnd)
        {
            drawList->AddLineH(lineStart, lineEnd, position.y + 0.5f * labelHeight, theme.Colors.LineWeak, 1.0f);
        }

        ImGui::Dummy(ImVec2{ availWidth, Px(theme.Spacing.Space1) });
        ImGui::PopID();
        return open;
    }

    void DrawWarning(std::string_view text)
    {
        if (!HasActiveImGuiWindow())
        {
            return;
        }

        ImGui::Dummy(ImVec2{ 0.0f, dd::ui::Px(dd::ui::CurrentTheme().Spacing.Space1) });
        TextItem(TextRole::Note, dd::ui::CurrentTheme().Colors.Warning, text);
    }

    void DrawNote(std::string_view text)
    {
        if (!HasActiveImGuiWindow())
        {
            return;
        }

        ImGui::Dummy(ImVec2{ 0.0f, dd::ui::Px(dd::ui::CurrentTheme().Spacing.Space1) });
        TextItem(TextRole::Note, dd::ui::CurrentTheme().Colors.TextHint, text);
    }

    bool DrawTelemetryToggle(const char* id,
                             std::string_view label,
                             std::string_view state_off,
                             std::string_view state_on,
                             bool* value)
    {
        if (value == nullptr || !HasActiveImGuiWindow())
        {
            return false;
        }

        foundation::SmallVector<std::string_view, 2> options;
        static_assert(decltype(options)::k_UseFixedInlineCopy);
        options.push_back(state_off);
        options.push_back(state_on);

        foundation::SmallVector<bool, 2> on;
        static_assert(decltype(on)::k_UseFixedInlineCopy);
        on.push_back(!(*value));
        on.push_back(*value);

        const uint32_t selectedColor = *value ? dd::ui::CurrentTheme().Colors.Accent : dd::ui::CurrentTheme().Colors.TextValue;
        const int32_t clicked = DrawOptionRow(id, label, options, on, 2, selectedColor);

        if (clicked < 0)
        {
            return false;
        }

        const bool newValue = clicked == 1;
        const bool changed = newValue != *value;
        *value = newValue;
        return changed;
    }

    bool DrawSegmentedSelector(const char* id,
                               std::span<const std::string_view> options,
                               int32_t& selected,
                               int32_t columns)
    {
        const int32_t count = static_cast<int32_t>(std::ssize(options));

        if (count <= 0 || !HasActiveImGuiWindow())
        {
            return false;
        }

        foundation::SmallVector<bool, 16> on;
        static_assert(decltype(on)::k_UseFixedInlineCopy);
        on.resize(static_cast<size_t>(count), false);

        if (selected >= 0 && selected < count)
        {
            on[static_cast<size_t>(selected)] = true;
        }

        const int32_t clicked = DrawOptionRow(id,
                                              std::string_view{},
                                              options,
                                              on,
                                              columns,
                                              dd::ui::CurrentTheme().Colors.Accent);

        if (clicked < 0)
        {
            return false;
        }

        selected = clicked;
        return true;
    }

    bool DrawArtistSlider(const SliderParams& params,
                          float* value)
    {
        return DrawSliderRowImpl(params, false, value);
    }

    bool DrawAngleSlider(const SliderParams& params,
                         float* degrees)
    {
        if (degrees == nullptr || !HasActiveImGuiWindow())
        {
            return false;
        }

        constexpr float k_AngleSnapDegrees = 1.5f;
        std::string formattedValue;
        SliderParams resolved = params;

        if (resolved.ValueText.empty())
        {
            formattedValue = std::format("{:+.0f}", *degrees);
            resolved.ValueText = formattedValue;
        }

        if (resolved.UnitText.empty())
        {
            resolved.UnitText = "deg";
        }

        const bool changed = DrawSliderRowImpl(resolved, true, degrees);

        if (changed && std::abs(*degrees) < k_AngleSnapDegrees && ImGui::IsItemActive())
        {
            *degrees = 0.0f;
        }

        return changed;
    }
}

namespace
{
    bool HasActiveImGuiWindow() noexcept
    {
        return ImGui::GetCurrentContext() != nullptr && ImGui::GetCurrentWindowRead() != nullptr;
    }

    float TextWidth(dd::ui::TextRole role,
                    std::string_view text)
    {
        const dd::ui::ResolvedFont resolved = dd::ui::ResolveFont(role);
        ImGui::PushFont(resolved.Font, resolved.Size);
        const ImVec2 size = ImGui::CalcTextSize(text.data(), text.data() + text.size());
        ImGui::PopFont();
        return size.x;
    }

    float LineHeight(dd::ui::TextRole role)
    {
        const dd::ui::ResolvedFont resolved = dd::ui::ResolveFont(role);
        ImGui::PushFont(resolved.Font, resolved.Size);
        const float height = ImGui::GetTextLineHeight();
        ImGui::PopFont();
        return height;
    }

    void PutText(ImDrawList* draw_list,
                 dd::ui::TextRole role,
                 const ImVec2& position,
                 uint32_t color,
                 std::string_view text)
    {
        const dd::ui::ResolvedFont resolved = dd::ui::ResolveFont(role);
        ImGui::PushFont(resolved.Font, resolved.Size);
        draw_list->AddText(ImGui::GetFont(),
                           ImGui::GetFontSize(),
                           position,
                           color,
                           text.data(),
                           text.data() + text.size());
        ImGui::PopFont();
    }

    void PutTextRight(ImDrawList* draw_list,
                      dd::ui::TextRole role,
                      const ImVec2& right_position,
                      uint32_t color,
                      std::string_view text)
    {
        const float width = TextWidth(role, text);
        PutText(draw_list,
                role,
                ImVec2{ right_position.x - width, right_position.y },
                color,
                text);
    }

    void TextItem(dd::ui::TextRole role,
                  uint32_t color,
                  std::string_view text)
    {
        const dd::ui::ResolvedFont resolved = dd::ui::ResolveFont(role);
        ImGui::PushFont(resolved.Font, resolved.Size);
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::TextUnformatted(text.data(), text.data() + text.size());
        ImGui::PopStyleColor();
        ImGui::PopFont();
    }

    void DrawSliderTooltip(std::string_view label,
                           std::string_view hint)
    {
        ImGui::BeginTooltip();
        TextItem(dd::ui::TextRole::Caption, dd::ui::CurrentTheme().Colors.TextValue, label);
        TextItem(dd::ui::TextRole::Row, dd::ui::CurrentTheme().Colors.TextLabel, hint);
        ImGui::EndTooltip();
    }

    int32_t DrawOptionRow(const char* id,
                          std::string_view label,
                          std::span<const std::string_view> options,
                          std::span<const bool> on,
                          int32_t columns,
                          uint32_t selected_color)
    {
        constexpr float k_OptionPadding = 20.0f;
        const int32_t count = static_cast<int32_t>(std::ssize(options));

        if (count <= 0)
        {
            return -1;
        }

        ImDrawList* drawList = ImGui::GetWindowDrawList();
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const float availWidth = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
        const int32_t clampedColumns = std::clamp(columns, 1, count);
        const int32_t rows = (count + clampedColumns - 1) / clampedColumns;
        const float cellHeight = dd::ui::Px(dd::ui::CurrentTheme().Spacing.OptionHeight);

        foundation::SmallVector<float, 16> textWidths;
        static_assert(decltype(textWidths)::k_UseFixedInlineCopy);
        textWidths.resize(static_cast<size_t>(count));
        float textTotal = 0.0f;

        for (int32_t index = 0; index < count; ++index)
        {
            const float width = TextWidth(dd::ui::TextRole::Caption, options[static_cast<size_t>(index)]);
            textWidths[static_cast<size_t>(index)] = width;
            textTotal += width;
        }

        float left = start.x;
        float width = availWidth;
        float cellsTop = start.y;

        if (!label.empty())
        {
            const float labelWidth = TextWidth(dd::ui::TextRole::Row, label);
            const float besideOffset =
                std::max(dd::ui::Px(dd::ui::CurrentTheme().Spacing.LabelColumnWidth), labelWidth + dd::ui::Px(dd::ui::CurrentTheme().Spacing.Space3));
            const float besideWidth = availWidth - besideOffset;
            const float neededWidth = textTotal + static_cast<float>(count) * dd::ui::Px(k_OptionPadding);
            const bool stacked = rows == 1 && neededWidth > besideWidth;
            const float bodyHeight = LineHeight(dd::ui::TextRole::Row);

            if (stacked)
            {
                PutText(drawList, dd::ui::TextRole::Row, start, dd::ui::CurrentTheme().Colors.TextLabel, label);
                cellsTop = start.y + bodyHeight + dd::ui::Px(dd::ui::CurrentTheme().Spacing.Space1);
            }
            else
            {
                const float labelY = start.y + 0.5f * (cellHeight - bodyHeight);
                PutText(drawList,
                        dd::ui::TextRole::Row,
                        ImVec2{ start.x, labelY },
                        dd::ui::CurrentTheme().Colors.TextLabel,
                        label);
                left = start.x + besideOffset;
                width = std::max(besideWidth, 1.0f);
            }
        }

        const float rowsBottom = cellsTop + static_cast<float>(rows) * cellHeight;
        const float captionHeight = LineHeight(dd::ui::TextRole::Caption);
        int32_t clicked = -1;
        const char* safeId = (id != nullptr && id[0] != '\0') ? id : "##option_row";

        ImGui::PushID(safeId);

        for (int32_t row = 0; row < rows; ++row)
        {
            const int32_t first = row * clampedColumns;
            const int32_t last = std::min(first + clampedColumns, count);
            const int32_t cellCount = last - first;
            float rowTextTotal = 0.0f;

            for (int32_t index = first; index < last; ++index)
            {
                rowTextTotal += textWidths[static_cast<size_t>(index)];
            }

            const float extraPerCell = std::max((width - rowTextTotal) / static_cast<float>(cellCount), 0.0f);
            const float equalWidth = width / static_cast<float>(clampedColumns);
            float cellLeft = left;

            for (int32_t index = first; index < last; ++index)
            {
                const float textWidth = textWidths[static_cast<size_t>(index)];
                const float cellWidth = std::max(rows == 1 ? textWidth + extraPerCell : equalWidth, 1.0f);
                const float cellTop = cellsTop + static_cast<float>(row) * cellHeight;

                ImGui::SetCursorScreenPos(ImVec2{ cellLeft, cellTop });
                ImGui::PushID(index);

                if (ImGui::InvisibleButton("##option", ImVec2{ cellWidth, cellHeight }))
                {
                    clicked = index;
                }

                ImGui::PopID();

                const bool hovered = ImGui::IsItemHovered();
                const bool selected = index < static_cast<int32_t>(std::ssize(on)) && on[static_cast<size_t>(index)];
                uint32_t textColor = hovered ? dd::ui::CurrentTheme().Colors.TextValue : dd::ui::CurrentTheme().Colors.TextLabel;

                if (selected)
                {
                    textColor = selected_color;
                }

                const float textX = cellLeft + 0.5f * (cellWidth - textWidth);
                const float textY = cellTop + 0.5f * (cellHeight - captionHeight);
                PutText(drawList,
                        dd::ui::TextRole::Caption,
                        ImVec2{ textX, textY },
                        textColor,
                        options[static_cast<size_t>(index)]);

                if (selected)
                {
                    const float underlineY = cellTop + cellHeight - dd::ui::Px(1.0f);
                    drawList->AddLineH(textX, textX + textWidth, underlineY, selected_color, 1.0f);
                }

                cellLeft += cellWidth;
            }
        }

        ImGui::PopID();

        const float trailingGap = label.empty() ? dd::ui::Px(dd::ui::CurrentTheme().Spacing.Space2) : 0.0f;
        ImGui::SetCursorScreenPos(ImVec2{ start.x, rowsBottom });
        ImGui::Dummy(ImVec2{ 1.0f, trailingGap });
        return clicked;
    }

    bool DrawSliderRowImpl(const dd::ui::SliderParams& params,
                           bool centered,
                           float* value)
    {
        if (value == nullptr || !HasActiveImGuiWindow())
        {
            return false;
        }

        ImGuiWindow* window = ImGui::GetCurrentWindow();

        if (window->SkipItems)
        {
            return false;
        }

        constexpr float k_SliderTrackOffset = 26.0f;
        constexpr float k_HandleRadius = 4.5f;
        constexpr float k_HandleRadiusHot = 6.0f;
        constexpr float k_EntryWidth = 110.0f;
        constexpr float k_EntryHeight = 24.0f;
        constexpr float k_EntryOffsetY = 2.0f;
        constexpr float k_ZeroTickHalfHeight = 4.0f;
        constexpr int32_t k_HandleSegments = 20;

        ImGuiContext& context = *GImGui;
        const char* safeId = (params.Id != nullptr && params.Id[0] != '\0') ? params.Id : "##slider";
        const ImGuiID id = window->GetID(safeId);
        const ImVec2 origin = window->DC.CursorPos;
        const float width = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
        const float rowHeight = dd::ui::Px(dd::ui::CurrentTheme().Spacing.SliderRowHeight);
        const ImRect rowBounds{ origin, ImVec2{ origin.x + width, origin.y + rowHeight } };

        ImGui::ItemSize(rowBounds);

        if (!ImGui::ItemAdd(rowBounds, id, &rowBounds, ImGuiItemFlags_Inputable))
        {
            return false;
        }

        const bool hovered = ImGui::ItemHoverable(rowBounds, id, context.LastItemData.ItemFlags);
        bool typing = ImGui::TempInputIsActive(id);

        if (!typing)
        {
            const bool clicked = hovered && ImGui::IsMouseClicked(0, ImGuiInputFlags_None, id);
            const bool navActivated = context.NavActivateId == id;
            const bool makeActive = clicked || navActivated;

            if (makeActive && clicked)
            {
                ImGui::SetKeyOwner(ImGuiKey_MouseLeft, id);
            }

            const bool navWantsInput = navActivated && (context.NavActivateFlags & ImGuiActivateFlags_PreferInput) != 0;

            if (makeActive && ((clicked && context.IO.KeyCtrl) || navWantsInput))
            {
                typing = true;
            }

            if (makeActive && !typing)
            {
                ImGui::SetActiveID(id, window);
                ImGui::SetFocusID(id, window);
                ImGui::FocusWindow(window);
                context.ActiveIdUsingNavDirMask |= (1 << ImGuiDir_Left) | (1 << ImGuiDir_Right);
            }
        }

        const bool active = context.ActiveId == id;
        ImDrawList* drawList = window->DrawList;
        const uint32_t labelColor = (hovered || active || typing) ? dd::ui::CurrentTheme().Colors.TextValue : dd::ui::CurrentTheme().Colors.TextLabel;
        PutText(drawList, dd::ui::TextRole::Row, origin, labelColor, params.Label);

        float minValue = params.Min;
        float maxValue = params.Max;

        if (typing)
        {
            const float entryWidth = dd::ui::Px(k_EntryWidth);
            const ImVec2 entryMax{ origin.x + width, origin.y + dd::ui::Px(k_EntryHeight) };
            const ImRect entryBounds{ ImVec2{ entryMax.x - entryWidth, origin.y - dd::ui::Px(k_EntryOffsetY) }, entryMax };
            return ImGui::TempInputScalar(entryBounds,
                                          id,
                                          safeId,
                                          ImGuiDataType_Float,
                                          value,
                                          "%.4g",
                                          &minValue,
                                          &maxValue);
        }

        constexpr ImGuiSliderFlags k_BaseFlags = ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoRoundToFormat;
        const ImGuiSliderFlags flags = k_BaseFlags | (params.Logarithmic ? ImGuiSliderFlags_Logarithmic : 0);

        ImRect grabBounds{ rowBounds.Min, rowBounds.Min };
        const bool changed = ImGui::SliderBehavior(rowBounds,
                                                   id,
                                                   ImGuiDataType_Float,
                                                   value,
                                                   &minValue,
                                                   &maxValue,
                                                   "%.4g",
                                                   flags,
                                                   &grabBounds);

        if (changed)
        {
            ImGui::MarkItemEdited(id);
        }

        float valueRight = origin.x + width;

        if (!params.UnitText.empty())
        {
            const float unitWidth = TextWidth(dd::ui::TextRole::Unit, params.UnitText);
            const float bodyHeight = LineHeight(dd::ui::TextRole::Row);
            const float smallHeight = LineHeight(dd::ui::TextRole::Unit);
            const float unitY = origin.y + 0.5f * (bodyHeight - smallHeight);
            PutTextRight(drawList,
                         dd::ui::TextRole::Unit,
                         ImVec2{ valueRight, unitY },
                         dd::ui::CurrentTheme().Colors.TextHint,
                         params.UnitText);
            valueRight -= unitWidth + dd::ui::Px(dd::ui::CurrentTheme().Spacing.Space1);
        }

        PutTextRight(drawList,
                     dd::ui::TextRole::Row,
                     ImVec2{ valueRight, origin.y },
                     dd::ui::CurrentTheme().Colors.TextValue,
                     params.ValueText);

        const float trackY = origin.y + dd::ui::Px(k_SliderTrackOffset);
        const float handleX = 0.5f * (grabBounds.Min.x + grabBounds.Max.x);
        const float grabSize = ImGui::GetStyle().GrabMinSize;
        const float usableWidth = std::max(width - grabSize, 1.0f);
        const float rangeSpan = params.Max - params.Min;
        const float zeroFraction =
            rangeSpan > 0.0f ? std::clamp((0.0f - params.Min) / rangeSpan, 0.0f, 1.0f) : 0.0f;
        const float zeroX = origin.x + 0.5f * grabSize + zeroFraction * usableWidth;
        const float fillStartX = centered ? zeroX : origin.x;

        drawList->AddLineH(origin.x, origin.x + width, trackY, dd::ui::CurrentTheme().Colors.FieldEdge, 1.0f);
        // the 2 px fill keeps the pre-1.93 centred stroke; the look pass decides its new position
        drawList->AddLine(ImVec2{ fillStartX, trackY },
                          ImVec2{ handleX, trackY },
                          dd::ui::CurrentTheme().Colors.Accent,
                          2.0f,
                          ImDrawFlags_StrokeLegacy);

        if (centered)
        {
            drawList->AddLineV(zeroX,
                               trackY - dd::ui::Px(k_ZeroTickHalfHeight),
                               trackY + dd::ui::Px(k_ZeroTickHalfHeight),
                               dd::ui::CurrentTheme().Colors.LineStrong,
                               1.0f);
        }

        const bool hot = hovered || active;
        const float handleRadius = dd::ui::Px(hot ? k_HandleRadiusHot : k_HandleRadius);
        drawList->AddCircleFilled(ImVec2{ handleX, trackY },
                                  handleRadius,
                                  active ? dd::ui::CurrentTheme().Colors.Accent : dd::ui::CurrentTheme().Colors.TextValue,
                                  k_HandleSegments);

        if (hovered && !active && !params.Hint.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        {
            DrawSliderTooltip(params.Label, params.Hint);
        }

        return changed;
    }

    void FormatValue(double value,
                     std::string_view format,
                     foundation::SmallVector<char, 64>& out)
    {
        out.resize(64, '\0');

        // literal format strings only, so that -Wformat-security stays clean
        if (format.size() == 4 && format[0] == '%' && format[1] == '.' && format[2] >= '0' && format[2] <= '6'
            && format[3] == 'f')
        {
            const int precision = format[2] - '0';
            std::snprintf(out.data(), out.size(), "%.*f", precision, value);
            return;
        }

        std::snprintf(out.data(), out.size(), "%.4g", value);
    }
}
