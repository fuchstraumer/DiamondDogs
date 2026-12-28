#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SIM_RUN_RUNNER_HPP
#define DIAMOND_DOGS_PLANETGEN_SIM_RUN_RUNNER_HPP

#include "SphereTypes.hpp"
#include "process/ChildProcess.hpp"
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace planet::start_editor
{

struct SimFrameEntry
{
    std::filesystem::path Path;
    std::string Label;
};

struct SimCompletion
{
    int32_t ExitCode{ 0 };
    bool Terminated{ false };
    std::string LogText;
};

// Launches PlanetContinuumSphere as a background child process (no mutexes; atomic completion handoff)
// and discovers sheet_*.png frames in the capture directory as they land.
class SimRunRunner
{
public:
    SimRunRunner() = default;
    ~SimRunRunner();

    SimRunRunner(const SimRunRunner&) = delete;
    SimRunRunner& operator=(const SimRunRunner&) = delete;

    [[nodiscard]] bool Start(const std::filesystem::path& continuum_exe,
                             const std::filesystem::path& out_dir,
                             const continuum::sphere::RunOptions& options,
                             uint32_t sim_order,
                             double span_my,
                             std::string& out_error);
    void Stop();

    [[nodiscard]] bool IsRunning() const noexcept;
    [[nodiscard]] bool ConsumeCompletion(SimCompletion& out_completion);
    [[nodiscard]] bool PollFrames(std::vector<SimFrameEntry>& io_frames) const;
    [[nodiscard]] const std::filesystem::path& OutputDirectory() const noexcept;

    [[nodiscard]] static bool LoadPngRgba(const std::filesystem::path& png_path,
                                          std::vector<uint8_t>& out_rgba,
                                          int32_t& out_width,
                                          int32_t& out_height);

private:
    std::filesystem::path outDir;
    std::unique_ptr<foundation::process::ChildProcess> process;
    std::jthread waitThread;
    std::atomic<bool> running{ false };
    std::atomic<bool> completed{ false };
    SimCompletion completion{};
};

}

#endif // !DIAMOND_DOGS_PLANETGEN_SIM_RUN_RUNNER_HPP
