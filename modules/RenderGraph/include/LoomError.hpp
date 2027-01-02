#pragma once
#ifndef DIAMOND_DOGS_LOOM_ERROR_HPP
#define DIAMOND_DOGS_LOOM_ERROR_HPP
#include <cstdint>
#include <string_view>

namespace loom
{

    enum class DiagnosticStage : uint8_t
    {
        Invalid = 0,
        Freeze = 1,
        Resolve = 2,
        Bind = 3,
        Size = 4,
        Order = 5,
        Layout = 6,
        Runtime = 7
    };

    enum class DiagnosticSeverity : uint8_t
    {
        Invalid = 0,
        Note = 1,
        Warning = 2,
        Error = 3,
        Fatal = 4
    };

    // The hundreds digit of each value is its DiagnosticStage. StageOf depends on this.
    enum class DiagnosticCode : uint16_t
    {
        Invalid = 0,

        // Freeze
        LM101 = 101, // A required field is Invalid
        LM102 = 102, // A key has two publishers
        LM103 = 103, // A key is used and never published
        LM104 = 104, // An anchor is used and never declared
        LM105 = 105, // A pass does not have exactly one shader or recorder
        LM106 = 106, // A pass does not have exactly one dispatch or draw statement
        LM107 = 107, // A key is declared with two kinds
        LM108 = 108, // A graph pin is set twice
        LM109 = 109, // A value is out of range
        LM110 = 110, // A pass has neither a dispatch nor a draw statement
        LM111 = 111, // A sequence is empty
        LM112 = 112, // A frame target has two outputs
        LM113 = 113, // A statement that may appear at most once appears twice
        LM114 = 114, // A path list has no paths
        LM115 = 115, // No path of a path list is satisfied on this device
        LM116 = 116, // The paths of a path list expose different anchors
        LM117 = 117, // A view's parent is not an image row (a view of a view, or not an image)
        LM118 = 118, // A view states a range or a format that Loom does not support yet
        LM119 = 119, // Note: an explicit Bind names the key that BindByName would find for the same binding
        LM121 = 121, // A ring member has history, or a pass reads one with BindPrevious
        LM122 = 122, // A Record pass has a RunIf predicate (from a predicated group scope)
        LM123 = 123, // A draw's form does not fit its shaders (mesh and vertex), or a mesh draw has vertex or index buffers
        LM124 = 124, // An AsyncCompute pass does graphics work (a Draw pass, or a Record pass with a graphics use)
        LM125 = 125, // A key made with FromName has a name that is not Module.Name
        LM126 = 126, // A CpuAccess::Upload buffer has history or a NoHistoryAction
        LM127 = 127, // An anchor is exposed between two passes of one parallel scope
        LM128 = 128, // ReadsByHandle names an image that Tick can give another object (a history ring, an OfTarget image)

        // Resolve
        LM201 = 201, // Unknown module or entry point
        LM202 = 202, // Shader stage does not match the pass kind
        LM203 = 203, // No variant matches
        LM204 = 204, // More than one variant matches
        LM205 = 205, // An axis is unpinned, and the declared default is used
        LM206 = 206, // A graph pin names an axis that no resolved module declares
        LM207 = 207, // Variants match the pins, but the device can run none of them

        // Bind
        LM301 = 301, // A Bind name is in no variant of the entry point
        LM302 = 302, // A binding of the selected variant has no Bind
        LM303 = 303, // A narrowing widens the reflected access
        LM304 = 304, // Resource kind does not match the binding
        LM305 = 305, // The Params struct does not fit the entry point constants
        LM306 = 306, // BindPrevious on a resource with HistoryDepth 0 (Freeze reports it)
        LM307 = 307, // A same-as binding and its root are bound to different keys in one pass
        LM308 = 308, // A path list produces a key that the chosen path does not write
        LM309 = 309, // A path writes a key from outside the list that the list does not produce
        LM310 = 310, // A binding's tag string has a tag name Loom does not know (a warning)
        LM311 = 311, // A binding's tag string repeats a tag, or gives a bad value
        LM312 = 312, // BindArray and the binding's array count differ, or a Bind names an array binding
        LM313 = 313, // A uniform block has device addresses or descriptor handles, and plain data
        LM314 = 314, // A device address or a descriptor handle is in the push constants
        LM315 = 315, // A Bind names a block of device addresses or descriptor handles

        // Size
        LM401 = 401, // A binding needs a byte size that the resource does not have
        LM402 = 402, // A derived size, extent or layer count has no source
        LM403 = 403, // The format does not fit the binding

        // Order
        LM501 = 501, // A cycle
        LM502 = 502, // A hazard with no ordering path
        LM503 = 503, // A read before any write in the frame
        LM504 = 504, // Dead write
        LM505 = 505, // Orphan pass
        LM506 = 506, // A BindFrameStart read of a resource with no contents at frame start
        LM507 = 507, // A RunIf pass writes a resource with history
        LM508 = 508, // A pass writes a CpuAccess::Upload buffer

        // Layout
        LM601 = 601, // A device limit is exceeded
        LM602 = 602, // Color targets do not match the attachments
        LM603 = 603, // Vertex input semantic not found
        LM604 = 604, // A pass reads an image that it also writes as a target
        LM605 = 605, // The descriptor table has no descriptor for a pass's use of an image through a handle

        // Runtime
        LM701 = 701, // A supplied future does not match its ImportDeclaration
        LM702 = 702, // A future failed
        LM703 = 703, // A params key was never set before the tick
        LM704 = 704, // Set with a type other than the key's
        LM705 = 705, // A pipeline failed to compile
        LM706 = 706, // Warning: Trigger or CancelTrigger names no compiled pass, family, sequence or group
        LM707 = 707, // Warning: Trigger or CancelTrigger names a family, sequence or group with no OnTrigger pass
        LM708 = 708, // Write names no CpuAccess::Upload buffer, or gives more bytes than the buffer has
        LM709 = 709, // Warning: the ResourceContext did not register the graph's timeline
        LM710 = 710, // RealizeInputs::SoleQueue is set, and the graph needs a graphics queue
        LM711 = 711, // A shader reads the descriptor table, and the ResourceContext has none
    };

    [[nodiscard]] constexpr DiagnosticStage StageOf(DiagnosticCode code) noexcept
    {
        return static_cast<DiagnosticStage>(static_cast<uint16_t>(code) / 100u);
    }

    static_assert(StageOf(DiagnosticCode::Invalid) == DiagnosticStage::Invalid);
    static_assert(StageOf(DiagnosticCode::LM101) == DiagnosticStage::Freeze);
    static_assert(StageOf(DiagnosticCode::LM501) == DiagnosticStage::Order);
    static_assert(StageOf(DiagnosticCode::LM704) == DiagnosticStage::Runtime);

    // "LM101", "Freeze", "Error". Each returns "Invalid" for a value outside its enum.
    [[nodiscard]] std::string_view ToString(DiagnosticCode code) noexcept;
    [[nodiscard]] std::string_view ToString(DiagnosticStage stage) noexcept;
    [[nodiscard]] std::string_view ToString(DiagnosticSeverity severity) noexcept;

    // The catalog's one-line meaning of a code, for a sink to print after the code.
    [[nodiscard]] std::string_view SummaryOf(DiagnosticCode code) noexcept;

    // The catalog severity. A caller can raise it (strict mode makes a warning an error).
    [[nodiscard]] DiagnosticSeverity DefaultSeverityOf(DiagnosticCode code) noexcept;

}

#endif // !DIAMOND_DOGS_LOOM_ERROR_HPP
