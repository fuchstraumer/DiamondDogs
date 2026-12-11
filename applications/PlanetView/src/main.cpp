#include "CaptureImport.hpp"
#include "ViewOptions.hpp"
#include <algorithm>
#include <cstdint>
#include <expected>
#include <iostream>
#include <print>
#include <string_view>
#include <vector>

// PlanetView, infrastructure stage: reads the options, picks the frame, imports the height field and prints a
// summary. Rendering comes when the core render passes move into modules (README.md).
int main(int argc, char** argv)
{
    const std::vector<std::string_view> arguments(argv + 1, argv + argc);
    const std::expected<planet_view::ViewOptions, std::string> options = planet_view::ParseViewOptions(arguments);

    if (!options)
    {
        std::cerr << options.error() << '\n';
        return 2;
    }

    const std::expected<planet_view::CaptureIndex, std::string> index = planet_view::ReadCaptureIndex(options->CaptureDir);

    if (!index)
    {
        std::cerr << index.error() << '\n';
        return 1;
    }

    if (!index->LawFromCapture)
    {
        std::println("note: raw_frames.json has no elevation law; using the continuum v1 law");
    }

    const std::expected<uint32_t, std::string> frame = planet_view::PickFrame(*index, options->TimeMy);

    if (!frame)
    {
        std::cerr << frame.error() << '\n';
        return 1;
    }

    std::println("frame {} of {}: t = {:.4f} My (asked {:.4f}), sea level {:.3f} km", *frame, index->Frames.size(),
                 index->Frames[*frame].TimeMy, options->TimeMy, index->Frames[*frame].SeaLevelKm);

    const std::expected<planet_view::HeightField, std::string> field = planet_view::ImportHeightField(*index, *frame);

    if (!field)
    {
        std::cerr << field.error() << '\n';
        return 1;
    }

    const auto [lowest, highest] = std::ranges::minmax_element(field->Elevation_m);
    const auto isLand = [](float elevation) { return elevation > 0.0f; };
    const size_t landCells = static_cast<size_t>(std::ranges::count_if(field->Elevation_m, isLand));
    double sum = 0.0;

    for (const float elevation : field->Elevation_m)
    {
        sum += elevation;
    }

    std::println("order {}: {} cells, elevation {:.1f} to {:.1f} m, mean {:.2f} m, land {:.2f}%", field->Order,
                 field->Elevation_m.size(), *lowest, *highest, sum / static_cast<double>(field->Elevation_m.size()),
                 100.0 * static_cast<double>(landCells) / static_cast<double>(field->Elevation_m.size()));
    return 0;
}
