#include "CommandLine.hpp"
#include "OutputLog.hpp"
#include <gtest/gtest.h>
#include <format>
#include <string>

TEST(OutputLogTests, RingKeepsTheNewestAndCountsTheDropped)
{
    dd::ui::OutputLog log{ 3 };
    EXPECT_EQ(log.Capacity(), 3);
    EXPECT_EQ(log.Count(), 0);

    for (int32_t index = 0; index < 5; ++index)
    {
        log.Write(dd::ui::LogLevel::Info, static_cast<double>(index), std::format("line {}", index));
    }

    ASSERT_EQ(log.Count(), 3);
    EXPECT_EQ(log.Dropped(), 2);
    EXPECT_EQ(log.At(0).Text, "line 2");
    EXPECT_EQ(log.At(1).Text, "line 3");
    EXPECT_EQ(log.At(2).Text, "line 4");
    EXPECT_DOUBLE_EQ(log.At(2).TimeSeconds, 4.0);

    log.Clear();
    EXPECT_EQ(log.Count(), 0);
    EXPECT_EQ(log.Dropped(), 0);
    log.Write(dd::ui::LogLevel::Error, 9.0, "after clear");
    ASSERT_EQ(log.Count(), 1);
    EXPECT_EQ(log.At(0).Text, "after clear");
}

TEST(OutputLogTests, CopyTextKeepsTheLevelsAtOrAboveTheFilter)
{
    dd::ui::OutputLog log{ 8 };
    log.Write(dd::ui::LogLevel::Trace, 0.5, "trace line");
    log.Write(dd::ui::LogLevel::Info, 1.0, "info line");
    log.Write(dd::ui::LogLevel::Warning, 1.5, "warning line");
    log.Write(dd::ui::LogLevel::Error, 2.0, "error line");

    const std::string all = log.CopyText(dd::ui::LogLevel::Trace);
    EXPECT_NE(all.find("trace line"), std::string::npos);
    EXPECT_NE(all.find("error line"), std::string::npos);

    const std::string warnings = log.CopyText(dd::ui::LogLevel::Warning);
    EXPECT_EQ(warnings.find("trace line"), std::string::npos);
    EXPECT_EQ(warnings.find("info line"), std::string::npos);
    EXPECT_NE(warnings.find("warning line"), std::string::npos);
    EXPECT_NE(warnings.find("error line"), std::string::npos);
    // oldest first, one line each
    EXPECT_LT(warnings.find("warning line"), warnings.find("error line"));
    EXPECT_EQ(std::ranges::count(warnings, '\n'), 2);
}

TEST(CommandHistoryTests, UpAndDownWalkTheLines)
{
    dd::ui::CommandHistory history{ 3 };
    EXPECT_FALSE(history.Older().has_value());
    EXPECT_FALSE(history.Newer().has_value());

    history.Push("call frame.info");
    history.Push("get Settings.Sea");
    history.Push("get Settings.Sea");
    history.Push("");
    EXPECT_EQ(history.Count(), 2);

    EXPECT_EQ(history.Older(), "get Settings.Sea");
    EXPECT_EQ(history.Older(), "call frame.info");
    // the oldest line stays
    EXPECT_EQ(history.Older(), "call frame.info");
    EXPECT_EQ(history.Newer(), "get Settings.Sea");
    // past the newest line: an empty line, then nothing
    EXPECT_EQ(history.Newer(), "");
    EXPECT_FALSE(history.Newer().has_value());

    history.Push("describe");
    history.Push("call app.quit");
    EXPECT_EQ(history.Count(), 3);
    EXPECT_EQ(history.At(0), "get Settings.Sea");
    EXPECT_EQ(history.Older(), "call app.quit");
}
