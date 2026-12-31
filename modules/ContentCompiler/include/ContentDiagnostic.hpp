#pragma once
#ifndef DIAMOND_DOGS_CC_CONTENT_DIAGNOSTIC_HPP
#define DIAMOND_DOGS_CC_CONTENT_DIAGNOSTIC_HPP
#include <cstdint>
#include <string>
#include <vector>

namespace cc
{
    enum class Severity : uint8_t
    {
        Invalid = 0,
        Note,
        Warning,
        Error,
    };

    enum class DiagnosticCode : uint16_t
    {
        Invalid = 0,
        UnknownKind,
        ParamsTypeMismatch,
        NaNParameter,
        CycleDetected,
        UnknownSlot,
        MissingRequiredSlot,
        SlotKindMismatch,
        DuplicateKindName,
        DanglingEdge,
        KeyCollision,
        SlotAlreadyConnected,
        UnknownOutput,
        MalformedGraphFile,
        UnsupportedGraphFile,
        DuplicateNodeName,
        UnknownNodeName,
        InvalidParams,
        SourceFileNotReadable,
        GpuProgramRefused,
        GpuGraphShapeChanged,
        // GPU pass skipped permanently during GpuBatch::Tick after GpuRun already recorded it.
        GpuPassFailed,
        StoreProblem,
        // The kind states more RAM than the machine has.
        NotEnoughRam,
        SlotPayloadMismatch,
        GraphNotSaved,
        // The input of a kind is not an asset, or not an asset that the kind can read.
        AssetNotReadable,
        // A file of an outside program cannot be opened, or the executor does not know the tool.
        ToolNotReadable,
        // The tool did not start, reported an error, or did not write an output file.
        ToolFailed,
        ToolCrashed,
        ToolTimedOut,
        // The tools of the kind crashed too often, so its rows fail without a start.
        KindBroken,
    };

    struct Diagnostic
    {
        Severity Level{ Severity::Invalid };
        DiagnosticCode Code{ DiagnosticCode::Invalid };
        // Authored node indices (one node, or every node on a cycle).
        std::vector<uint32_t> Nodes;
        // Populated for NaNParameter, InvalidParams and AssetNotReadable only.
        std::string FieldPath;
        std::string Message;
    };
}

#endif // !DIAMOND_DOGS_CC_CONTENT_DIAGNOSTIC_HPP
