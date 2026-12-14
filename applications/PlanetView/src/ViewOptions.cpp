#include "ViewOptions.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <optional>

namespace planet_view
{
    namespace
    {
        constexpr std::string_view k_Usage =
            "usage: PlanetView --capture=<PlanetGen capture dir with raw_frames.json> --time-my=<simulation time in My> "
            "[--frames=N] [--validation=off] [--screenshot-frame=N] [--sky=<BC6H cube map .ktx from megapack cube>] "
            "[--camera=<lat>,<lon>,<distance km>,<heading>,<tilt> (degrees)] [--gpu-timings] "
            "[--overlay=rivers|basins|depressions] [--sun=<lat>,<lon>] [--exposure=<EV>]";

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

        [[nodiscard]] std::optional<double> Number(std::string_view text)
        {
            double value = 0.0;
            const std::from_chars_result parsed = std::from_chars(text.data(), text.data() + text.size(), value);

            if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
            {
                return std::nullopt;
            }

            return value;
        }

        // Five comma-separated numbers: latitude, longitude, distance (km), heading, tilt
        [[nodiscard]] std::expected<CameraPose, std::string> ParsePose(std::string_view text)
        {
            std::array<double, 5> values{};
            std::size_t count = 0;

            while (true)
            {
                const std::size_t comma = text.find(',');
                const std::string_view field = text.substr(0, comma);
                const std::optional<double> value = Number(field);

                if (!value || count == values.size())
                {
                    return std::unexpected(std::string("needs five numbers: lat,lon,distance_km,heading,tilt"));
                }

                values[count] = *value;
                ++count;

                if (comma == std::string_view::npos)
                {
                    break;
                }

                text.remove_prefix(comma + 1);
            }

            if (count != values.size())
            {
                return std::unexpected(std::string("needs five numbers: lat,lon,distance_km,heading,tilt"));
            }

            if (std::abs(values[0]) > 90.0)
            {
                return std::unexpected(std::string("latitude must be in [-90, 90]"));
            }

            if (!(values[2] > 0.0))
            {
                return std::unexpected(std::string("distance must be above 0 km"));
            }

            return CameraPose
            {
                .LatitudeDeg = values[0],
                .LongitudeDeg = values[1],
                .DistanceKm = values[2],
                .HeadingDeg = values[3],
                .TiltDeg = values[4],
            };
        }
    }

    std::expected<ViewOptions, std::string> ParseViewOptions(std::span<const std::string_view> arguments)
    {
        std::optional<std::filesystem::path> captureDir;
        std::optional<double> timeMy;
        int32_t frameLimit = 0;
        bool validation = true;
        bool gpuTimings = false;
        std::optional<int32_t> screenshotFrame;
        std::optional<std::filesystem::path> skyCube;
        std::optional<CameraPose> camera;
        uint32_t overlay = 0u;
        std::optional<std::array<double, 2>> sun;
        std::optional<double> exposure;

        for (const std::string_view argument : arguments)
        {
            if (argument == "--validation=off")
            {
                validation = false;
                continue;
            }

            if (argument == "--gpu-timings")
            {
                gpuTimings = true;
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

            if (const std::optional<std::string_view> pose = ValueOf(argument, "--camera="))
            {
                const std::expected<CameraPose, std::string> parsed = ParsePose(*pose);

                if (!parsed)
                {
                    return std::unexpected(std::format("--camera: '{}': {}\n{}", *pose, parsed.error(), k_Usage));
                }

                camera = *parsed;
                continue;
            }

            if (const std::optional<std::string_view> point = ValueOf(argument, "--sun="))
            {
                const size_t comma = point->find(',');
                const std::optional<double> latitude = Number(point->substr(0, comma));
                const std::optional<double> longitude =
                    (comma == std::string_view::npos) ? std::nullopt : Number(point->substr(comma + 1));

                if (!latitude || !longitude || std::abs(*latitude) > 90.0)
                {
                    return std::unexpected(std::format("--sun: '{}' is not <lat>,<lon> in degrees\n{}", *point, k_Usage));
                }

                sun = std::array<double, 2>{ *latitude, *longitude };
                continue;
            }

            if (const std::optional<std::string_view> ev = ValueOf(argument, "--exposure="))
            {
                exposure = Number(*ev);

                if (!exposure)
                {
                    return std::unexpected(std::format("--exposure: '{}' is not a number\n{}", *ev, k_Usage));
                }

                continue;
            }

            if (const std::optional<std::string_view> name = ValueOf(argument, "--overlay="))
            {
                constexpr std::array<std::string_view, 4> k_Overlays{ "none", "rivers", "basins", "depressions" };
                const auto found = std::ranges::find(k_Overlays, *name);

                if (found == k_Overlays.end())
                {
                    return std::unexpected(std::format("--overlay: '{}' is not rivers, basins or depressions\n{}", *name, k_Usage));
                }

                overlay = static_cast<uint32_t>(found - k_Overlays.begin());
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
            .Camera = camera,
            .GpuTimings = gpuTimings,
            .Overlay = overlay,
            .Sun = sun,
            .ExposureEv = exposure,
        };
    }
}
