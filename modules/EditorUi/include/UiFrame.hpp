#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_UI_FRAME_HPP
#define DIAMOND_DOGS_EDITOR_UI_UI_FRAME_HPP
#include "UiTheme.hpp"
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct ImGuiFontSet;

namespace dd::ui
{
    class EditProposalSink;

    /** @brief Data colors (wind, swell, profiler queues) by name. The application fills it; widgets ask by name */
    class DataColorRegistry
    {
    public:
        /** @brief The color that Get returns for a name that is not set: magenta, so that a missing name shows */
        static constexpr uint32_t k_MissingColor{ 0xFFFF00FFu };

        /** @brief Sets the color of a name. A second Set of one name replaces the color */
        void Set(std::string_view name, uint32_t color);
        [[nodiscard]] uint32_t Get(std::string_view name) const noexcept;
        [[nodiscard]] bool Contains(std::string_view name) const noexcept;
        [[nodiscard]] int32_t Count() const noexcept;

    private:
        struct Entry
        {
            std::string Name;
            uint32_t Color{ 0u };
        };

        std::vector<Entry> entries;
    };

    /** @brief What every widget reads in one ImGui frame. The UI thread pushes it once per frame */
    struct Frame
    {
        const UiTheme* Theme{ nullptr };
        const ImGuiFontSet* Fonts{ nullptr };
        const DataColorRegistry* DataColors{ nullptr };
        /** @brief Where the Inspector sends its edits. Null when nothing in the frame edits */
        EditProposalSink* Proposals{ nullptr };
        float DpiScale{ 1.0f };
        double TimeSeconds{ 0.0 };
    };

    /** @brief Makes frame current until the scope ends. Theme must be non-null. Nesting is not allowed */
    class FrameScope
    {
    public:
        explicit FrameScope(const Frame& frame) noexcept;
        ~FrameScope();

        FrameScope(const FrameScope&) = delete;
        FrameScope& operator=(const FrameScope&) = delete;
    };

    /** @brief The current frame. With no FrameScope, a frame with the editor theme and no fonts */
    [[nodiscard]] const Frame& CurrentFrame() noexcept;
    [[nodiscard]] const UiTheme& CurrentTheme() noexcept;
    /** @brief The current frame's color for name, or DataColorRegistry::k_MissingColor */
    [[nodiscard]] uint32_t DataColor(std::string_view name) noexcept;
    /** @brief pixels times the current frame's DPI scale */
    [[nodiscard]] float Px(float pixels) noexcept;
}

#endif // !DIAMOND_DOGS_EDITOR_UI_UI_FRAME_HPP
