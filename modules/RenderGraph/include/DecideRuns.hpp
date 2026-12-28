#pragma once
#ifndef DIAMOND_DOGS_LOOM_DECIDE_RUNS_HPP
#define DIAMOND_DOGS_LOOM_DECIDE_RUNS_HPP
#include "FramePlan.hpp"
#include "LoomKeys.hpp"
#include <cstdint>
#include <source_location>
#include <span>
#include <string>
#include <vector>

// DecideRuns.cpp: which passes run this Tick, and why the others skip (spec 5.1 step 3). Pure: the inputs are the
// compiled graph, the readiness the backend polled, and the pass controls.
namespace loom
{
    class CompiledGraph;
    class DiagnosticSink;

    // Decides each pass in run order: enabled, run policy, pipeline readiness, resource readiness, history, then
    // propagation (Q3g). Fills Decisions, Runs and Clears. `resources` has one entry per resource row, `pipelines` one
    // per pipeline (CompiledGraph::PipelineCount), `controls` one per pass, and `sync` one per copy (it tells whether
    // last frame's copy has contents). `frame_index` counts the submitted frames.
    void DecideRuns(const CompiledGraph& compiled,
                    std::span<const ResourceState> resources,
                    std::span<const PipelineReadiness> pipelines,
                    std::span<const PassControl> controls,
                    std::span<const ResourceSync> sync,
                    int64_t frame_index,
                    FramePlan& plan);

    // What the backend already knows from its polls, so that DecideRuns does not scan every row and pipeline again.
    // Each value must equal the scan: AllRecordable is true only when every entry of `resources` is Created or Complete,
    // and AllPipelinesReady only when every entry of `pipelines` is Ready.
    struct DecideHints
    {
        bool AllRecordable{ false };
        bool AllPipelinesReady{ false };
    };

    // As above, with the two scans replaced by `hints`
    void DecideRuns(const CompiledGraph& compiled,
                    std::span<const ResourceState> resources,
                    std::span<const PipelineReadiness> pipelines,
                    std::span<const PassControl> controls,
                    std::span<const ResourceSync> sync,
                    int64_t frame_index,
                    const DecideHints& hints,
                    FramePlan& plan);

    // After a submit: marks the passes that ran (Once, first run), clears their change and trigger flags, and carries
    // a change forward to each WhenInputsChange pass that did not run but whose input a running pass wrote.
    void CommitRuns(const CompiledGraph& compiled, const FramePlan& plan, std::span<PassControl> controls);

    // WhenInputsChange rule a: a row got a new object (Supply). Marks every pass that reads `row`.
    void MarkRowChanged(const CompiledGraph& compiled, int32_t row, std::span<PassControl> controls);
    // WhenInputsChange rule b: a params key got new bytes. `params` is an index into CompiledData::Params.
    void MarkParamsChanged(const CompiledGraph& compiled, int32_t params, std::span<PassControl> controls);

    // Graph::Trigger for every backend. Sets the trigger flag of the pass that `key` names, or of each OnTrigger pass in
    // the AddIterated family, sequence or pass group that it names. A pass key is looked up first. Returns false when
    // nothing fires, and reports against `where`: LM706 when the key names nothing in the compiled graph, LM707 when it
    // names a set with no OnTrigger pass. Each such key is reported once:
    // `reported` holds the hashes already reported, so a trigger in a loop does not fill the sink every frame.
    bool TriggerKey(const CompiledGraph& compiled, KeyRef key, std::span<PassControl> controls,
                    std::source_location where, DiagnosticSink& sink, std::vector<uint64_t>& reported);

    // Graph::CancelTrigger for every backend. Clears the flags that TriggerKey sets for the same key. Returns true when
    // at least one of them was set. Reports the same keys as TriggerKey, and shares `reported` with it.
    bool CancelTriggerKey(const CompiledGraph& compiled, KeyRef key, std::span<PassControl> controls,
                          std::source_location where, DiagnosticSink& sink, std::vector<uint64_t>& reported);

    // The last Tick's decisions as text: each pass in run order, "ran" or the skip reason and its cause.
    [[nodiscard]] std::string ExplainLastTick(const CompiledGraph& compiled, const FramePlan& plan);

}

#endif // !DIAMOND_DOGS_LOOM_DECIDE_RUNS_HPP
