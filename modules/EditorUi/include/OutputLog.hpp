#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_OUTPUT_LOG_HPP
#define DIAMOND_DOGS_EDITOR_UI_OUTPUT_LOG_HPP
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace dd::ui
{
    enum class LogLevel : uint8_t
    {
        Invalid = 0,
        Trace,
        Info,
        Warning,
        Error,
    };

    struct LogEntry
    {
        LogLevel Level{ LogLevel::Invalid };
        double TimeSeconds{ 0.0 };
        std::string Text;
    };

    /** @brief The output log: a ring buffer that application code writes to. One thread writes and draws it (the
     *  thread of the first Write); a write from another thread asserts in Debug. When the ring is full, a write
     *  replaces the oldest entry */
    class OutputLog
    {
    public:
        explicit OutputLog(int32_t capacity);

        void Write(LogLevel level, double time_seconds, std::string_view text);
        void Clear() noexcept;

        [[nodiscard]] int32_t Capacity() const noexcept;
        [[nodiscard]] int32_t Count() const noexcept;
        /** @brief The entry at index, 0 is the oldest held */
        [[nodiscard]] const LogEntry& At(int32_t index) const noexcept;
        /** @brief The entries that the ring replaced since the last Clear */
        [[nodiscard]] int64_t Dropped() const noexcept;
        /** @brief The held entries at min_level or above, one line each, oldest first */
        [[nodiscard]] std::string CopyText(LogLevel min_level) const;

        [[nodiscard]] LogLevel Filter() const noexcept;
        void SetFilter(LogLevel min_level) noexcept;

        /** @brief Draws the filter, Copy, Clear and the entries into the current window, above a reserved height
         *  (for the command line). A dd::ui::FrameScope must be open */
        void Draw(float reserved_height);

    private:
        void checkThread();

        std::vector<LogEntry> entries;
        int32_t head{ 0 };
        int32_t count{ 0 };
        int64_t dropped{ 0 };
        LogLevel filter{ LogLevel::Trace };
        int32_t lastDrawnCount{ 0 };
        std::thread::id owner{};
    };

    [[nodiscard]] std::string_view LogLevelName(LogLevel level) noexcept;
}

#endif // !DIAMOND_DOGS_EDITOR_UI_OUTPUT_LOG_HPP
