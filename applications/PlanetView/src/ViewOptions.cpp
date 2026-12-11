#include "ViewOptions.hpp"
#include <charconv>
#include <format>
#include <optional>

namespace planet_view
{
    namespace
    {
        constexpr std::string_view k_Usage =
            "usage: PlanetView --capture=<PlanetGen capture dir with raw_frames.json> --time-my=<simulation time in My>";

        [[nodiscard]] std::optional<std::string_view> ValueOf(std::string_view argument, std::string_view prefix)
        {
            if (!argument.starts_with(prefix))
            {
                return std::nullopt;
            }

            return argument.substr(prefix.size());
        }
    }

    std::expected<ViewOptions, std::string> ParseViewOptions(std::span<const std::string_view> arguments)
    {
        std::optional<std::filesystem::path> captureDir;
        std::optional<double> timeMy;

        for (const std::string_view argument : arguments)
        {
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

        return ViewOptions{ .CaptureDir = *captureDir, .TimeMy = *timeMy };
    }
}
