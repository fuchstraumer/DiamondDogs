#include "UiFrame.hpp"
#include <algorithm>
#include <cassert>

namespace
{
    [[nodiscard]] const dd::ui::Frame& FallbackFrame() noexcept;

    // the UI thread alone reads and writes this, so it needs no lock
    const dd::ui::Frame* currentFrame{ nullptr };
}

namespace dd::ui
{
    void DataColorRegistry::Set(std::string_view name, uint32_t color)
    {
        for (Entry& entry : entries)
        {
            if (entry.Name == name)
            {
                entry.Color = color;
                return;
            }
        }

        entries.push_back(Entry{ std::string{ name }, color });
    }

    uint32_t DataColorRegistry::Get(std::string_view name) const noexcept
    {
        for (const Entry& entry : entries)
        {
            if (entry.Name == name)
            {
                return entry.Color;
            }
        }

        return k_MissingColor;
    }

    bool DataColorRegistry::Contains(std::string_view name) const noexcept
    {
        return std::ranges::any_of(entries, [name](const Entry& entry) { return entry.Name == name; });
    }

    int32_t DataColorRegistry::Count() const noexcept
    {
        return static_cast<int32_t>(std::ssize(entries));
    }

    FrameScope::FrameScope(const Frame& frame) noexcept
    {
        assert(currentFrame == nullptr);
        assert(frame.Theme != nullptr);
        currentFrame = &frame;
    }

    FrameScope::~FrameScope()
    {
        currentFrame = nullptr;
    }

    const Frame& CurrentFrame() noexcept
    {
        return currentFrame != nullptr ? *currentFrame : FallbackFrame();
    }

    const UiTheme& CurrentTheme() noexcept
    {
        return *CurrentFrame().Theme;
    }

    uint32_t DataColor(std::string_view name) noexcept
    {
        const DataColorRegistry* registry = CurrentFrame().DataColors;
        return registry != nullptr ? registry->Get(name) : DataColorRegistry::k_MissingColor;
    }

    float Px(float pixels) noexcept
    {
        return pixels * CurrentFrame().DpiScale;
    }
}

namespace
{
    const dd::ui::Frame& FallbackFrame() noexcept
    {
        static const dd::ui::UiTheme k_Theme = dd::ui::MakeEditorTheme();
        static const dd::ui::Frame k_Frame{ .Theme = &k_Theme };
        return k_Frame;
    }
}
