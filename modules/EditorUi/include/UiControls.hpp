#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_UI_CONTROLS_HPP
#define DIAMOND_DOGS_EDITOR_UI_UI_CONTROLS_HPP
#include "UiTheme.hpp"
#include <cstdint>
#include <span>
#include <string_view>

namespace dd::ui
{
    struct SliderParams
    {
        const char* Id{ nullptr };
        std::string_view Label{};
        std::string_view Hint{};
        std::string_view ValueText{};
        std::string_view UnitText{};
        float Min{ 0.0f };
        float Max{ 1.0f };
        bool Logarithmic{ false };
    };

    /** @brief A numeric value field with a relative drag: drag to change the value by an offset, click and
     *  release without a move to type a value (io.ConfigDragClickToInputText). Edits a double, so Float64 fields
     *  keep their precision. */
    struct LitDragParams
    {
        const char* Id{ nullptr };
        // "%.Nf" with N from 0 to 6. Any other format shows four significant digits
        std::string_view Format{};
        std::string_view Unit{};
        // right-aligned in the field, in the hint color: a derived value, for example "8.2 m/s"
        std::string_view Secondary{};
        // the fill and thumb color. 0 means neutral white
        uint32_t Tint{ 0u };
        double Min{ 0.0 };
        double Max{ 0.0 };
        bool HasBounds{ false };
        // Hard clamp limits for DragScalar; falls back to [Min, Max] when HasBounds is true and HasClamp is false.
        double ClampMin{ 0.0 };
        double ClampMax{ 0.0 };
        bool HasClamp{ false };
        bool Logarithmic{ false };
        // the value change for one pixel of drag. 0 means the range over twice the field width
        double Speed{ 0.0 };
    };

    enum class ButtonKind : uint8_t
    {
        Invalid = 0,
        Primary,
        Secondary,
        Ghost,
    };

    enum class IconKind : uint8_t
    {
        Invalid = 0,
        None,
        Play,
        Pause,
        Dice,
        Copy,
        ChevronDown,
        ChevronRight,
        Plus,
        Minus,
        Select,
        Move,
        Rotate,
        Scale,
        Focus,
        Undo,
        Redo,
        Save,
        Box,
        Prism,
        Cylinder,
        Sphere,
        Level,
        Frame,
        Folder,
    };

    struct ButtonParams
    {
        const char* Id{ nullptr };
        std::string_view Label{};
        ButtonKind Kind{ ButtonKind::Secondary };
        IconKind Icon{ IconKind::None };
        // 0 fits content; negative fills available width; positive uses Px(Width)
        float Width{ 0.0f };
        // 0 uses ControlHeight; positive uses Px(Height)
        float Height{ 0.0f };
        std::string_view Tooltip{};
    };

    /** @brief A square-cornered card with a large icon over its label, for palettes and asset grids. The item that it
     *  leaves behind can start a drag. */
    struct TileParams
    {
        const char* Id{ nullptr };
        std::string_view Label{};
        IconKind Icon{ IconKind::None };
        // the side lengths at a DPI scale of 1
        float Width{ 72.0f };
        float Height{ 64.0f };
        std::string_view Tooltip{};
        bool Selected{ false };
    };

    struct IntFieldParams
    {
        const char* Id{ nullptr };
        IconKind ActionIcon{ IconKind::None };
        std::string_view ActionTooltip{};
        int32_t Min{ 0 };
        int32_t Max{ 0 };
        bool HasBounds{ false };
    };

    struct IntFieldResult
    {
        bool Changed{ false };
        bool ActionClicked{ false };
    };

    struct ScrubberParams
    {
        const char* Id{ nullptr };
        std::string_view FrameLabel{};
        int32_t FrameCount{ 0 };
        // 0 fills available width; positive uses Px(Width)
        float Width{ 0.0f };
    };

    struct ChoiceRowParams
    {
        const char* Id{ nullptr };
        std::string_view Label{};
        std::string_view Doc{};
        std::string_view PreviewOverride{};
        bool NonDefault{ false };
    };

    [[nodiscard]] bool DrawButton(const ButtonParams& params);

    [[nodiscard]] bool DrawTile(const TileParams& params);

    /** @brief Draws an icon on the current window, centred at a screen position, with no item of its own. size is at a
     *  DPI scale of 1 */
    void DrawIconAt(IconKind icon, float center_x, float center_y, float size, uint32_t color);

    [[nodiscard]] bool DrawLitDrag(const LitDragParams& params,
                                   double* value);

    /** @brief DrawLitDrag for whole numbers. Format is not used. A slow drag adds up until it makes a whole step. */
    [[nodiscard]] bool DrawLitDragInt(const LitDragParams& params,
                                      int64_t* value);

    /** @brief The name of the thing that a panel shows, in the Title role. */
    void DrawPanelTitle(std::string_view text);

    /** @brief A section heading that folds: sentence case, a full-width top divider, and a stroked chevron.
     *  Keeps its state in ImGui's storage. Returns true while the section is open. */
    [[nodiscard]] bool DrawSectionFold(std::string_view label,
                                       bool default_open);

    /** @brief A line that wraps at the right edge of the panel. DrawNote is the same in the hint color. */
    void DrawWarning(std::string_view text);

    void DrawSectionHeader(std::string_view label);

    void DrawKeyValue(std::string_view label,
                      std::string_view value,
                      std::string_view unit);

    void DrawNote(std::string_view text);

    [[nodiscard]] bool DrawToggle(const char* id,
                                  std::string_view label,
                                  bool* value);

    [[nodiscard]] IntFieldResult DrawIntField(const IntFieldParams& params,
                                              int32_t* value);

    [[nodiscard]] bool DrawScrubber(const ScrubberParams& params,
                                    int32_t* current_frame);

    [[nodiscard]] int32_t ScrubberFrameFromX(float x,
                                             float track_min_x,
                                             float track_max_x,
                                             int32_t frame_count) noexcept;

    /** @brief A closed list that opens below itself, as wide as the current item width. preview shows in place of the
     *  selected option when it is not empty. selected can be -1. */
    [[nodiscard]] bool DrawChoice(const char* id,
                                  std::span<const std::string_view> options,
                                  std::string_view preview,
                                  int32_t& selected);

    [[nodiscard]] bool DrawChoiceRow(const ChoiceRowParams& params,
                                     std::span<const std::string_view> options,
                                     int32_t& selected);

    [[nodiscard]] bool DrawViewTabs(const char* id,
                                    std::span<const std::string_view> options,
                                    int32_t& selected);

    [[nodiscard]] bool DrawTelemetryToggle(const char* id,
                                           std::string_view label,
                                           std::string_view state_off,
                                           std::string_view state_on,
                                           bool* value);

    [[nodiscard]] bool DrawSegmentedSelector(const char* id,
                                             std::span<const std::string_view> options,
                                             int32_t& selected,
                                             int32_t columns);

    [[nodiscard]] bool DrawArtistSlider(const SliderParams& params,
                                        float* value);

    [[nodiscard]] bool DrawAngleSlider(const SliderParams& params,
                                       float* degrees);
}

#endif // !DIAMOND_DOGS_EDITOR_UI_UI_CONTROLS_HPP
