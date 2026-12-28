#pragma once
#ifndef DIAMOND_DOGS_WEB_PLATFORM_WEB_INPUT_SOURCE_HPP
#define DIAMOND_DOGS_WEB_PLATFORM_WEB_INPUT_SOURCE_HPP
#include "InputTypes.hpp"
#include <cstdint>
#include <memory>
#include <string_view>

namespace input
{
    class FrameAssembler;
}

namespace web_platform
{
    /** @brief Stages DOM pointer, wheel, keyboard, and focus events and drains them into a FrameAssembler. */
    class WebInputSource
    {
    public:

        explicit WebInputSource(std::string_view canvas_selector) noexcept;

        ~WebInputSource();

        WebInputSource(const WebInputSource&) = delete;

        WebInputSource& operator=(const WebInputSource&) = delete;

        WebInputSource(WebInputSource&&) = delete;

        WebInputSource& operator=(WebInputSource&&) = delete;

        /** @brief Sets the assembler that receives drained events during Flush. */
        void SetAssembler(input::FrameAssembler* assembler) noexcept;

        /** @brief Translates all staged DOM events into the attached FrameAssembler and clears the staging buffer. */
        void Flush() noexcept;

        /** @brief Returns the last observed canvas framebuffer width in pixels. */
        [[nodiscard]] int32_t CanvasWidth() const noexcept;

        /** @brief Returns the last observed canvas framebuffer height in pixels. */
        [[nodiscard]] int32_t CanvasHeight() const noexcept;

    private:

        struct StagedEvent;
        struct StagingState;

        void flushFocus(const StagedEvent& record, int64_t timestamp_ns, input::ModifierFlags modifiers) noexcept;
        void flushWheel(const StagedEvent& record, int64_t timestamp_ns, input::ModifierFlags modifiers) noexcept;
        void flushKey(const StagedEvent& record, int64_t timestamp_ns, input::ModifierFlags modifiers) noexcept;
        void flushMousePointer(const StagedEvent& record, int64_t timestamp_ns,
            input::ModifierFlags modifiers) noexcept;
        void flushTouchPointer(const StagedEvent& record, input::DeviceKind device, int64_t timestamp_ns,
            input::ModifierFlags modifiers) noexcept;

        std::unique_ptr<StagingState> staging;
        input::FrameAssembler* assembler{ nullptr };
        float lastMouseX{ 0.0f };
        float lastMouseY{ 0.0f };
        bool hasMouseBaseline{ false };
    };
}

#endif // !DIAMOND_DOGS_WEB_PLATFORM_WEB_INPUT_SOURCE_HPP
