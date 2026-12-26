#include "OutputLog.hpp"
#include "UiControls.hpp"
#include "UiFrame.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>

namespace
{
    [[nodiscard]] uint32_t LevelColor(dd::ui::LogLevel level) noexcept;
    [[nodiscard]] uint32_t LevelBadgeColor(dd::ui::LogLevel level) noexcept;
    [[nodiscard]] std::string_view LevelTag(dd::ui::LogLevel level) noexcept;
    [[nodiscard]] std::string FormatTimestamp(double seconds);
}

namespace dd::ui
{
    OutputLog::OutputLog(int32_t capacity)
    {
        assert(capacity > 0);
        entries.resize(static_cast<size_t>(std::max(capacity, 1)));
    }

    void OutputLog::Write(LogLevel level, double time_seconds, std::string_view text)
    {
        checkThread();
        const int32_t capacity = Capacity();
        const int32_t slot = (head + count) % capacity;
        LogEntry& entry = entries[static_cast<size_t>(slot)];
        entry.Level = level;
        entry.TimeSeconds = time_seconds;
        entry.Text.assign(text);

        if (count < capacity)
        {
            ++count;
        }
        else
        {
            head = (head + 1) % capacity;
            ++dropped;
        }
    }

    void OutputLog::Clear() noexcept
    {
        head = 0;
        count = 0;
        dropped = 0;
        lastDrawnCount = 0;
    }

    int32_t OutputLog::Capacity() const noexcept
    {
        return static_cast<int32_t>(std::ssize(entries));
    }

    int32_t OutputLog::Count() const noexcept
    {
        return count;
    }

    const LogEntry& OutputLog::At(int32_t index) const noexcept
    {
        assert(index >= 0 && index < count);
        return entries[static_cast<size_t>((head + index) % Capacity())];
    }

    int64_t OutputLog::Dropped() const noexcept
    {
        return dropped;
    }

    std::string OutputLog::CopyText(LogLevel min_level) const
    {
        std::string text;

        for (int32_t index = 0; index < count; ++index)
        {
            const LogEntry& entry = At(index);

            if (entry.Level >= min_level)
            {
                text += std::format("{:9.3f} {:<7} {}\n", entry.TimeSeconds, LogLevelName(entry.Level), entry.Text);
            }
        }

        return text;
    }

    LogLevel OutputLog::Filter() const noexcept
    {
        return filter;
    }

    void OutputLog::SetFilter(LogLevel min_level) noexcept
    {
        filter = min_level;
    }

    void OutputLog::Draw(float reserved_height)
    {
        checkThread();
        const UiTheme& theme = CurrentTheme();

        constexpr std::array<std::string_view, 4> k_FilterNames{ "All", "Info", "Warnings", "Errors" };
        constexpr std::array<LogLevel, 4> k_FilterLevels{ LogLevel::Trace, LogLevel::Info, LogLevel::Warning,
                                                          LogLevel::Error };
        int32_t selected = static_cast<int32_t>(std::distance(k_FilterLevels.begin(),
                                                              std::ranges::find(k_FilterLevels, filter)));

        if (DrawSegmentedSelector("##log_level", k_FilterNames, selected, 4))
        {
            filter = k_FilterLevels[static_cast<size_t>(std::clamp(selected, 0, 3))];
        }

        const float actionGap = Px(theme.Spacing.Space1);
        const float copyWidth = Px(68.0f);
        const float clearWidth = Px(54.0f);
        const float actionsWidth = copyWidth + clearWidth + actionGap;
        const float rightStartX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - actionsWidth;

        if (rightStartX > ImGui::GetCursorPosX())
        {
            ImGui::SameLine(rightStartX);
        }
        else
        {
            ImGui::SameLine();
        }

        if (DrawButton(ButtonParams
        {
            .Id = "##log_copy",
            .Label = "Copy",
            .Kind = ButtonKind::Ghost,
            .Icon = IconKind::Copy,
            .Width = 68.0f,
            .Height = 0.0f,
        }))
        {
            const std::string text = CopyText(filter);
            ImGui::SetClipboardText(text.c_str());
        }

        ImGui::SameLine(0.0f, actionGap);

        if (DrawButton(ButtonParams
        {
            .Id = "##log_clear",
            .Label = "Clear",
            .Kind = ButtonKind::Ghost,
            .Icon = IconKind::None,
            .Width = 54.0f,
            .Height = 0.0f,
        }))
        {
            Clear();
        }

        const float listHeight = std::max(ImGui::GetContentRegionAvail().y - reserved_height, Px(20.0f));

        if (ImGui::BeginChild("##log_entries", ImVec2{ 0.0f, listHeight }, ImGuiChildFlags_None,
                              ImGuiWindowFlags_HorizontalScrollbar))
        {
            const ResolvedFont font = ResolveFont(TextRole::Log);
            ImGui::PushFont(font.Font, font.Size);
            const bool atBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f;
            const float levelColWidth = Px(52.0f);

            for (int32_t index = 0; index < count; ++index)
            {
                const LogEntry& entry = At(index);

                if (entry.Level < filter)
                {
                    continue;
                }

                const std::string stamp = FormatTimestamp(entry.TimeSeconds);
                ImGui::PushStyleColor(ImGuiCol_Text, theme.Colors.TextHint);
                ImGui::TextUnformatted(stamp.data(), stamp.data() + stamp.size());
                ImGui::PopStyleColor();

                ImGui::SameLine(0.0f, Px(theme.Spacing.Space2));
                const float levelStartX = ImGui::GetCursorPosX();
                const std::string_view tag = LevelTag(entry.Level);
                ImGui::PushStyleColor(ImGuiCol_Text, LevelBadgeColor(entry.Level));
                ImGui::TextUnformatted(tag.data(), tag.data() + tag.size());
                ImGui::PopStyleColor();

                ImGui::SameLine(levelStartX + levelColWidth);
                ImGui::PushStyleColor(ImGuiCol_Text, LevelColor(entry.Level));
                ImGui::TextUnformatted(entry.Text.data(), entry.Text.data() + entry.Text.size());
                ImGui::PopStyleColor();
            }

            // follow new entries, unless the user scrolled up to read
            if (count != lastDrawnCount && atBottom)
            {
                ImGui::SetScrollHereY(1.0f);
            }

            lastDrawnCount = count;
            ImGui::PopFont();
        }

        ImGui::EndChild();
    }

    void OutputLog::checkThread()
    {
        if (owner == std::thread::id{})
        {
            owner = std::this_thread::get_id();
        }

        assert(owner == std::this_thread::get_id());
    }

    std::string_view LogLevelName(LogLevel level) noexcept
    {
        switch (level)
        {
        case LogLevel::Trace:
            return "trace";
        case LogLevel::Info:
            return "info";
        case LogLevel::Warning:
            return "warning";
        case LogLevel::Error:
            return "error";
        case LogLevel::Invalid:
            break;
        }

        return "invalid";
    }
}

namespace
{
    uint32_t LevelColor(dd::ui::LogLevel level) noexcept
    {
        const dd::ui::UiColors& colors = dd::ui::CurrentTheme().Colors;

        switch (level)
        {
        case dd::ui::LogLevel::Trace:
            return colors.TextHint;
        case dd::ui::LogLevel::Warning:
            return dd::ui::DataColor("Log.Warning");
        case dd::ui::LogLevel::Error:
            return colors.Warning;
        case dd::ui::LogLevel::Info:
        case dd::ui::LogLevel::Invalid:
            break;
        }

        return colors.TextLabel;
    }

    uint32_t LevelBadgeColor(dd::ui::LogLevel level) noexcept
    {
        const dd::ui::UiColors& colors = dd::ui::CurrentTheme().Colors;

        switch (level)
        {
        case dd::ui::LogLevel::Warning:
            return dd::ui::DataColor("Log.Warning");
        case dd::ui::LogLevel::Error:
            return colors.Warning;
        case dd::ui::LogLevel::Trace:
        case dd::ui::LogLevel::Info:
        case dd::ui::LogLevel::Invalid:
            break;
        }

        return colors.TextHint;
    }

    std::string_view LevelTag(dd::ui::LogLevel level) noexcept
    {
        switch (level)
        {
        case dd::ui::LogLevel::Trace:
            return "trace";
        case dd::ui::LogLevel::Info:
            return "info";
        case dd::ui::LogLevel::Warning:
            return "warn";
        case dd::ui::LogLevel::Error:
            return "error";
        case dd::ui::LogLevel::Invalid:
            break;
        }

        return "";
    }

    std::string FormatTimestamp(double seconds)
    {
        const double clamped = std::max(seconds, 0.0);
        const int64_t totalMs = static_cast<int64_t>(clamped * 1000.0);
        const int64_t minutes = totalMs / 60000;
        const int64_t secs = (totalMs / 1000) % 60;
        const int64_t millis = totalMs % 1000;
        return std::format("{:02d}:{:02d}.{:03d}", minutes, secs, millis);
    }
}
