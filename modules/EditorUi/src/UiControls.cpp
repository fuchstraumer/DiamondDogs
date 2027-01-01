#include "UiControls.hpp"
#include "UiFrame.hpp"
#include "UiLayout.hpp"
#include "ImGuiModule.hpp"
#include "containers/SmallVector.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <format>
#include <initializer_list>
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
    void DrawIcon(ImDrawList* draw_list,
                  dd::ui::IconKind icon,
                  const ImVec2& center,
                  float size,
                  uint32_t color);
    // the line icons of the editor's tools, shapes and assets. False for an icon that is not one of them
    [[nodiscard]] bool DrawToolIcon(ImDrawList* draw_list,
                                    dd::ui::IconKind icon,
                                    const ImVec2& center,
                                    float half,
                                    uint32_t color,
                                    float stroke);
    [[nodiscard]] std::string ToSentenceCase(std::string_view text);
    void DrawSectionTopDivider(ImGuiWindow* window,
                               ImDrawList* draw_list,
                               const dd::ui::UiTheme& theme);
    void DrawSliderTooltip(std::string_view label,
                           std::string_view hint);
    [[nodiscard]] bool DrawSliderRowImpl(const dd::ui::SliderParams& params,
                                         bool centered,
                                         float* value);
    void FormatValue(double value,
                     std::string_view format,
                     foundation::SmallVector<char, 64>& out);
    void DrawDelayedTooltip(std::string_view text);

    // what differs between a field of a double and one of a whole number
    struct LitNumber
    {
        ImGuiDataType Type{ ImGuiDataType_Double };
        void* Value{ nullptr };
        const void* Min{ nullptr };
        const void* Max{ nullptr };
        const char* EditFormat{ nullptr };
        double DefaultSpeed{ 0.0 };
    };

    [[nodiscard]] double ReadLitNumber(const LitNumber& number) noexcept;
    [[nodiscard]] bool DrawLitField(const dd::ui::LitDragParams& params, const LitNumber& number);
}

namespace dd::ui
{
    void DrawIconAt(IconKind icon, float center_x, float center_y, float size, uint32_t color)
    {
        if (HasActiveImGuiWindow())
        {
            DrawIcon(ImGui::GetWindowDrawList(), icon, ImVec2{ center_x, center_y }, Px(size), color);
        }
    }

    bool DrawTile(const TileParams& params)
    {
        if (!HasActiveImGuiWindow())
        {
            return false;
        }

        const UiTheme& theme = CurrentTheme();
        const ImVec2 size{ Px(params.Width), Px(params.Height) };
        const ImVec2 low = ImGui::GetCursorScreenPos();
        const ImVec2 high{ low.x + size.x, low.y + size.y };
        const bool pressed = ImGui::InvisibleButton(params.Id != nullptr ? params.Id : "##tile", size);
        const bool hovered = ImGui::IsItemHovered();

        ImDrawList* drawList = ImGui::GetWindowDrawList();
        const uint32_t fill = ImGui::IsItemActive() ? theme.Colors.FieldActive
                                                    : (hovered ? theme.Colors.FieldHover : theme.Colors.FieldRest);
        drawList->AddRectFilled(low, high, fill, Px(theme.Spacing.Radius));

        if (params.Selected)
        {
            drawList->AddRect(low, high, theme.Colors.Accent, Px(theme.Spacing.Radius), Px(1.0f), ImDrawFlags_None);
        }

        const bool hasLabel = !params.Label.empty();
        const float labelHeight = hasLabel ? LineHeight(TextRole::Unit) + Px(theme.Spacing.Space1) : 0.0f;
        const float centerX = 0.5f * (low.x + high.x);
        const uint32_t iconColor = hovered ? theme.Colors.Accent : theme.Colors.TextValue;
        DrawIcon(drawList, params.Icon, ImVec2{ centerX, low.y + (0.5f * (size.y - labelHeight)) }, Px(26.0f),
                 iconColor);

        if (hasLabel)
        {
            // a label that is wider than its tile starts at the left edge and is cut at the right one
            const float textX = std::max(low.x + Px(2.0f), centerX - (0.5f * TextWidth(TextRole::Unit, params.Label)));
            drawList->PushClipRect(low, high, true);
            PutText(drawList, TextRole::Unit, ImVec2{ textX, high.y - labelHeight - Px(2.0f) },
                    theme.Colors.TextLabel, params.Label);
            drawList->PopClipRect();
        }

        if (!params.Tooltip.empty())
        {
            DrawDelayedTooltip(params.Tooltip);
        }

        return pressed;
    }

    bool DrawButton(const ButtonParams& params)
    {
        if (!HasActiveImGuiWindow())
        {
            return false;
        }

        const UiTheme& theme = CurrentTheme();
        const bool hasIcon = (params.Icon != IconKind::Invalid && params.Icon != IconKind::None);
        const bool hasLabel = !params.Label.empty();
        const float height = (params.Height > 0.0f) ? Px(params.Height) : Px(theme.Spacing.ControlHeight);
        const float padX = Px(theme.Spacing.Space3);
        // the line drawings need more pixels than the solid marks
        const float iconSize = Px(params.Icon >= IconKind::Select ? 15.0f : 11.0f);
        const float iconGap = (hasIcon && hasLabel) ? Px(6.0f) : 0.0f;
        const float labelW = hasLabel ? TextWidth(TextRole::Row, params.Label) : 0.0f;
        const float contentW = (hasIcon ? iconSize : 0.0f) + iconGap + labelW;
        const float naturalW = std::max(contentW + (2.0f * (hasLabel ? padX : Px(6.0f))), height);

        float width = naturalW;

        if (params.Width < 0.0f)
        {
            width = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
        }
        else if (params.Width > 0.0f)
        {
            width = Px(params.Width);
        }

        ImGuiWindow* window = ImGui::GetCurrentWindow();

        if (window->SkipItems)
        {
            return false;
        }

        const char* safeId = (params.Id != nullptr && params.Id[0] != '\0') ? params.Id : "##btn";
        const ImGuiID id = window->GetID(safeId);
        const ImVec2 minPos = window->DC.CursorPos;
        const ImRect bounds{ minPos, ImVec2{ minPos.x + width, minPos.y + height } };

        ImGui::ItemSize(bounds);

        if (!ImGui::ItemAdd(bounds, id))
        {
            return false;
        }

        bool hovered = false;
        bool held = false;
        const bool pressed = ImGui::ButtonBehavior(bounds, id, &hovered, &held);

        uint32_t bgColor = 0u;
        uint32_t fgColor = theme.Colors.TextValue;

        switch (params.Kind)
        {
        case ButtonKind::Primary:
            bgColor = held ? WithAlpha(theme.Colors.Accent, 0.82f)
                           : (hovered ? theme.Colors.AccentHover : theme.Colors.Accent);
            fgColor = theme.Colors.OnAccent;
            break;
        case ButtonKind::Ghost:
            bgColor = held ? theme.Colors.FieldActive : (hovered ? theme.Colors.FieldHover : 0u);
            fgColor = (hovered || held) ? theme.Colors.TextValue : theme.Colors.TextLabel;
            break;
        case ButtonKind::Secondary:
        case ButtonKind::Invalid:
        default:
            bgColor = held ? theme.Colors.FieldActive
                           : (hovered ? theme.Colors.FieldHover : theme.Colors.FieldRest);
            fgColor = theme.Colors.TextValue;
            break;
        }

        ImDrawList* drawList = window->DrawList;

        if (bgColor != 0u)
        {
            drawList->AddRectFilled(bounds.Min, bounds.Max, bgColor, Px(theme.Spacing.Radius));
        }

        const float centerY = 0.5f * (bounds.Min.y + bounds.Max.y);
        float cursorX = bounds.Min.x + 0.5f * (width - contentW);

        if (hasIcon)
        {
            DrawIcon(drawList, params.Icon, ImVec2{ cursorX + 0.5f * iconSize, centerY }, iconSize, fgColor);
            cursorX += iconSize + iconGap;
        }

        if (hasLabel)
        {
            const float textY = centerY - 0.5f * LineHeight(TextRole::Row);
            PutText(drawList, TextRole::Row, ImVec2{ cursorX, textY }, fgColor, params.Label);
        }

        if (!params.Tooltip.empty())
        {
            DrawDelayedTooltip(params.Tooltip);
        }

        return pressed;
    }

    void DrawSectionHeader(std::string_view label)
    {
        if (!HasActiveImGuiWindow())
        {
            return;
        }

        const UiTheme& theme = CurrentTheme();
        ImGuiWindow* window = ImGui::GetCurrentWindow();
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        DrawSectionTopDivider(window, drawList, theme);

        const std::string heading = ToSentenceCase(label);
        const ImVec2 position = ImGui::GetCursorScreenPos();
        const float availWidth = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
        const float labelHeight = LineHeight(TextRole::Row);

        PutText(drawList, TextRole::Row, position, theme.Colors.TextLabel, heading);
        ImGui::Dummy(ImVec2{ availWidth, labelHeight + Px(theme.Spacing.Space1) });
    }

    void DrawKeyValue(std::string_view label,
                      std::string_view value,
                      std::string_view unit)
    {
        if (!HasActiveImGuiWindow())
        {
            return;
        }

        const UiTheme& theme = CurrentTheme();
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        const ImVec2 position = ImGui::GetCursorScreenPos();
        const float availWidth = std::max(ImGui::GetContentRegionAvail().x, 0.0f);
        const float rowHeight = Px(theme.Spacing.KeyValueHeight);
        const float centerY = position.y + 0.5f * rowHeight;
        const float bodyHeight = LineHeight(TextRole::Row);

        PutText(drawList,
                TextRole::Row,
                ImVec2{ position.x, centerY - 0.5f * bodyHeight },
                theme.Colors.TextLabel,
                label);

        float rightEdge = position.x + availWidth;

        if (!unit.empty())
        {
            const float smallHeight = LineHeight(TextRole::Unit);
            const ImVec2 unitPos{ rightEdge, centerY - 0.5f * smallHeight };
            PutTextRight(drawList, TextRole::Unit, unitPos, theme.Colors.TextHint, unit);
            rightEdge -= TextWidth(TextRole::Unit, unit) + Px(theme.Spacing.Space1);
        }

        PutTextRight(drawList,
                     TextRole::Row,
                     ImVec2{ rightEdge, centerY - 0.5f * bodyHeight },
                     theme.Colors.TextValue,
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

        const bool bounded = params.HasBounds && params.Max > params.Min;
        const bool clamped = (params.HasClamp && params.ClampMax > params.ClampMin) || bounded;
        const double clampMin = params.HasClamp ? params.ClampMin : params.Min;
        const double clampMax = params.HasClamp ? params.ClampMax : params.Max;
        const bool fixedFormat = params.Format.size() == 4 && params.Format[0] == '%' && params.Format[3] == 'f';
        foundation::SmallVector<char, 8> editFormat;

        if (fixedFormat)
        {
            for (const char letter : params.Format)
            {
                editFormat.push_back(letter);
            }

            editFormat.push_back('\0');
        }
        else
        {
            constexpr std::string_view k_DefaultFormat = "%.6g";

            for (const char letter : k_DefaultFormat)
            {
                editFormat.push_back(letter);
            }

            editFormat.push_back('\0');
        }

        return DrawLitField(params, LitNumber
        {
            .Type = ImGuiDataType_Double,
            .Value = value,
            .Min = clamped ? &clampMin : nullptr,
            .Max = clamped ? &clampMax : nullptr,
            .EditFormat = editFormat.data(),
            .DefaultSpeed = 0.01,
        });
    }

    bool DrawLitDragInt(const LitDragParams& params,
                        int64_t* value)
    {
        if (value == nullptr || params.Id == nullptr || !HasActiveImGuiWindow())
        {
            return false;
        }

        const bool bounded = params.HasBounds && params.Max > params.Min;
        const bool clamped = (params.HasClamp && params.ClampMax > params.ClampMin) || bounded;
        int64_t minimum = 0;
        int64_t maximum = 0;

        if (clamped)
        {
            const double rawMin = params.HasClamp ? params.ClampMin : params.Min;
            const double rawMax = params.HasClamp ? params.ClampMax : params.Max;
            minimum = static_cast<int64_t>(std::llround(rawMin));
            maximum = static_cast<int64_t>(std::llround(rawMax));
        }

        return DrawLitField(params, LitNumber
        {
            .Type = ImGuiDataType_S64,
            .Value = value,
            .Min = clamped ? &minimum : nullptr,
            .Max = clamped ? &maximum : nullptr,
            .EditFormat = "%lld",
            .DefaultSpeed = 0.2,
        });
    }

    void DrawPanelTitle(std::string_view text)
    {
        if (!HasActiveImGuiWindow())
        {
            return;
        }

        TextItem(TextRole::Title, CurrentTheme().Colors.TextValue, text);
        ImGui::Dummy(ImVec2{ 0.0f, Px(CurrentTheme().Spacing.Space1) });
    }

    bool DrawSectionFold(std::string_view label,
                         bool default_open)
    {
        if (!HasActiveImGuiWindow())
        {
            return default_open;
        }

        const UiTheme& theme = CurrentTheme();
        ImGuiWindow* window = ImGui::GetCurrentWindow();
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        DrawSectionTopDivider(window, drawList, theme);

        ImGui::PushID(label.data(), label.data() + label.size());
        const ImGuiID stateId = ImGui::GetID("##fold_state");
        ImGuiStorage* storage = ImGui::GetStateStorage();
        bool open = storage->GetBool(stateId, default_open);

        const ImVec2 position = ImGui::GetCursorScreenPos();
        const float availWidth = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
        const float labelHeight = LineHeight(TextRole::Row);
        const float hitHeight = std::max(labelHeight + Px(2.0f), Px(18.0f));

        if (ImGui::InvisibleButton("##fold", ImVec2{ availWidth, hitHeight }))
        {
            open = !open;
            storage->SetBool(stateId, open);
        }

        const uint32_t color = ImGui::IsItemHovered() ? theme.Colors.TextValue : theme.Colors.TextLabel;
        const float chevronSize = Px(7.0f);
        const float centerY = position.y + 0.5f * hitHeight;
        const ImVec2 chevronCenter{ position.x + 0.5f * chevronSize + Px(1.0f), centerY };
        DrawIcon(drawList,
                 open ? IconKind::ChevronDown : IconKind::ChevronRight,
                 chevronCenter,
                 chevronSize,
                 color);

        const std::string heading = ToSentenceCase(label);
        const float textX = position.x + chevronSize + Px(theme.Spacing.Space2);
        PutText(drawList, TextRole::Row, ImVec2{ textX, centerY - 0.5f * labelHeight }, color, heading);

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

        ImGui::Dummy(ImVec2{ 0.0f, Px(CurrentTheme().Spacing.Space1) });
        ImGui::PushTextWrapPos(0.0f);
        TextItem(TextRole::Note, CurrentTheme().Colors.Warning, text);
        ImGui::PopTextWrapPos();
    }

    void DrawNote(std::string_view text)
    {
        if (!HasActiveImGuiWindow())
        {
            return;
        }

        ImGui::Dummy(ImVec2{ 0.0f, Px(CurrentTheme().Spacing.Space1) });
        ImGui::PushTextWrapPos(0.0f);
        TextItem(TextRole::Note, CurrentTheme().Colors.TextHint, text);
        ImGui::PopTextWrapPos();
    }

    bool DrawToggle(const char* id,
                    std::string_view label,
                    bool* value)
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

        const UiTheme& theme = CurrentTheme();
        const float boxSize = Px(14.0f);
        const float height = Px(theme.Spacing.ControlHeight);
        const float gap = label.empty() ? 0.0f : Px(6.0f);
        const float labelW = label.empty() ? 0.0f : TextWidth(TextRole::Row, label);
        const float totalW = boxSize + gap + labelW;
        const char* safeId = (id != nullptr && id[0] != '\0') ? id : "##toggle";
        const ImGuiID itemId = window->GetID(safeId);
        const ImVec2 pos = window->DC.CursorPos;
        const ImRect bounds{ pos, ImVec2{ pos.x + totalW, pos.y + height } };

        ImGui::ItemSize(bounds);

        if (!ImGui::ItemAdd(bounds, itemId))
        {
            return false;
        }

        bool hovered = false;
        bool held = false;
        const bool pressed = ImGui::ButtonBehavior(bounds, itemId, &hovered, &held);

        if (pressed)
        {
            *value = !(*value);
        }

        ImDrawList* drawList = window->DrawList;
        const float boxY = pos.y + 0.5f * (height - boxSize);
        const ImVec2 boxMin{ pos.x, boxY };
        const ImVec2 boxMax{ pos.x + boxSize, boxY + boxSize };
        const float boxRadius = Px(3.0f);

        if (*value)
        {
            const uint32_t fill = hovered ? theme.Colors.AccentHover : theme.Colors.Accent;
            drawList->AddRectFilled(boxMin, boxMax, fill, boxRadius);
            const std::array<ImVec2, 3> checkPts
            {
                ImVec2{ boxMin.x + boxSize * 0.24f, boxMin.y + boxSize * 0.54f },
                ImVec2{ boxMin.x + boxSize * 0.44f, boxMin.y + boxSize * 0.74f },
                ImVec2{ boxMin.x + boxSize * 0.78f, boxMin.y + boxSize * 0.28f },
            };
            drawList->AddPolyline(checkPts.data(), 3, theme.Colors.OnAccent, Px(1.6f), ImDrawFlags_None);
        }
        else
        {
            const uint32_t fill = hovered ? theme.Colors.FieldHover : theme.Colors.FieldRest;
            drawList->AddRectFilled(boxMin, boxMax, fill, boxRadius);
            drawList->AddRect(boxMin, boxMax, theme.Colors.FieldEdge, boxRadius, 1.0f, 0);
        }

        if (!label.empty())
        {
            const float textY = pos.y + 0.5f * (height - LineHeight(TextRole::Row));
            const uint32_t textColor = hovered ? theme.Colors.TextValue : theme.Colors.TextLabel;
            PutText(drawList, TextRole::Row, ImVec2{ boxMax.x + gap, textY }, textColor, label);
        }

        return pressed;
    }

    IntFieldResult DrawIntField(const IntFieldParams& params,
                                int32_t* value)
    {
        IntFieldResult result{};

        if (value == nullptr || params.Id == nullptr || !HasActiveImGuiWindow())
        {
            return result;
        }

        const UiTheme& theme = CurrentTheme();
        const bool hasAction = (params.ActionIcon != IconKind::Invalid && params.ActionIcon != IconKind::None);
        const float height = Px(theme.Spacing.ControlHeight);
        const float availW = std::max(ImGui::CalcItemWidth(), 1.0f);
        const float actionGap = hasAction ? Px(theme.Spacing.Space1) : 0.0f;
        const float actionW = hasAction ? height : 0.0f;
        const float fieldW = std::max(availW - actionW - actionGap, Px(40.0f));

        ImGui::PushItemWidth(fieldW);
        double asDouble = static_cast<double>(*value);
        const LitDragParams drag
        {
            .Id = params.Id,
            .Format = "%.0f",
            .Unit = {},
            .Secondary = {},
            .Tint = 0u,
            .Min = static_cast<double>(params.Min),
            .Max = static_cast<double>(params.Max),
            .HasBounds = params.HasBounds,
            .Logarithmic = false,
            .Speed = 1.0,
        };

        if (DrawLitDrag(drag, &asDouble))
        {
            const int32_t rounded = static_cast<int32_t>(std::llround(asDouble));
            *value = params.HasBounds ? std::clamp(rounded, params.Min, params.Max) : rounded;
            result.Changed = true;
        }

        ImGui::PopItemWidth();

        if (hasAction)
        {
            ImGui::SameLine(0.0f, actionGap);
            ImGui::PushID(params.Id);
            result.ActionClicked = DrawButton(ButtonParams
            {
                .Id = "##int_action",
                .Label = {},
                .Kind = ButtonKind::Secondary,
                .Icon = params.ActionIcon,
                .Width = theme.Spacing.ControlHeight,
                .Height = theme.Spacing.ControlHeight,
                .Tooltip = params.ActionTooltip,
            });

            ImGui::PopID();
        }

        return result;
    }

    int32_t ScrubberFrameFromX(float x,
                               float track_min_x,
                               float track_max_x,
                               int32_t frame_count) noexcept
    {
        if (frame_count <= 1)
        {
            return 0;
        }

        const float span = track_max_x - track_min_x;

        if (span <= 0.0f)
        {
            return 0;
        }

        const float frac = std::clamp((x - track_min_x) / span, 0.0f, 1.0f);
        const int32_t idx = static_cast<int32_t>(std::lround(frac * static_cast<float>(frame_count - 1)));
        return std::clamp(idx, 0, frame_count - 1);
    }

    bool DrawScrubber(const ScrubberParams& params,
                      int32_t* current_frame)
    {
        if (current_frame == nullptr || params.FrameCount <= 0 || !HasActiveImGuiWindow())
        {
            return false;
        }

        ImGuiWindow* window = ImGui::GetCurrentWindow();

        if (window->SkipItems)
        {
            return false;
        }

        const UiTheme& theme = CurrentTheme();
        const float height = Px(theme.Spacing.ControlHeight);
        const float totalW = (params.Width > 0.0f) ? Px(params.Width)
                                                   : std::max(ImGui::GetContentRegionAvail().x, Px(80.0f));
        const char* safeId = (params.Id != nullptr && params.Id[0] != '\0') ? params.Id : "##scrubber";
        const ImGuiID id = window->GetID(safeId);
        const ImVec2 pos = window->DC.CursorPos;
        const ImRect bounds{ pos, ImVec2{ pos.x + totalW, pos.y + height } };

        ImGui::ItemSize(bounds);

        if (!ImGui::ItemAdd(bounds, id))
        {
            return false;
        }

        const int32_t clampedFrame = std::clamp(*current_frame, 0, params.FrameCount - 1);
        const std::string counter = params.FrameLabel.empty()
            ? std::format("{}/{}", clampedFrame + 1, params.FrameCount)
            : std::format("{}  {}/{}", params.FrameLabel, clampedFrame + 1, params.FrameCount);
        const float counterW = TextWidth(TextRole::Unit, counter);
        const float gap = Px(theme.Spacing.Space2);
        const float padX = Px(4.0f);
        const float trackMinX = pos.x + padX;
        const float trackMaxX = std::max(pos.x + totalW - counterW - gap - padX, trackMinX + Px(24.0f));

        const ImRect trackHit{ ImVec2{ trackMinX - padX, pos.y }, ImVec2{ trackMaxX + padX, pos.y + height } };
        bool hovered = false;
        bool held = false;
        (void)ImGui::ButtonBehavior(trackHit, id, &hovered, &held, ImGuiButtonFlags_PressedOnClick);

        bool changed = false;

        if (held)
        {
            const int32_t nextFrame = ScrubberFrameFromX(ImGui::GetIO().MousePos.x,
                                                         trackMinX,
                                                         trackMaxX,
                                                         params.FrameCount);

            if (nextFrame != *current_frame)
            {
                *current_frame = nextFrame;
                changed = true;
            }
        }

        ImDrawList* drawList = window->DrawList;
        const float centerY = pos.y + 0.5f * height;
        drawList->AddLineH(trackMinX, trackMaxX, centerY, theme.Colors.FieldEdge, Px(2.0f));

        // Frame ticks along the track (cap density when frame count is large).
        const int32_t maxTicks = 40;
        const int32_t tickStep = std::max(1, (params.FrameCount + maxTicks - 1) / maxTicks);
        const float tickHalf = Px(3.0f);

        for (int32_t f = 0; f < params.FrameCount; f += tickStep)
        {
            const float t = (params.FrameCount > 1)
                ? static_cast<float>(f) / static_cast<float>(params.FrameCount - 1)
                : 0.0f;
            const float tx = trackMinX + t * (trackMaxX - trackMinX);
            drawList->AddLineV(tx, centerY - tickHalf, centerY + tickHalf, theme.Colors.LineWeak, 1.0f);
        }

        const float playFrac = (params.FrameCount > 1)
            ? static_cast<float>(std::clamp(*current_frame, 0, params.FrameCount - 1))
                / static_cast<float>(params.FrameCount - 1)
            : 0.0f;
        const float playX = trackMinX + playFrac * (trackMaxX - trackMinX);
        drawList->AddLineH(trackMinX, playX, centerY, theme.Colors.Accent, Px(2.0f));

        const float headHalfW = Px(1.0f);
        const float headHalfH = Px(7.0f);
        drawList->AddRectFilled(ImVec2{ playX - headHalfW, centerY - headHalfH },
                                ImVec2{ playX + headHalfW, centerY + headHalfH },
                                theme.Colors.Accent,
                                Px(1.0f));

        const float textY = centerY - 0.5f * LineHeight(TextRole::Unit);
        PutTextRight(drawList,
                     TextRole::Unit,
                     ImVec2{ bounds.Max.x, textY },
                     theme.Colors.TextLabel,
                     counter);
        return changed;
    }

    bool DrawChoiceRow(const ChoiceRowParams& params,
                       std::span<const std::string_view> options,
                       int32_t& selected)
    {
        if (!HasActiveImGuiWindow() || options.empty())
        {
            return false;
        }

        const PropertyRow row(RowSpec
        {
            .Label = params.Label,
            .Doc = params.Doc,
            .Badge = {},
            .Height = Px(CurrentTheme().Spacing.ControlHeight),
            .NonDefault = params.NonDefault,
        });

        return DrawChoice(params.Id, options, params.PreviewOverride, selected);
    }

    bool DrawChoice(const char* id_text,
                    std::span<const std::string_view> options,
                    std::string_view preview_text,
                    int32_t& selected)
    {
        if (!HasActiveImGuiWindow() || options.empty())
        {
            return false;
        }

        const UiTheme& theme = CurrentTheme();
        ImGuiWindow* window = ImGui::GetCurrentWindow();

        if (window->SkipItems)
        {
            return false;
        }

        const char* safeId = (id_text != nullptr && id_text[0] != '\0') ? id_text : "##choice";
        const ImGuiID id = window->GetID(safeId);
        const float width = std::max(ImGui::CalcItemWidth(), 1.0f);
        const float height = Px(theme.Spacing.ControlHeight);
        const ImVec2 minPos = window->DC.CursorPos;
        const ImRect bounds{ minPos, ImVec2{ minPos.x + width, minPos.y + height } };

        ImGui::ItemSize(bounds);

        if (!ImGui::ItemAdd(bounds, id))
        {
            return false;
        }

        bool hovered = false;
        bool held = false;
        const bool pressed = ImGui::ButtonBehavior(bounds, id, &hovered, &held);
        const ImGuiID popupId = window->GetID("##choice_popup");

        if (pressed)
        {
            ImGui::OpenPopupEx(popupId);
        }

        const bool popupOpen = ImGui::IsPopupOpen(popupId, ImGuiPopupFlags_None);
        const uint32_t bgColor = (held || popupOpen) ? theme.Colors.FieldActive
                                                     : (hovered ? theme.Colors.FieldHover : theme.Colors.FieldRest);
        const float radius = Px(theme.Spacing.Radius);
        ImDrawList* drawList = window->DrawList;
        drawList->AddRectFilled(bounds.Min, bounds.Max, bgColor, radius);

        const int32_t count = static_cast<int32_t>(std::ssize(options));
        const std::string_view preview = !preview_text.empty()
            ? preview_text
            : ((selected >= 0 && selected < count) ? options[static_cast<size_t>(selected)] : std::string_view{});
        const float padX = Px(theme.Spacing.Space2);
        const float centerY = 0.5f * (bounds.Min.y + bounds.Max.y);
        const float textY = centerY - 0.5f * LineHeight(TextRole::Row);
        PutText(drawList, TextRole::Row, ImVec2{ bounds.Min.x + padX, textY }, theme.Colors.TextValue, preview);

        const float chevronSize = Px(7.0f);
        DrawIcon(drawList,
                 IconKind::ChevronDown,
                 ImVec2{ bounds.Max.x - padX - 0.5f * chevronSize, centerY },
                 chevronSize,
                 theme.Colors.TextLabel);

        bool changed = false;

        if (popupOpen)
        {
            ImGui::SetNextWindowPos(ImVec2{ bounds.Min.x, bounds.Max.y + Px(2.0f) }, ImGuiCond_Always);
            ImGui::SetNextWindowSizeConstraints(ImVec2{ width, 0.0f }, ImVec2{ width, Px(280.0f) });

            if (ImGui::BeginPopupEx(popupId,
                                    ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar
                                        | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove))
            {
                const ResolvedFont resolved = ResolveFont(TextRole::Row);
                ImGui::PushFont(resolved.Font, resolved.Size);

                for (int32_t i = 0; i < count; ++i)
                {
                    const bool isSelected = (i == selected);
                    const std::string itemText{ options[static_cast<size_t>(i)] };

                    if (ImGui::Selectable(itemText.c_str(), isSelected))
                    {
                        selected = i;
                        changed = true;
                        ImGui::CloseCurrentPopup();
                    }
                }

                ImGui::PopFont();
                ImGui::EndPopup();
            }
        }

        return changed;
    }

    bool DrawViewTabs(const char* id,
                      std::span<const std::string_view> options,
                      int32_t& selected)
    {
        const int32_t count = static_cast<int32_t>(std::ssize(options));

        if (count <= 0 || !HasActiveImGuiWindow())
        {
            return false;
        }

        ImGuiWindow* window = ImGui::GetCurrentWindow();

        if (window->SkipItems)
        {
            return false;
        }

        const UiTheme& theme = CurrentTheme();
        const float height = Px(theme.Spacing.ControlHeight);
        const float cellPad = Px(10.0f);
        const float cellGap = Px(4.0f);

        foundation::SmallVector<float, 8> textWidths;
        textWidths.resize(static_cast<size_t>(count));
        float totalWidth = 0.0f;

        for (int32_t i = 0; i < count; ++i)
        {
            const float w = TextWidth(TextRole::Row, options[static_cast<size_t>(i)]);
            textWidths[static_cast<size_t>(i)] = w;
            totalWidth += w + (2.0f * cellPad);
        }

        totalWidth += static_cast<float>(std::max(count - 1, 0)) * cellGap;
        const ImVec2 start = window->DC.CursorPos;
        const ImRect bounds{ start, ImVec2{ start.x + totalWidth, start.y + height } };
        const char* safeId = (id != nullptr && id[0] != '\0') ? id : "##view_tabs";
        const ImGuiID groupId = window->GetID(safeId);

        ImGui::ItemSize(bounds);

        if (!ImGui::ItemAdd(bounds, groupId))
        {
            return false;
        }

        bool anyHovered = false;
        bool anyHeld = false;
        const bool pressed = ImGui::ButtonBehavior(bounds, groupId, &anyHovered, &anyHeld);
        const ImVec2 mousePos = ImGui::GetIO().MousePos;
        ImDrawList* drawList = window->DrawList;
        const float textHeight = LineHeight(TextRole::Row);
        const float textY = start.y + 0.5f * (height - textHeight);

        bool changed = false;
        float cursorX = start.x;

        for (int32_t i = 0; i < count; ++i)
        {
            const float textW = textWidths[static_cast<size_t>(i)];
            const float cellW = textW + (2.0f * cellPad);
            const ImRect cellRect{ ImVec2{ cursorX, start.y }, ImVec2{ cursorX + cellW, start.y + height } };
            const bool cellHovered = anyHovered && cellRect.Contains(mousePos);

            if (pressed && cellHovered)
            {
                selected = i;
                changed = true;
            }

            const bool isSelected = (i == selected);
            const uint32_t color = isSelected ? theme.Colors.TextValue
                                              : (cellHovered ? theme.Colors.TextValue : theme.Colors.TextLabel);
            PutText(drawList, TextRole::Row, ImVec2{ cursorX + cellPad, textY }, color, options[static_cast<size_t>(i)]);

            if (isSelected)
            {
                drawList->AddLineH(cursorX + cellPad * 0.5f,
                                   cursorX + cellW - cellPad * 0.5f,
                                   start.y + height - Px(1.0f),
                                   theme.Colors.Accent,
                                   Px(2.0f));
            }

            cursorX += cellW + cellGap;
        }

        return changed;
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

        const std::array<std::string_view, 2> options{ state_off, state_on };
        int32_t selected = *value ? 1 : 0;

        if (!label.empty())
        {
            const PropertyRow row(label, Px(CurrentTheme().Spacing.ControlHeight));

            if (DrawSegmentedSelector(id, options, selected, 2))
            {
                const bool next = (selected == 1);
                const bool changed = (next != *value);
                *value = next;
                return changed;
            }

            return false;
        }

        if (DrawSegmentedSelector(id, options, selected, 2))
        {
            const bool next = (selected == 1);
            const bool changed = (next != *value);
            *value = next;
            return changed;
        }

        return false;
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

        ImGuiWindow* window = ImGui::GetCurrentWindow();

        if (window->SkipItems)
        {
            return false;
        }

        const UiTheme& theme = CurrentTheme();
        const int32_t clampedColumns = std::clamp(columns, 1, count);
        const int32_t rows = (count + clampedColumns - 1) / clampedColumns;
        const float cellHeight = Px(theme.Spacing.ControlHeight);
        const float trackPad = Px(2.0f);
        const float cellPadX = Px(10.0f);

        foundation::SmallVector<float, 16> textWidths;
        textWidths.resize(static_cast<size_t>(count));
        float maxRowNatural = 0.0f;

        for (int32_t r = 0; r < rows; ++r)
        {
            const int32_t first = r * clampedColumns;
            const int32_t last = std::min(first + clampedColumns, count);
            float rowW = 0.0f;

            for (int32_t i = first; i < last; ++i)
            {
                const float w = TextWidth(TextRole::Row, options[static_cast<size_t>(i)]);
                textWidths[static_cast<size_t>(i)] = w;
                rowW += w + (2.0f * cellPadX);
            }

            maxRowNatural = std::max(maxRowNatural, rowW);
        }

        const float naturalWidth = maxRowNatural + (2.0f * trackPad);
        const float availWidth = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
        const bool hasNextWidth = (GImGui->NextItemData.HasFlags & ImGuiNextItemDataFlags_HasWidth) != 0;
        const float totalWidth = hasNextWidth
            ? std::max(ImGui::CalcItemWidth(), 1.0f)
            : std::min(naturalWidth, availWidth);
        const float totalHeight = static_cast<float>(rows) * cellHeight;

        const ImVec2 start = window->DC.CursorPos;
        const ImRect bounds{ start, ImVec2{ start.x + totalWidth, start.y + totalHeight } };
        const char* safeId = (id != nullptr && id[0] != '\0') ? id : "##segmented";
        const ImGuiID groupId = window->GetID(safeId);

        ImGui::ItemSize(bounds);

        if (!ImGui::ItemAdd(bounds, groupId))
        {
            return false;
        }

        bool anyHovered = false;
        bool anyHeld = false;
        const bool pressed = ImGui::ButtonBehavior(bounds, groupId, &anyHovered, &anyHeld);
        const ImVec2 mousePos = ImGui::GetIO().MousePos;

        ImDrawList* drawList = window->DrawList;
        const float radius = Px(theme.Spacing.Radius);
        const float innerRadius = Px(std::max(theme.Spacing.Radius - 1.5f, 1.0f));
        drawList->AddRectFilled(bounds.Min, bounds.Max, theme.Colors.FieldRest, radius);

        const float textHeight = LineHeight(TextRole::Row);
        const float innerWidth = std::max(totalWidth - (2.0f * trackPad), 1.0f);
        bool changed = false;

        for (int32_t r = 0; r < rows; ++r)
        {
            const int32_t first = r * clampedColumns;
            const int32_t last = std::min(first + clampedColumns, count);
            const int32_t cellCount = last - first;
            float rowTextSum = 0.0f;

            for (int32_t i = first; i < last; ++i)
            {
                rowTextSum += textWidths[static_cast<size_t>(i)];
            }

            const float extraPerCell = std::max((innerWidth - rowTextSum) / static_cast<float>(cellCount), 0.0f);
            const float equalWidth = innerWidth / static_cast<float>(clampedColumns);
            float cellLeft = start.x + trackPad;

            for (int32_t i = first; i < last; ++i)
            {
                const float textW = textWidths[static_cast<size_t>(i)];
                const float cellW = std::max(rows == 1 ? textW + extraPerCell : equalWidth, 1.0f);
                const float cellTop = start.y + static_cast<float>(r) * cellHeight;
                const ImRect cellRect{ ImVec2{ cellLeft, cellTop }, ImVec2{ cellLeft + cellW, cellTop + cellHeight } };
                const bool cellHovered = anyHovered && cellRect.Contains(mousePos);

                if (pressed && cellHovered)
                {
                    selected = i;
                    changed = true;
                }

                const bool isSelected = (i == selected);

                if (isSelected)
                {
                    drawList->AddRectFilled(ImVec2{ cellLeft, cellTop + trackPad },
                                            ImVec2{ cellLeft + cellW, cellTop + cellHeight - trackPad },
                                            theme.Colors.FieldActive,
                                            innerRadius);
                }
                else if (cellHovered)
                {
                    drawList->AddRectFilled(ImVec2{ cellLeft, cellTop + trackPad },
                                            ImVec2{ cellLeft + cellW, cellTop + cellHeight - trackPad },
                                            theme.Colors.FieldHover,
                                            innerRadius);
                }

                const uint32_t textColor = (isSelected || cellHovered)
                    ? theme.Colors.TextValue
                    : theme.Colors.TextLabel;
                const float textX = cellLeft + 0.5f * (cellW - textW);
                const float textY = cellTop + 0.5f * (cellHeight - textHeight);
                PutText(drawList, TextRole::Row, ImVec2{ textX, textY }, textColor, options[static_cast<size_t>(i)]);
                cellLeft += cellW;
            }
        }

        return changed;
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

    void DrawIcon(ImDrawList* draw_list,
                  dd::ui::IconKind icon,
                  const ImVec2& center,
                  float size,
                  uint32_t color)
    {
        const float half = 0.5f * size;
        const float stroke = dd::ui::Px(1.25f);

        switch (icon)
        {
        case dd::ui::IconKind::Play:
            draw_list->AddTriangleFilled(ImVec2{ center.x - half * 0.65f, center.y - half * 0.85f },
                                         ImVec2{ center.x + half * 0.85f, center.y },
                                         ImVec2{ center.x - half * 0.65f, center.y + half * 0.85f },
                                         color);
            break;
        case dd::ui::IconKind::Pause:
            draw_list->AddRectFilled(ImVec2{ center.x - half * 0.72f, center.y - half * 0.80f },
                                     ImVec2{ center.x - half * 0.18f, center.y + half * 0.80f },
                                     color,
                                     dd::ui::Px(1.0f));
            draw_list->AddRectFilled(ImVec2{ center.x + half * 0.18f, center.y - half * 0.80f },
                                     ImVec2{ center.x + half * 0.72f, center.y + half * 0.80f },
                                     color,
                                     dd::ui::Px(1.0f));
            break;
        case dd::ui::IconKind::Dice:
            draw_list->AddRect(ImVec2{ center.x - half * 0.90f, center.y - half * 0.90f },
                               ImVec2{ center.x + half * 0.90f, center.y + half * 0.90f },
                               color,
                               dd::ui::Px(2.0f),
                               stroke,
                               0);
            draw_list->AddCircleFilled(ImVec2{ center.x - half * 0.36f, center.y - half * 0.36f },
                                       dd::ui::Px(1.1f),
                                       color,
                                       8);
            draw_list->AddCircleFilled(center, dd::ui::Px(1.1f), color, 8);
            draw_list->AddCircleFilled(ImVec2{ center.x + half * 0.36f, center.y + half * 0.36f },
                                       dd::ui::Px(1.1f),
                                       color,
                                       8);
            break;
        case dd::ui::IconKind::Copy:
            draw_list->AddRect(ImVec2{ center.x - half * 0.85f, center.y - half * 0.35f },
                               ImVec2{ center.x + half * 0.35f, center.y + half * 0.85f },
                               color,
                               dd::ui::Px(1.5f),
                               stroke,
                               0);
            draw_list->AddRect(ImVec2{ center.x - half * 0.35f, center.y - half * 0.85f },
                               ImVec2{ center.x + half * 0.85f, center.y + half * 0.35f },
                               color,
                               dd::ui::Px(1.5f),
                               stroke,
                               0);
            break;
        case dd::ui::IconKind::ChevronDown:
        {
            const std::array<ImVec2, 3> pts
            {
                ImVec2{ center.x - half * 0.80f, center.y - half * 0.30f },
                ImVec2{ center.x, center.y + half * 0.45f },
                ImVec2{ center.x + half * 0.80f, center.y - half * 0.30f },
            };
            draw_list->AddPolyline(pts.data(), 3, color, stroke, ImDrawFlags_None);
            break;
        }
        case dd::ui::IconKind::ChevronRight:
        {
            const std::array<ImVec2, 3> pts
            {
                ImVec2{ center.x - half * 0.30f, center.y - half * 0.80f },
                ImVec2{ center.x + half * 0.45f, center.y },
                ImVec2{ center.x - half * 0.30f, center.y + half * 0.80f },
            };
            draw_list->AddPolyline(pts.data(), 3, color, stroke, ImDrawFlags_None);
            break;
        }
        case dd::ui::IconKind::Plus:
            draw_list->AddLineV(center.x, center.y - half * 0.80f, center.y + half * 0.80f, color, stroke);
            draw_list->AddLineH(center.x - half * 0.80f, center.x + half * 0.80f, center.y, color, stroke);
            break;
        case dd::ui::IconKind::Minus:
            draw_list->AddLineH(center.x - half * 0.80f, center.x + half * 0.80f, center.y, color, stroke);
            break;
        case dd::ui::IconKind::Select:
        case dd::ui::IconKind::Move:
        case dd::ui::IconKind::Rotate:
        case dd::ui::IconKind::Scale:
        case dd::ui::IconKind::Focus:
        case dd::ui::IconKind::Undo:
        case dd::ui::IconKind::Redo:
        case dd::ui::IconKind::Save:
        case dd::ui::IconKind::Box:
        case dd::ui::IconKind::Prism:
        case dd::ui::IconKind::Cylinder:
        case dd::ui::IconKind::Sphere:
        case dd::ui::IconKind::Level:
        case dd::ui::IconKind::Frame:
        case dd::ui::IconKind::Folder:
            (void)DrawToolIcon(draw_list, icon, center, half, color, stroke);
            break;
        case dd::ui::IconKind::None:
        case dd::ui::IconKind::Invalid:
            break;
        }
    }

    bool DrawToolIcon(ImDrawList* draw_list,
                      dd::ui::IconKind icon,
                      const ImVec2& center,
                      float half,
                      uint32_t color,
                      float stroke)
    {
        // points are in units of half the icon's size, x right and y down
        const auto at = [&center, half](float x, float y)
        {
            return ImVec2{ center.x + (x * half), center.y + (y * half) };
        };
        const auto line = [&](float ax, float ay, float bx, float by)
        {
            draw_list->AddLine(at(ax, ay), at(bx, by), color, stroke);
        };
        const auto loop = [&](std::initializer_list<ImVec2> points, ImDrawFlags flags)
        {
            for (const ImVec2& point : points)
            {
                draw_list->PathLineTo(at(point.x, point.y));
            }

            draw_list->PathStroke(color, stroke, flags);
        };
        // most of a circle with an arrow head at its end; direction is 1 clockwise, -1 counterclockwise
        const auto turn = [&](float from, float to, float direction)
        {
            draw_list->PathArcTo(center, half * 0.72f, from, to, 20);
            draw_list->PathStroke(color, stroke, ImDrawFlags_None);
            const ImVec2 tip{ std::cos(direction > 0.0f ? to : from) * 0.72f,
                              std::sin(direction > 0.0f ? to : from) * 0.72f };
            const float angle = std::atan2(tip.y, tip.x) + (direction * 1.5708f);

            for (const float spread : { 2.45f, -2.45f })
            {
                line(tip.x, tip.y, tip.x + (0.42f * std::cos(angle + spread)),
                     tip.y + (0.42f * std::sin(angle + spread)));
            }
        };

        switch (icon)
        {
        case dd::ui::IconKind::Select:
            loop({ { -0.55f, -0.85f }, { 0.65f, 0.15f }, { 0.05f, 0.25f }, { 0.40f, 0.80f }, { 0.10f, 0.95f },
                   { -0.22f, 0.38f }, { -0.55f, 0.70f } }, ImDrawFlags_Closed);
            break;
        case dd::ui::IconKind::Move:
            line(-0.9f, 0.0f, 0.9f, 0.0f);
            line(0.0f, -0.9f, 0.0f, 0.9f);
            loop({ { -0.25f, -0.65f }, { 0.0f, -0.9f }, { 0.25f, -0.65f } }, ImDrawFlags_None);
            loop({ { -0.25f, 0.65f }, { 0.0f, 0.9f }, { 0.25f, 0.65f } }, ImDrawFlags_None);
            loop({ { -0.65f, -0.25f }, { -0.9f, 0.0f }, { -0.65f, 0.25f } }, ImDrawFlags_None);
            loop({ { 0.65f, -0.25f }, { 0.9f, 0.0f }, { 0.65f, 0.25f } }, ImDrawFlags_None);
            break;
        case dd::ui::IconKind::Rotate:
            turn(-0.9f, 4.2f, 1.0f);
            break;
        case dd::ui::IconKind::Undo:
            turn(3.5f, 7.0f, -1.0f);
            break;
        case dd::ui::IconKind::Redo:
            turn(2.4f, 5.9f, 1.0f);
            break;
        case dd::ui::IconKind::Scale:
            loop({ { -0.85f, 0.15f }, { -0.15f, 0.15f }, { -0.15f, 0.85f }, { -0.85f, 0.85f } }, ImDrawFlags_Closed);
            line(-0.15f, 0.15f, 0.8f, -0.8f);
            loop({ { 0.25f, -0.8f }, { 0.8f, -0.8f }, { 0.8f, -0.25f } }, ImDrawFlags_None);
            break;
        case dd::ui::IconKind::Focus:
            loop({ { -0.85f, -0.4f }, { -0.85f, -0.85f }, { -0.4f, -0.85f } }, ImDrawFlags_None);
            loop({ { 0.4f, -0.85f }, { 0.85f, -0.85f }, { 0.85f, -0.4f } }, ImDrawFlags_None);
            loop({ { 0.85f, 0.4f }, { 0.85f, 0.85f }, { 0.4f, 0.85f } }, ImDrawFlags_None);
            loop({ { -0.4f, 0.85f }, { -0.85f, 0.85f }, { -0.85f, 0.4f } }, ImDrawFlags_None);
            draw_list->AddCircleFilled(center, half * 0.2f, color, 12);
            break;
        case dd::ui::IconKind::Save:
            loop({ { -0.8f, -0.8f }, { 0.5f, -0.8f }, { 0.8f, -0.5f }, { 0.8f, 0.8f }, { -0.8f, 0.8f } },
                 ImDrawFlags_Closed);
            loop({ { -0.4f, -0.8f }, { -0.4f, -0.3f }, { 0.35f, -0.3f }, { 0.35f, -0.8f } }, ImDrawFlags_None);
            loop({ { -0.45f, 0.8f }, { -0.45f, 0.2f }, { 0.45f, 0.2f }, { 0.45f, 0.8f } }, ImDrawFlags_None);
            break;
        case dd::ui::IconKind::Box:
            loop({ { 0.0f, -0.9f }, { 0.8f, -0.45f }, { 0.8f, 0.45f }, { 0.0f, 0.9f }, { -0.8f, 0.45f },
                   { -0.8f, -0.45f } }, ImDrawFlags_Closed);
            loop({ { -0.8f, -0.45f }, { 0.0f, 0.0f }, { 0.8f, -0.45f } }, ImDrawFlags_None);
            line(0.0f, 0.0f, 0.0f, 0.9f);
            break;
        case dd::ui::IconKind::Prism:
            loop({ { -0.3f, -0.85f }, { -0.85f, 0.55f }, { 0.15f, 0.85f } }, ImDrawFlags_Closed);
            loop({ { -0.3f, -0.85f }, { 0.4f, -0.75f }, { 0.85f, 0.5f }, { 0.15f, 0.85f } }, ImDrawFlags_None);
            break;
        case dd::ui::IconKind::Cylinder:
            draw_list->AddEllipse(at(0.0f, -0.55f), ImVec2{ half * 0.65f, half * 0.28f }, color, 0.0f, 24, stroke);
            draw_list->PathEllipticalArcTo(at(0.0f, 0.55f), ImVec2{ half * 0.65f, half * 0.28f }, 0.0f, 0.0f,
                                           3.14159f, 16);
            draw_list->PathStroke(color, stroke, ImDrawFlags_None);
            line(-0.65f, -0.55f, -0.65f, 0.55f);
            line(0.65f, -0.55f, 0.65f, 0.55f);
            break;
        case dd::ui::IconKind::Sphere:
            draw_list->AddCircle(center, half * 0.85f, color, 28, stroke);
            draw_list->AddEllipse(center, ImVec2{ half * 0.85f, half * 0.32f }, color, 0.0f, 28, stroke);
            break;
        case dd::ui::IconKind::Level:
            loop({ { -0.85f, -0.6f }, { -0.3f, -0.85f }, { 0.3f, -0.6f }, { 0.85f, -0.85f }, { 0.85f, 0.6f },
                   { 0.3f, 0.85f }, { -0.3f, 0.6f }, { -0.85f, 0.85f } }, ImDrawFlags_Closed);
            line(-0.3f, -0.85f, -0.3f, 0.6f);
            line(0.3f, -0.6f, 0.3f, 0.85f);
            break;
        case dd::ui::IconKind::Frame:
            loop({ { -0.8f, -0.8f }, { 0.8f, -0.8f }, { 0.8f, 0.8f }, { -0.8f, 0.8f } }, ImDrawFlags_Closed);
            line(-0.8f, 0.0f, 0.8f, 0.0f);
            line(0.0f, -0.8f, 0.0f, 0.8f);
            break;
        case dd::ui::IconKind::Folder:
            loop({ { -0.85f, -0.6f }, { -0.25f, -0.6f }, { 0.0f, -0.35f }, { 0.85f, -0.35f }, { 0.85f, 0.65f },
                   { -0.85f, 0.65f } }, ImDrawFlags_Closed);
            break;
        default:
            return false;
        }

        return true;
    }

    std::string ToSentenceCase(std::string_view text)
    {
        std::string result;
        result.reserve(text.size());
        bool seenFirstAlpha = false;

        for (const char ch : text)
        {
            const unsigned char uch = static_cast<unsigned char>(ch);

            if (std::isalpha(uch) != 0)
            {
                if (!seenFirstAlpha)
                {
                    result.push_back(static_cast<char>(std::toupper(uch)));
                    seenFirstAlpha = true;
                }
                else
                {
                    result.push_back(static_cast<char>(std::tolower(uch)));
                }
            }
            else
            {
                result.push_back(ch);
            }
        }

        return result;
    }

    void DrawSectionTopDivider(ImGuiWindow* window,
                               ImDrawList* draw_list,
                               const dd::ui::UiTheme& theme)
    {
        if (window->DC.CursorPos.y <= window->DC.CursorStartPos.y + dd::ui::Px(4.0f))
        {
            return;
        }

        ImGui::Dummy(ImVec2{ 0.0f, dd::ui::Px(theme.Spacing.SectionGap) });
        const float y = ImGui::GetCursorScreenPos().y;
        draw_list->AddLineH(window->Pos.x, window->Pos.x + window->Size.x, y, theme.Colors.LineWeak, 1.0f);
        ImGui::Dummy(ImVec2{ 0.0f, dd::ui::Px(theme.Spacing.Space2) });
    }

    void DrawSliderTooltip(std::string_view label,
                           std::string_view hint)
    {
        ImGui::BeginTooltip();
        TextItem(dd::ui::TextRole::Caption, dd::ui::CurrentTheme().Colors.TextValue, label);
        TextItem(dd::ui::TextRole::Row, dd::ui::CurrentTheme().Colors.TextLabel, hint);
        ImGui::EndTooltip();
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

    void DrawDelayedTooltip(std::string_view text)
    {
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        {
            ImGui::BeginTooltip();
            TextItem(dd::ui::TextRole::Note, dd::ui::CurrentTheme().Colors.TextLabel, text);
            ImGui::EndTooltip();
        }
    }

    double ReadLitNumber(const LitNumber& number) noexcept
    {
        return number.Type == ImGuiDataType_S64 ? static_cast<double>(*static_cast<const int64_t*>(number.Value))
                                                : *static_cast<const double*>(number.Value);
    }

    bool DrawLitField(const dd::ui::LitDragParams& params, const LitNumber& number)
    {
        using namespace dd::ui;

        const UiTheme& theme = CurrentTheme();
        const ImGuiID id = ImGui::GetID(params.Id);
        const bool typing = ImGui::TempInputIsActive(id);
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        const ImVec2 fieldMin = ImGui::GetCursorScreenPos();
        const float width = std::max(ImGui::CalcItemWidth(), 1.0f);
        const float height = std::max(ImGui::GetFrameHeight(), Px(theme.Spacing.ControlHeight));
        const ImVec2 fieldMax{ fieldMin.x + width, fieldMin.y + height };
        const float radius = Px(theme.Spacing.Radius);
        const uint32_t tint = params.Tint != 0u ? params.Tint : theme.Colors.Accent;
        const bool bounded = params.HasBounds && params.Max > params.Min;

        const double speed = params.Speed > 0.0 ? params.Speed
                                                : bounded ? (params.Max - params.Min) / std::max(2.0 * width, 1.0)
                                                          : number.DefaultSpeed;
        const bool clamped = number.Min != nullptr && number.Max != nullptr;
        ImGuiSliderFlags flags = ImGuiSliderFlags_NoRoundToFormat;

        if (clamped)
        {
            flags |= ImGuiSliderFlags_AlwaysClamp;
        }

        if (params.Logarithmic && clamped)
        {
            flags |= ImGuiSliderFlags_Logarithmic;
        }

        // Reserve a channel split so the background draws behind typing text when active.
        drawList->ChannelsSplit(2);
        drawList->ChannelsSetCurrent(1);

        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text, typing ? theme.Colors.TextValue : IM_COL32(0, 0, 0, 0));
        const bool changed = ImGui::DragScalar(params.Id,
                                               number.Type,
                                               number.Value,
                                               static_cast<float>(speed),
                                               number.Min,
                                               number.Max,
                                               number.EditFormat,
                                               flags);
        ImGui::PopStyleColor(5);

        const double shownValue = ReadLitNumber(number);
        const bool hovered = ImGui::IsItemHovered();
        const bool active = ImGui::IsItemActive();

        drawList->ChannelsSetCurrent(0);
        const uint32_t bgFill = (hovered && !active && !typing) ? theme.Colors.FieldHover : theme.Colors.FieldRest;
        drawList->AddRectFilled(fieldMin, fieldMax, bgFill, radius);

        if (!typing && bounded)
        {
            double fraction = (shownValue - params.Min) / (params.Max - params.Min);

            if (params.Logarithmic && params.Min > 0.0 && shownValue > 0.0)
            {
                fraction = std::log(shownValue / params.Min) / std::log(params.Max / params.Min);
            }

            fraction = std::clamp(fraction, 0.0, 1.0);
            const float thumbX = fieldMin.x + static_cast<float>(fraction) * width;
            const float halfThumb = Px(1.0f);

            // C2: neutral fill left of the thumb, data tint on the 2 px thumb only.
            if (thumbX > fieldMin.x + 1.0f)
            {
                drawList->AddRectFilled(fieldMin,
                                        ImVec2{ thumbX, fieldMax.y },
                                        theme.Colors.FieldFill,
                                        radius);
            }

            drawList->AddRectFilled(ImVec2{ std::max(thumbX - halfThumb, fieldMin.x), fieldMin.y },
                                    ImVec2{ std::min(thumbX + halfThumb, fieldMax.x), fieldMax.y },
                                    WithAlpha(tint, 0.90f));
        }

        // C1: 1 px bottom hairline in FieldEdge on value fields only.
        if (!active && !typing)
        {
            drawList->AddLineH(fieldMin.x + radius * 0.5f,
                               fieldMax.x - radius * 0.5f,
                               fieldMax.y - 1.0f,
                               theme.Colors.FieldEdge,
                               1.0f);
        }

        drawList->ChannelsSetCurrent(1);

        if (!typing)
        {
            foundation::SmallVector<char, 64> valueText;

            if (number.Type == ImGuiDataType_S64)
            {
                valueText.resize(64, '\0');
                std::snprintf(valueText.data(), valueText.size(), "%lld",
                              static_cast<long long>(*static_cast<const int64_t*>(number.Value)));
            }
            else
            {
                FormatValue(shownValue, params.Format, valueText);
            }

            const std::string_view shown{ valueText.data() };
            const float padding = Px(theme.Spacing.Space2);
            const float valueY = 0.5f * (fieldMin.y + fieldMax.y) - 0.5f * LineHeight(TextRole::Row);
            PutText(drawList, TextRole::Row, ImVec2{ fieldMin.x + padding, valueY }, theme.Colors.TextValue, shown);

            if (!params.Unit.empty())
            {
                const float unitX = fieldMin.x + padding + TextWidth(TextRole::Row, shown) + Px(theme.Spacing.Space1);
                const float unitY = 0.5f * (fieldMin.y + fieldMax.y) - 0.5f * LineHeight(TextRole::Unit);
                // TextLabel keeps >= 4.5:1 contrast over FieldFill.
                PutText(drawList, TextRole::Unit, ImVec2{ unitX, unitY }, theme.Colors.TextLabel, params.Unit);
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

        if (active || typing)
        {
            drawList->AddRect(fieldMin, fieldMax, theme.Colors.Accent, radius, Px(1.0f), 0);
        }

        drawList->ChannelsMerge();
        return changed;
    }
}
