#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_UI_LAYOUT_HPP
#define DIAMOND_DOGS_EDITOR_UI_UI_LAYOUT_HPP
#include "UiTheme.hpp"
#include "containers/SmallVector.hpp"
#include <cstdint>
#include <span>
#include <string_view>

namespace dd::ui
{
    struct Rect
    {
        float MinX{ 0.0f };
        float MinY{ 0.0f };
        float MaxX{ 0.0f };
        float MaxY{ 0.0f };

        [[nodiscard]] float Width() const noexcept;
        [[nodiscard]] float Height() const noexcept;
        [[nodiscard]] bool IsEmpty() const noexcept;
        [[nodiscard]] Rect Inset(float horizontal, float vertical) const noexcept;
    };

    enum class SizeKind : uint8_t
    {
        Invalid = 0,
        Fit,
        Fixed,
        Fraction,
        Fill,
    };

    struct SizeSpec
    {
        SizeKind Kind{ SizeKind::Fit };
        float Value{ 0.0f };

        [[nodiscard]] static constexpr SizeSpec Fit() noexcept
        {
            return SizeSpec{ SizeKind::Fit, 0.0f };
        }

        [[nodiscard]] static constexpr SizeSpec Fixed(float pixels) noexcept
        {
            return SizeSpec{ SizeKind::Fixed, pixels };
        }

        [[nodiscard]] static constexpr SizeSpec Fraction(float ratio) noexcept
        {
            return SizeSpec{ SizeKind::Fraction, ratio };
        }

        [[nodiscard]] static constexpr SizeSpec Fill(float weight) noexcept
        {
            return SizeSpec{ SizeKind::Fill, weight };
        }

        [[nodiscard]] static constexpr SizeSpec FillEqual() noexcept
        {
            return SizeSpec{ SizeKind::Fill, 1.0f };
        }
    };

    enum class CrossAlign : uint8_t
    {
        Invalid = 0,
        Start,
        Center,
        End,
        Stretch,
    };

    struct BoxStyle
    {
        float Gap{ 6.0f };
        float PaddingX{ 0.0f };
        float PaddingY{ 0.0f };
        CrossAlign Align{ CrossAlign::Stretch };
        uint32_t BackgroundColor{ 0u };
        uint32_t BorderColor{ 0u };
        float Rounding{ 0.0f };
    };

    inline constexpr BoxStyle k_DefaultBoxStyle{};

    /** @brief Computes exact slot sizes along a 1D axis from SizeSpec definitions. */
    void SolveTrackSizes(float available_extent,
                         float gap,
                         std::span<const SizeSpec> specs,
                         std::span<float> out_sizes) noexcept;

    /** @brief Computes aligned column Rects inside bounds using the horizontal layout rules of HBox. */
    void SolveHorizontalRects(const Rect& bounds,
                              std::span<const SizeSpec> columns,
                              const BoxStyle& style,
                              std::span<Rect> out_rects) noexcept;

    /** @brief Computes the Rect for one 2D grid cell inside origin_bounds. */
    [[nodiscard]] Rect SolveGridCellRect(const Rect& origin_bounds,
                                         int32_t columns,
                                         float row_height,
                                         float gap_x,
                                         float gap_y,
                                         int32_t cell_index) noexcept;

    /** @brief Vertical RAII layout container that allocates ImGui cursor slots downward. */
    class VBox
    {
    public:
        explicit VBox(const BoxStyle& style);
        VBox(const Rect& bounds, const BoxStyle& style);
        ~VBox();

        VBox(const VBox&) = delete;
        VBox& operator=(const VBox&) = delete;

        /** @brief Reserves vertical space, places the ImGui cursor, sets item width, and returns the Rect. */
        [[nodiscard]] Rect Slot(SizeSpec height);
        void Spacer(float pixels);
        void Divider();

        [[nodiscard]] const Rect& Bounds() const noexcept;
        [[nodiscard]] float CursorY() const noexcept;

    private:
        void initFromBounds(const Rect& bounds, const BoxStyle& style);
        void releasePushedSlot() noexcept;

        Rect bounds{};
        BoxStyle style{};
        float cursorY{ 0.0f };
        float maxReachedY{ 0.0f };
        int32_t slotCount{ 0 };
        bool hasExplicitBounds{ false };
        bool hasPushedItemWidth{ false };
        bool hasPushedSlotScope{ false };
    };

    /** @brief Horizontal RAII layout container with pre-solved column Rects. */
    class HBox
    {
    public:
        HBox(float height, std::span<const SizeSpec> columns, const BoxStyle& style);
        HBox(const Rect& bounds, std::span<const SizeSpec> columns, const BoxStyle& style);
        ~HBox();

        HBox(const HBox&) = delete;
        HBox& operator=(const HBox&) = delete;

        /** @brief Advances to the next column, places the ImGui cursor, sets item width, and returns its Rect. */
        [[nodiscard]] Rect Next();
        [[nodiscard]] int32_t ColumnCount() const noexcept;

    private:
        void initFromBounds(const Rect& bounds,
                            std::span<const SizeSpec> columns,
                            const BoxStyle& style);
        void releasePushedColumn() noexcept;

        Rect bounds{};
        foundation::SmallVector<Rect, 4> columnRects;
        int32_t nextIndex{ 0 };
        bool hasPushedItemWidth{ false };
        bool hasPushedSlotScope{ false };
    };

    /** @brief Uniform multi-column grid RAII layout container. */
    class Grid
    {
    public:
        Grid(int32_t columns, float _row_height, float _gap_x, float _gap_y);
        Grid(const Rect& bounds, int32_t columns, float _row_height, float _gap_x, float _gap_y);
        ~Grid();

        Grid(const Grid&) = delete;
        Grid& operator=(const Grid&) = delete;

        /** @brief Advances to the next grid cell, places the ImGui cursor, sets item width, and returns its Rect. */
        [[nodiscard]] Rect NextCell();

    private:
        void initFromBounds(const Rect& bounds);
        void releasePushedCell() noexcept;

        Rect bounds{};
        int32_t columns{ 1 };
        float rowHeight{ 24.0f };
        float gapX{ 6.0f };
        float gapY{ 6.0f };
        int32_t cellCount{ 0 };
        bool hasPushedItemWidth{ false };
        bool hasPushedSlotScope{ false };
    };

    /** @brief Framed RAII section card with header text and padded inner layout bounds. */
    class Card
    {
    public:
        explicit Card(std::string_view title);
        ~Card();

        Card(const Card&) = delete;
        Card& operator=(const Card&) = delete;

    private:
        Rect outerBounds{};
        Rect innerBounds{};
        uint32_t borderColor{ 0u };
        uint32_t backgroundColor{ 0u };
        float rounding{ 0.0f };
        float paddingY{ 0.0f };
        bool pushedScope{ false };
    };

    /** @brief What one property row shows in its label column. */
    struct RowSpec
    {
        std::string_view Label;
        // the label's tooltip
        std::string_view Doc;
        // a small tag at the right end of the label column. Empty means none
        std::string_view Badge;
        // 0 means the frame height
        float Height{ 0.0f };
        // draws the mark of a value that is not its default
        bool NonDefault{ false };
    };

    /** @brief The label column width for a row of this width, in pixels: a fraction of the row, clamped to the
     *  theme's minimum and maximum (scaled by the frame DPI). */
    [[nodiscard]] float LabelColumnWidth(float row_width) noexcept;

    /** @brief Tighter padding and a smaller face until the scope ends, for inspectors, lists and logs. Open it before
     *  the window that it applies to, so that it outlives every End */
    class CompactScope
    {
    public:
        CompactScope();
        ~CompactScope();

        CompactScope(const CompactScope&) = delete;
        CompactScope& operator=(const CompactScope&) = delete;

    private:
        bool pushed{ false };
    };

    /** @brief Two-column RAII inspector row, the one row layout for every scalar kind. The label column holds the
     *  non-default mark, the label (with an ellipsis and a tooltip when it does not fit) and the badge. A click on
     *  the label does nothing to the value. */
    class PropertyRow
    {
    public:
        PropertyRow(std::string_view label, float height);
        explicit PropertyRow(const RowSpec& spec);
        ~PropertyRow();

        PropertyRow(const PropertyRow&) = delete;
        PropertyRow& operator=(const PropertyRow&) = delete;

        [[nodiscard]] const Rect& ValueRect() const noexcept;
        // true in the frame of a right click on the label, so that the caller can open the row's menu
        [[nodiscard]] bool LabelRightClicked() const noexcept;

    private:
        void initRow(const RowSpec& spec);

        Rect rowBounds{};
        Rect valueRect{};
        bool pushedItemWidth{ false };
        bool pushedScope{ false };
        bool labelRightClicked{ false };
    };

    /** @brief Scrollable upper region of a panel that leaves space at the bottom for a pinned PanelFooter. */
    class PanelBody
    {
    public:
        PanelBody(const char* id, float footer_height);
        ~PanelBody();

        PanelBody(const PanelBody&) = delete;
        PanelBody& operator=(const PanelBody&) = delete;

    private:
        bool begun{ false };
    };

    /** @brief Pinned bottom bar of a panel with a full-width top divider. Place right after PanelBody closes. */
    class PanelFooter
    {
    public:
        explicit PanelFooter(const char* id);
        ~PanelFooter();

        PanelFooter(const PanelFooter&) = delete;
        PanelFooter& operator=(const PanelFooter&) = delete;

    private:
        bool pushed{ false };
    };
}

#endif // !DIAMOND_DOGS_EDITOR_UI_UI_LAYOUT_HPP
