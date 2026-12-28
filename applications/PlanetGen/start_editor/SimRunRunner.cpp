#include "SimRunRunner.hpp"
#include "SphereOptions.hpp"
#include "SphereTypes.hpp"
#include "process/ChildProcess.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#define STBI_NO_SIMD
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

namespace planet::start_editor
{
namespace
{
    std::vector<std::string> BuildContinuumArguments(const continuum::sphere::RunOptions& options,
                                                     const std::filesystem::path& out_dir,
                                                     uint32_t sim_order,
                                                     double span_my);
    std::string FormatFrameLabel(const std::filesystem::path& file_path);
}

SimRunRunner::~SimRunRunner()
{
    Stop();
}

bool SimRunRunner::Start(const std::filesystem::path& continuum_exe,
                         const std::filesystem::path& out_dir,
                         const continuum::sphere::RunOptions& options,
                         uint32_t sim_order,
                         double span_my,
                         std::string& out_error)
{
    Stop();

    if (!std::filesystem::exists(continuum_exe))
    {
        out_error = std::format("PlanetContinuumSphere not found at {}", continuum_exe.string());
        return false;
    }

    std::error_code fsErr;
    std::filesystem::create_directories(out_dir, fsErr);

    if (fsErr)
    {
        out_error = std::format("Failed to create output directory {}: {}", out_dir.string(), fsErr.message());
        return false;
    }

    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(out_dir, fsErr))
    {
        const std::string name = entry.path().filename().string();

        if (name.starts_with("sheet_") && name.ends_with(".png"))
        {
            std::filesystem::remove(entry.path(), fsErr);
        }
    }

    const foundation::process::ChildProcessDescription desc
    {
        .Program = continuum_exe,
        .Arguments = BuildContinuumArguments(options, out_dir, sim_order, span_my),
        .WorkingDirectory = {},
        .Stdin = foundation::process::StdinMode::Empty,
        .Stdout = foundation::process::OutputMode::Capture,
        .Stderr = foundation::process::OutputMode::Capture,
    };

    std::expected<foundation::process::ChildProcess, foundation::process::ProcessResult> started =
        foundation::process::ChildProcess::Start(desc);

    if (!started.has_value())
    {
        out_error = std::format("Failed to launch PlanetContinuumSphere: {}",
                                foundation::process::ToString(started.error()));
        return false;
    }

    this->outDir = out_dir;
    this->process = std::make_unique<foundation::process::ChildProcess>(std::move(*started));
    this->completion = SimCompletion{};
    this->completed.store(false, std::memory_order_relaxed);
    this->running.store(true, std::memory_order_release);

    foundation::process::ChildProcess* childPtr = this->process.get();
    const auto waitBody = [this, childPtr]()
    {
        std::expected<foundation::process::ChildExit, foundation::process::ProcessResult> result = childPtr->Wait();

        if (result.has_value())
        {
            completion.ExitCode = result->ExitCode;
            completion.Terminated = result->Terminated;
            completion.LogText = result->Stdout.Bytes;

            if (!result->Stderr.Bytes.empty())
            {
                if (!completion.LogText.empty())
                {
                    completion.LogText += "\n";
                }

                completion.LogText += result->Stderr.Bytes;
            }
        }
        else
        {
            completion.ExitCode = -1;
            completion.Terminated = true;
            completion.LogText = std::string(foundation::process::ToString(result.error()));
        }

        running.store(false, std::memory_order_release);
        completed.store(true, std::memory_order_release);
    };

    waitThread = std::jthread(waitBody);
    return true;
}

void SimRunRunner::Stop()
{
    if (process != nullptr && running.load(std::memory_order_acquire))
    {
        process->Terminate();
    }

    if (waitThread.joinable())
    {
        waitThread.join();
    }

    process.reset();
    running.store(false, std::memory_order_relaxed);
}

bool SimRunRunner::IsRunning() const noexcept
{
    return running.load(std::memory_order_acquire);
}

bool SimRunRunner::ConsumeCompletion(SimCompletion& out_completion)
{
    if (!completed.exchange(false, std::memory_order_acq_rel))
    {
        return false;
    }

    if (waitThread.joinable())
    {
        waitThread.join();
    }

    process.reset();
    out_completion = std::move(completion);
    completion = SimCompletion{};
    return true;
}

bool SimRunRunner::PollFrames(std::vector<SimFrameEntry>& io_frames) const
{
    if (outDir.empty())
    {
        return false;
    }

    std::error_code fsErr;

    if (!std::filesystem::exists(outDir, fsErr))
    {
        return false;
    }

    std::vector<SimFrameEntry> found;

    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(outDir, fsErr))
    {
        if (!entry.is_regular_file(fsErr))
        {
            continue;
        }

        const std::string name = entry.path().filename().string();

        if (!name.starts_with("sheet_") || !name.ends_with(".png"))
        {
            continue;
        }

        const uintmax_t size = entry.file_size(fsErr);

        if (fsErr || size < 1024u)
        {
            continue;
        }

        found.push_back(SimFrameEntry
        {
            .Path = entry.path(),
            .Label = FormatFrameLabel(entry.path()),
        });
    }

    const auto byName = [](const SimFrameEntry& a, const SimFrameEntry& b)
    {
        return a.Path.filename() < b.Path.filename();
    };
    std::ranges::sort(found, byName);

    if (found.size() == io_frames.size())
    {
        return false;
    }

    io_frames = std::move(found);
    return true;
}

const std::filesystem::path& SimRunRunner::OutputDirectory() const noexcept
{
    return outDir;
}

bool SimRunRunner::LoadPngRgba(const std::filesystem::path& png_path,
                               std::vector<uint8_t>& out_rgba,
                               int32_t& out_width,
                               int32_t& out_height)
{
    int width = 0;
    int height = 0;
    int channels = 0;
    const std::string pathStr = png_path.string();
    unsigned char* pixels = stbi_load(pathStr.c_str(), &width, &height, &channels, 4);

    if (pixels == nullptr || width <= 0 || height <= 0)
    {
        return false;
    }

    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    out_rgba.resize(bytes);
    std::memcpy(out_rgba.data(), pixels, bytes);
    stbi_image_free(pixels);
    out_width = width;
    out_height = height;
    return true;
}

namespace
{
    std::vector<std::string> BuildContinuumArguments(const continuum::sphere::RunOptions& options,
                                                     const std::filesystem::path& out_dir,
                                                     uint32_t sim_order,
                                                     double span_my)
    {
        const continuum::sphere::ContinentShapeSpec& s = options.ContinentShape;
        const continuum::sphere::TraitFieldSpec& t = options.TraitField;
        const continuum::sphere::DriveShapeSpec& d = options.DriveShape;

        // Shortest exact IEEE-754 round-trip formatting ("{}") keeps editor launches bit-identical to CLI defaults.
        return std::vector<std::string>
        {
            std::format("--order={}", sim_order),
            std::format("--span-my={}", span_my),
            "--capture-every-my=5",
            "--validation=none",
            std::format("--out-dir={}", out_dir.string()),
            std::format("--seed={}", options.Seed),
            std::format("--land-fraction={}", options.LandFraction),
            std::format("--water-oceans={}", options.World.WaterEarthOceans),
            std::format("--terrane-count={}", options.TerraneCount),
            std::format("--trait-span={}", options.TraitLog2Span),
            std::format("--start-macro-freq={}", s.MacroFreq),
            std::format("--start-warp-amp={}", s.WarpAmp),
            std::format("--start-warp-freq={}", s.WarpFreq),
            std::format("--start-macro-weight={}", s.MacroWeight),
            std::format("--start-detail-freq={}", s.DetailFreq),
            std::format("--start-noise-gain={}", s.NoiseGain),
            std::format("--start-coast-ramp-km={}", s.CoastRampKm),
            std::format("--start-thick-spread-km={}", s.CratonThickSpreadKm),
            std::format("--start-craton-outline={}", s.CratonOutlineMix),
            std::format("--start-craton-isolation={}", s.CratonIsolation),
            std::format("--voronoi-cratons={}", t.VoronoiCount),
            std::format("--voronoi-belt-km={}", t.VoronoiBeltKm),
            std::format("--voronoi-belt-share={}", t.VoronoiBeltShare),
            std::format("--voronoi-belt-spread={}", t.VoronoiBeltSpread),
            std::format("--voronoi-mobile-share={}", t.VoronoiMobileShare),
            std::format("--voronoi-belt-trait={}", t.BeltTrait),
            std::format("--drive-cells={}", d.CellCount),
            std::format("--drive-wave-my={}", d.WaveMy),
            std::format("--drive-wave-blend={}", d.WaveBlend),
            std::format("--drive-speed={}", d.SpeedScale),
            std::format("--drive-hotspots={}", d.HotspotCount),
            std::format("--hotspot-scale={}", options.HotspotScale),
            std::format("--hotspot-frequency={}", d.HotspotFrequency),
            std::format("--drive-lips={}", d.LipPerWave),
        };
    }

    std::string FormatFrameLabel(const std::filesystem::path& file_path)
    {
        const std::string stem = file_path.stem().string();
        const size_t lastUnderscore = stem.rfind('_');

        if (lastUnderscore != std::string::npos && lastUnderscore + 1u < stem.size())
        {
            return stem.substr(lastUnderscore + 1u);
        }

        return stem;
    }
}

}
