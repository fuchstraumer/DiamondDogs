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

        constexpr std::array<std::string_view, 4> k_FilterNames{ "ALL", "INFO", "WARNING", "ERROR" };
        constexpr std::array<LogLevel, 4> k_FilterLevels{ LogLevel::Trace, LogLevel::Info, LogLevel::Warning,
                                                          LogLevel::Error };
        int32_t selected = static_cast<int32_t>(std::distance(k_FilterLevels.begin(),
                                                              std::ranges::find(k_FilterLevels, filter)));
        const float toolsWidth = Px(140.0f);
        const float filterWidth = std::max(ImGui::GetContentRegionAvail().x - toolsWidth, Px(120.0f));

        if (ImGui::BeginChild("##log_filter", ImVec2{ filterWidth, Px(theme.Spacing.OptionHeight) },
                              ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
        {
            if (DrawSegmentedSelector("##log_level", k_FilterNames, selected, 4))
            {
                filter = k_FilterLevels[static_cast<size_t>(std::clamp(selected, 0, 3))];
            }
        }

        ImGui::EndChild();
        ImGui::SameLine();

        if (ImGui::Button("COPY"))
        {
            const std::string text = CopyText(filter);
            ImGui::SetClipboardText(text.c_str());
        }

        ImGui::SameLine();

        if (ImGui::Button("CLEAR"))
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

            for (int32_t index = 0; index < count; ++index)
            {
                const LogEntry& entry = At(index);

                if (entry.Level < filter)
                {
                    continue;
                }

                ImGui::PushStyleColor(ImGuiCol_Text, theme.Colors.TextHint);
                ImGui::Text("%9.3f", entry.TimeSeconds);
                ImGui::PopStyleColor();
                ImGui::SameLine();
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
            return colors.TextLabel;
        case dd::ui::LogLevel::Warning:
            return dd::ui::DataColor("Log.Warning");
        case dd::ui::LogLevel::Error:
            return colors.Warning;
        case dd::ui::LogLevel::Info:
        case dd::ui::LogLevel::Invalid:
            break;
        }

        return colors.TextValue;
    }
}
