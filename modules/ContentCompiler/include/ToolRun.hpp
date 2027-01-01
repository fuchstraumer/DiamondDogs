#pragma once
#ifndef DIAMOND_DOGS_CC_TOOL_RUN_HPP
#define DIAMOND_DOGS_CC_TOOL_RUN_HPP
#include "ExecutorTypes.hpp"
#include "async/Task.hpp"
#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace cc
{
    struct ToolInputFile
    {
        // A plain file name with no folder.
        std::string Name;
        // Valid until RunTool() ends. The bytes of an input artifact are.
        std::span<const std::byte> Bytes;
    };

    // The program works in an empty folder of its own that holds the input files. Pass file names in the arguments, and
    // no paths.
    struct ToolRun
    {
        std::vector<std::string> Arguments;
        std::vector<ToolInputFile> InputFiles;
        std::vector<std::string> OutputFiles;
    };

    struct ToolResult
    {
        // Succeeded, Failed or Stopped. A kind returns the last two as they are: RunTool() has reported the problem.
        KindStatus Status{ KindStatus::Invalid };
        // One for each of ToolRun::OutputFiles. Empty unless Status is Succeeded.
        std::vector<Artifact> Outputs;
        // At most foundation::process::k_MaxCapturedBytes. A longer text fails the run, or a kind could read half of it.
        std::string Stdout;
    };

    // Runs an outside program on a worker thread, for a kind that states ChildProcess. tool is the input from the slot
    // with the tag k_ToolPayload. An exit code other than 0 fails the run. Windows only.
    [[nodiscard]] foundation::Task<ToolResult> RunTool(Context& context, const Artifact& tool, ToolRun run);
}

#endif // !DIAMOND_DOGS_CC_TOOL_RUN_HPP
