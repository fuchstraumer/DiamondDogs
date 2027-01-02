#include "../include/LoomError.hpp" // what
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace loom
{

    namespace
    {

        struct CatalogEntry
        {
            loom::DiagnosticCode Code;
            std::string_view Name;
            loom::DiagnosticSeverity Severity;
            std::string_view Summary;
        };

        using enum loom::DiagnosticCode;
        constexpr loom::DiagnosticSeverity k_Error = loom::DiagnosticSeverity::Error;
        constexpr loom::DiagnosticSeverity k_Warning = loom::DiagnosticSeverity::Warning;

        // Sorted by code. The static_asserts below check the order, so a lookup can stop early.
        constexpr std::array k_Catalog
        {
            CatalogEntry{ LM101, "LM101", k_Error,
                              "A required field is Invalid." },
            CatalogEntry{ LM102, "LM102", k_Error,
                              "A key has two publishers." },
            CatalogEntry{ LM103, "LM103", k_Error,
                              "A key is used and never declared, imported, or published." },
            CatalogEntry{ LM104, "LM104", k_Error,
                              "An anchor is used and never declared." },
            CatalogEntry{ LM105, "LM105", k_Error,
                              "A pass does not have exactly one shader, or a Record pass does not have exactly one recorder." },
            CatalogEntry{ LM106, "LM106", k_Error,
                              "A pass does not have exactly one dispatch or draw statement." },
            CatalogEntry{ LM107, "LM107", k_Error,
                              "A key is declared with two kinds." },
            CatalogEntry{ LM108, "LM108", k_Error,
                              "A graph pin is set twice." },
            CatalogEntry{ LM109, "LM109", k_Error,
                              "A value is out of range." },
            CatalogEntry{ LM110, "LM110", k_Error,
                              "A pass has neither a dispatch nor a draw." },
            CatalogEntry{ LM111, "LM111", k_Error,
                              "A sequence is empty after the first pass or has an invalid pass count." },
            CatalogEntry{ LM112, "LM112", k_Error,
                              "A frame target is claimed by more than one output." },
            CatalogEntry{ LM113, "LM113", k_Error,
                              "A statement that may appear at most once appears twice (a depth target, raster state, index buffer, or one color or vertex slot)." },
            CatalogEntry{ LM114, "LM114", k_Error,
                              "A path list has no paths." },
            CatalogEntry{ LM115, "LM115", k_Error,
                              "No path of a path list is satisfied on this device. Each path reports its first missing capability." },
            CatalogEntry{ LM116, "LM116", k_Error,
                              "The paths of a path list expose different anchors." },
            CatalogEntry{ LM117, "LM117", k_Error,
                              "A view's parent is not an image row: a view of a view, or of a key that is not an image." },
            CatalogEntry{ LM118, "LM118", k_Error,
                              "A view states a mip range, a layer range or a format. Only a whole plane is supported." },
            CatalogEntry{ LM119, "LM119", loom::DiagnosticSeverity::Note,
                              "An explicit Bind names the key that BindByName finds for the same binding. The Bind can go." },
            CatalogEntry{ LM121, "LM121", k_Error,
                              "A member of a ping-pong or ring has history: HistoryDepth above 0, or a BindPrevious read. Use a history ring for frame-to-frame data." },
            CatalogEntry{ LM122, "LM122", k_Error,
                              "A Record pass has a RunIf predicate. Loom cannot put a callback's commands under a predicate: add the pass outside the predicated group scope." },
            CatalogEntry{ LM123, "LM123", k_Error,
                              "A draw's form does not fit its shaders: MeshShaders takes a DrawMeshTasks form and no vertex or index buffer, and Shaders takes the other forms." },
            CatalogEntry{ LM124, "LM124", k_Error,
                              "An AsyncCompute pass does graphics work: it is a Draw pass, or a Record pass with a target, a vertex or index buffer use, or a frame target. Give it QueueAffinity::Graphics." },
            CatalogEntry{ LM125, "LM125", k_Error,
                              "A key made with FromName has a name that is not Module.Name: it needs text on both sides of a '.'." },
            CatalogEntry{ LM126, "LM126", k_Error,
                              "A CpuAccess::Upload buffer has a HistoryDepth above 0 or a NoHistoryAction. The CPU writes it with Graph::Write, and it keeps its contents, so it has no history." },
            CatalogEntry{ LM127, "LM127", k_Error,
                              "An anchor is exposed between two passes of one parallel scope, which have no order. Expose it before the scope or after it." },
            CatalogEntry{ LM128, "LM128", k_Error,
                               "ReadsByHandle names an image that Tick can give another object: a history ring turns each frame, and an OfTarget image follows a resize. The handle that the app stored before Tick would then name the old object. Bind the image by name." },

            CatalogEntry{ LM201, "LM201", k_Error,
                              "Unknown module or entry point." },
            CatalogEntry{ LM202, "LM202", k_Error,
                               "The shader stage does not match the pass kind." },
            CatalogEntry{ LM203, "LM203", k_Error,
                               "No variant matches the pins." },
            CatalogEntry{ LM204, "LM204", k_Error,
                               "More than one variant matches the pins." },
            CatalogEntry{ LM205, "LM205", k_Warning,
                               "An axis is unpinned and no capability rule chooses it. The declared default is used." },
            CatalogEntry{ LM206, "LM206", k_Warning,
                               "A graph pin names an axis that no resolved module declares." },
            CatalogEntry{ LM207, "LM207", k_Error,
                               "Variants match the pins, but the device can run none of them." },

            CatalogEntry{ LM301, "LM301", k_Error,
                               "A Bind name is in no variant of the entry point." },
            CatalogEntry{ LM302, "LM302", k_Error,
                               "A binding of the selected variant has no Bind." },
            CatalogEntry{ LM303, "LM303", k_Error,
                               "A narrowing widens the reflected access." },
            CatalogEntry{ LM304, "LM304", k_Error,
                               "The resource kind does not match the binding." },
            CatalogEntry{ LM305, "LM305", k_Error,
                               "The Params struct does not fit the entry point constants." },
            CatalogEntry{ LM306, "LM306", k_Error,
                               "BindPrevious on a resource with HistoryDepth 0." },
            CatalogEntry{ LM307, "LM307", k_Error,
                               "A same-as binding and its root are bound to different keys in one pass." },
            CatalogEntry{ LM308, "LM308", k_Error,
                               "A path list produces a key that the chosen path does not write." },
            CatalogEntry{ LM309, "LM309", k_Error,
                               "A path writes a key from outside its list that the list does not produce. Declare it in the path, or add it to Produces." },
            CatalogEntry{ LM310, "LM310", k_Warning,
                               "A binding's tag string has a tag that Loom does not know. Loom reads SameAs:<root> and Access:ReadOnly|WriteOnly." },
            CatalogEntry{ LM311, "LM311", k_Error,
                               "A binding's tag string repeats a tag, or gives a bad value (Access takes ReadOnly or WriteOnly)." },
            CatalogEntry{ LM312, "LM312", k_Error,
                               "BindArray names a binding that is not a texture array of the same element count, or Bind names an array binding (use BindArray)." },
            CatalogEntry{ LM313, "LM313", k_Error,
                               "A uniform block has device addresses or descriptor handles, and plain data. Loom fills the block, and it has no value for the data: move the data to Params or to a group with no resources." },
            CatalogEntry{ LM314, "LM314", k_Error,
                               "A resource that is an entry point parameter has its device address or its descriptor handle in the push constants, which Loom does not fill yet. Move it to module scope or to a binding group." },
            CatalogEntry{ LM315, "LM315", k_Error,
                               "A Bind names a uniform block of device addresses or descriptor handles. Loom fills that block: bind each resource in it by its own name." },

            CatalogEntry{ LM401, "LM401", k_Error,
                               "A binding needs a byte size, an extent or a layer count that the resource does not have." },
            CatalogEntry{ LM402, "LM402", k_Error,
                               "A derived size, extent or layer count has no source. No binding states it." },
            CatalogEntry{ LM403, "LM403", k_Error,
                               "The format or the dimension does not fit a binding or a target." },

            CatalogEntry{ LM501, "LM501", k_Error,
                               "The passes make a cycle." },
            CatalogEntry{ LM502, "LM502", k_Error,
                               "A hazard has no ordering path between its passes. The passes of one parallel scope have no order, so they cannot share a resource that one of them writes." },
            CatalogEntry{ LM503, "LM503", k_Error,
                               "A read comes before any write in the frame, with no BindPrevious, no BindFrameStart and no initial data." },
            CatalogEntry{ LM504, "LM504", k_Warning,
                               "A write is never read." },
            CatalogEntry{ LM505, "LM505", k_Warning,
                               "A pass has no path to a root output." },
            CatalogEntry{ LM506, "LM506", k_Error,
                               "BindFrameStart reads a resource that has no contents at frame start: it needs an import, an upload, a writer that is not EveryFrame, or a NoHistoryAction (Clear or Skip), and not a Frame lifetime." },
            CatalogEntry{ LM507, "LM507", k_Error,
                               "A RunIf pass writes a resource with history. When the GPU skips the pass, the history ring still advances, and the copy for this frame keeps stale contents." },
            CatalogEntry{ LM508, "LM508", k_Error,
                               "A pass writes a CpuAccess::Upload buffer. Only Graph::Write writes it: each frame slot has its own object, so a GPU write would reach one of them." },

            CatalogEntry{ LM601, "LM601", k_Error,
                               "A device limit is exceeded." },
            CatalogEntry{ LM602, "LM602", k_Error,
                               "The attachments do not match the outputs of the fragment shader." },
            CatalogEntry{ LM603, "LM603", k_Error,
                               "A vertex shader has a vertex input, and Loom has no vertex format for it." },
            CatalogEntry{ LM604, "LM604", k_Error,
                               "A pass reads an image that it also writes as a target." },
            CatalogEntry{ LM605, "LM605", k_Error,
                               "A pass uses an image through a descriptor handle, and the descriptor table has no descriptor for that use. The table states ReadOnly for a sampled image and General for a storage image. Two uses of the image in one pass or in one level need another layout, or its format has depth and stencil. Order the two passes, or bind the image." },

            CatalogEntry{ LM701, "LM701", k_Error,
                               "A supplied future does not match its ImportDeclaration." },
            CatalogEntry{ LM702, "LM702", k_Error,
                               "A future failed. The passes that depend on it stop permanently." },
            CatalogEntry{ LM703, "LM703", k_Error,
                               "A params key was never set before the tick." },
            CatalogEntry{ LM704, "LM704", k_Error,
                               "Set was called with a type other than the key's type." },
            CatalogEntry{ LM705, "LM705", k_Error,
                               "A pipeline failed to compile. The passes that use it stop permanently." },
            CatalogEntry{ LM706, "LM706", k_Warning,
                               "Trigger or CancelTrigger names no compiled pass, AddIterated family, sequence or pass group. The call does nothing." },
            CatalogEntry{ LM707, "LM707", k_Warning,
                               "Trigger or CancelTrigger names a family, sequence or pass group that has no OnTrigger pass. The call does nothing." },
            CatalogEntry{ LM708, "LM708", k_Error,
                               "Write names no declared buffer with CpuAccess::Upload, or gives more bytes than the buffer has. The write is dropped." },
            CatalogEntry{ LM709, "LM709", k_Warning,
                               "The ResourceContext did not register the graph's timeline, so a plain DestroyResource does not wait for this graph. Give the destroy the graph's LastSubmit()." },
            CatalogEntry{ LM710, "LM710", k_Error,
                               "RealizeInputs::SoleQueue puts the whole graph on a compute queue, and this pass or frame target needs a graphics queue: a Draw pass, a render target, a vertex or index buffer use, or a frame target." },
            CatalogEntry{ LM711, "LM711", k_Error,
                               "A shader reads the descriptor table, and the ResourceContext has none: the device lacks a feature in rhi::bindless::k_RequiredFeatures, or the context was made without DescriptorTableEnabled. Use the spirv profile on this device." },
        };

        consteval bool CatalogIsSorted()
        {
            for (size_t i = 1; i < k_Catalog.size(); ++i)
            {
                if (k_Catalog[i - 1].Code >= k_Catalog[i].Code)
                {
                    return false;
                }

            }

            return true;
        }

        static_assert(CatalogIsSorted(), "k_Catalog must be sorted by code, with no duplicates");

        // Catches a copy-paste slip where the name and the code disagree.
        consteval bool CatalogNamesMatchCodes()
        {
            for (const CatalogEntry& entry : k_Catalog)
            {
                uint16_t value = static_cast<uint16_t>(entry.Code);

                bool nameMatches = entry.Name.size() == 5 && entry.Name[0] == 'L' && entry.Name[1] == 'M' &&
                    entry.Name[2] == static_cast<char>('0' + value / 100) &&
                    entry.Name[3] == static_cast<char>('0' + value / 10 % 10) &&
                    entry.Name[4] == static_cast<char>('0' + value % 10);

                if (!nameMatches)
                {
                    return false;
                }

            }

            return true;
        }

        static_assert(CatalogNamesMatchCodes(), "a k_Catalog entry's name does not match its code");

        const CatalogEntry* Find(DiagnosticCode code) noexcept
        {
            for (const CatalogEntry& entry : k_Catalog)
            {
                if (entry.Code == code)
                {
                    return &entry;
                }

                if (entry.Code > code)
                {
                    break;
                }

            }

            return nullptr;
        }

    }

    std::string_view ToString(DiagnosticCode code) noexcept
    {
        const CatalogEntry* entry = Find(code);
        return entry != nullptr ? entry->Name : "Invalid";
    }

    std::string_view ToString(DiagnosticStage stage) noexcept
    {
        switch (stage)
        {
        case DiagnosticStage::Invalid:
            return "Invalid";
        case DiagnosticStage::Freeze: 
            return "Freeze";
        case DiagnosticStage::Resolve:
            return "Resolve";
        case DiagnosticStage::Bind:   
            return "Bind";
        case DiagnosticStage::Size:   
            return "Size";
        case DiagnosticStage::Order:   
            return "Order";
        case DiagnosticStage::Layout:  
            return "Layout";
        case DiagnosticStage::Runtime:
            return "Runtime";
        }

        // No default above, so a new enumerator gets a switch warning. This line is for a value outside the enum.
        return "Invalid";
    }

    std::string_view ToString(DiagnosticSeverity severity) noexcept
    {
        switch (severity)
        {
        case DiagnosticSeverity::Invalid:
            return "Invalid";
        case DiagnosticSeverity::Note:
            return "Note";
        case DiagnosticSeverity::Warning:
            return "Warning";
        case DiagnosticSeverity::Error:
            return "Error";
        case DiagnosticSeverity::Fatal:
            return "Fatal";
        }

        return "Invalid";
    }

    std::string_view SummaryOf(DiagnosticCode code) noexcept
    {
        const CatalogEntry* entry = Find(code);
        return entry != nullptr ? entry->Summary : "Invalid";
    }

    DiagnosticSeverity DefaultSeverityOf(DiagnosticCode code) noexcept
    {
        const CatalogEntry* entry = Find(code);
        return entry != nullptr ? entry->Severity : DiagnosticSeverity::Invalid;
    }

}
