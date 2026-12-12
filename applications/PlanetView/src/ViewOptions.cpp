#include "ViewOptions.hpp"
#include <charconv>
#include <format>
#include <optional>

namespace planet_view
{
    namespace
    {
        constexpr std::string_view k_Usage =
            "usage: PlanetView --capture=<PlanetGen capture dir with raw_frames.json> --time-my=<simulation time in My> "
            "[--frames=N] [--validation=off] [--screenshot-frame=N] [--sky=<BC6H cube map .ktx from megapack cube>]";

        [[nodiscard]] std::optional<std::string_view> ValueOf(std::string_view argument, std::string_view prefix)
        {
            if (!argument.starts_with(prefix))
            {
                return std::nullopt;
            }

            return argument.substr(prefix.size());
        }

        [[nodiscard]] std::optional<int32_t> NonNegativeInt(std::string_view text)
        {
            int32_t value = 0;
            const std::from_chars_result parsed = std::from_chars(text.data(), text.data() + text.size(), value);

            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || value < 0)
            {
                return std::nullopt;
            }

            return value;
        }
    }

    std::expected<ViewOptions, std::string> ParseViewOptions(std::span<const std::string_view> arguments)
    {
        std::optional<std::filesystem::path> captureDir;
        std::optional<double> timeMy;
        int32_t frameLimit = 0;
        bool validation = true;
        std::optional<int32_t> screenshotFrame;
        std::optional<std::filesystem::path> skyCube;

        for (const std::string_view argument : arguments)
        {
            if (argument == "--validation=off")
            {
                validation = false;
                continue;
            }

            if (const std::optional<std::string_view> frames = ValueOf(argument, "--frames="))
            {
                const std::optional<int32_t> value = NonNegativeInt(*frames);

                if (!value)
                {
                    return std::unexpected(std::format("--frames: '{}' is not a count\n{}", *frames, k_Usage));
                }

                frameLimit = *value;
                continue;
            }

            if (const std::optional<std::string_view> shot = ValueOf(argument, "--screenshot-frame="))
            {
                screenshotFrame = NonNegativeInt(*shot);

                if (!screenshotFrame)
                {
                    return std::unexpected(std::format("--screenshot-frame: '{}' is not a frame\n{}", *shot, k_Usage));
                }

                continue;
            }

            if (const std::optional<std::string_view> sky = ValueOf(argument, "--sky="))
            {
                if (sky->empty())
                {
                    return std::unexpected(std::format("--sky: needs a path\n{}", k_Usage));
                }

                skyCube = std::filesystem::path(*sky);
                continue;
            }

            if (const std::optional<std::string_view> capture = ValueOf(argument, "--capture="))
            {
                captureDir = std::filesystem::path(*capture);
                continue;
            }

            if (const std::optional<std::string_view> time = ValueOf(argument, "--time-my="))
            {
                double value = 0.0;
                const std::from_chars_result parsed = std::from_chars(time->data(), time->data() + time->size(), value);

                if (parsed.ec != std::errc{} || parsed.ptr != time->data() + time->size())
                {
                    return std::unexpected(std::format("--time-my: '{}' is not a number\n{}", *time, k_Usage));
                }

                timeMy = value;
                continue;
            }

            return std::unexpected(std::format("unknown argument '{}'\n{}", argument, k_Usage));
        }

        if (!captureDir || !timeMy)
        {
            return std::unexpected(std::format("--capture and --time-my are both required\n{}", k_Usage));
        }

        return ViewOptions
        {
            .CaptureDir = *captureDir,
            .TimeMy = *timeMy,
            .FrameLimit = frameLimit,
            .Validation = validation,
            .ScreenshotFrame = screenshotFrame,
            .SkyCube = skyCube,
        };
    }
}
