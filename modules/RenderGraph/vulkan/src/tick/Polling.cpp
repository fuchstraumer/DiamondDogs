#include "tick/Polling.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "FramePlan.hpp"
#include "GraphImpl.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomFormats.hpp"
#include "Records.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "ShaderLibraryTypes.hpp"
#include "bind/BoundGraph.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include "size/SizedGraph.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>
#include <utility>

namespace loom
{

namespace
{

    // What LM701 reports: the first field of the supplied object that breaks the import's promise. An empty
    // FieldName means the object keeps the promise.
    struct ImportMismatch
    {
        std::string_view FieldName;
        DiagnosticValueKind Kind{ DiagnosticValueKind::None };
        std::string_view ExpectedText;
        std::string_view ActualText;
        int64_t Expected{ 0 };
        int64_t Actual{ 0 };
    };

    // Q4: a Created future whose transfer is not submitted yet has nothing a submit may wait on, so it is Pending.
    ResourceReadiness ReadinessOf(const rhi::ResourceFuture<GraphicsResource>& future);

    // A history ring is as ready as its least ready copy: Failed, then Pending, then Created, then Complete.
    ResourceReadiness ReadinessOfRow(const GraphImpl& graph, int32_t row);

    // A host-written row: Complete once every slot's object is mapped and the app wrote the row, else Pending or Failed.
    // Asks for the mapping of each object that exists.
    ResourceReadiness ReadinessOfHostRow(GraphImpl& graph, int32_t host_row);

    // The usages of a view's slots: storage for a storage image, sampled for a sampled one. RhiResources needs the
    // usages that the plane format supports, not the parent's: an NV12 image also has video usages.
    ImageUsageBits ViewUsageOf(const CompiledData& data, int32_t view);

    // The view's object for the parent's current object. An old view goes to Retired, which destroys it after the
    // last submit. The supplier may already have destroyed the old image, which retires its views; the destroy then
    // reports StaleResource, which is fine.
    void MakeView(GraphImpl& graph, int32_t view);

    // Makes each view of `row` for its current epoch, and gives the row's readiness with them: Pending while a view is
    // being made, Failed when one cannot be.
    ResourceReadiness ReadinessWithViews(GraphImpl& graph, int32_t row, ResourceReadiness readiness);

    void ReportRow(GraphImpl& graph, DiagnosticCode code, int32_t row);

    // LM705 for a pipeline the compile thread could not make, against the pass whose slots gave its layout
    void ReportPipeline(GraphImpl& graph, int32_t pipeline);

    ImportMismatch KindMismatchOf(std::string_view expected);

    ImportMismatch IntegerMismatch(std::string_view field_name, int64_t expected, int64_t actual);

    // A buffer: at least ByteSize bytes. An unknown size promises nothing.
    ImportMismatch CheckBufferImport(const CompiledData& data,
                                     int32_t row,
                                     const ResourceDescription& description);

    // An image: its format and layer count; for an Exact expectation, its extent and mip count too.
    ImportMismatch CheckImageImport(const CompiledData& data,
                                    int32_t row,
                                    const ResourceDescription& description);

    ImportMismatch CheckImport(const CompiledData& data,
                               int32_t row,
                               const ResourceDescription& description);

    // A pass reads the buffer through its device address, and the buffer has none (it has no storage usage)
    ImportMismatch MissingAddress();

    ImportMismatch MissingTableSlot();

    void ReportMismatch(GraphImpl& graph, int32_t row, const ImportMismatch& mismatch);

}

// Spec 5.1 step 2. LM701 and LM702 are reported once per epoch.
void PollRows(GraphImpl& graph)
{
    // If nothing has changed since the last tick and poll, don't scan each row again!
    if (graph.AllRowsSettled)
    {
        return;
    }

    uint32_t createdCount{ 0u };
    uint32_t settledCount{ 0u };
    uint32_t completeCount{ 0u };

    for (int32_t row = 0; std::cmp_less(row,graph.Rows.size()); ++row)
    {
        RowRuntime& runtime = graph.Rows[row];
        ResourceState& state = graph.States[row];

        if (state.Readiness == ResourceReadiness::Complete ||
            state.Readiness == ResourceReadiness::Failed)
        {
            ++settledCount;
            completeCount += state.Readiness == ResourceReadiness::Complete ? 1u : 0u;
            continue;
        }

        const bool wasRecordable = state.Readiness == ResourceReadiness::Created;
        const int32_t hostRow = graph.Host.IndexOf(row);
        state.Readiness = hostRow >= 0 ? ReadinessOfHostRow(graph, hostRow) : ReadinessOfRow(graph, row);

        const bool exists = state.Readiness == ResourceReadiness::Created ||
                            state.Readiness == ResourceReadiness::Complete;

        // a supplied object must keep its import's promise
        if (exists && !runtime.ImportChecked && !runtime.Owned && !runtime.KindMismatch)
        {
            ImportMismatch mismatch = CheckImport(graph.Compiled.Data(), row, runtime.Future.Description());

            if (mismatch.FieldName.empty() && graph.AddressedRows[row] != 0u && runtime.Future.Get().DeviceAddress == 0u)
            {
                // a dispatch to address 0 is a GPU fault. The graph's own storage buffers always have an address
                mismatch = MissingAddress();
            }

            if (mismatch.FieldName.empty() && graph.HandledRows[row] != 0u && runtime.Future.Get().ViewSlot == 0u)
            {
                // the pass would read the checkerboard of the descriptor table
                mismatch = MissingTableSlot();
            }

            runtime.ImportChecked = true;
            runtime.KindMismatch = !mismatch.FieldName.empty();

            if (runtime.KindMismatch)
            {
                ReportMismatch(graph, row, mismatch);
                runtime.Reported = state.Epoch;
            }
        }

        if (runtime.KindMismatch)
        {
            state.Readiness = ResourceReadiness::Failed;
        }

        // the row's passes wait for the views of its current object, too
        if (exists && !runtime.KindMismatch)
        {
            state.Readiness = ReadinessWithViews(graph, row, state.Readiness);
        }

        // a BindArray element that becomes recordable replaces the filler: WriteDescriptors must look again
        const bool recordable = state.Readiness == ResourceReadiness::Created || state.Readiness == ResourceReadiness::Complete;

        if (recordable && !wasRecordable)
        {
            ++graph.SupplyGeneration;
        }

        if (state.Readiness == ResourceReadiness::Failed && runtime.Reported != state.Epoch)
        {
            ReportRow(graph, DiagnosticCode::LM702, row);
            runtime.Reported = state.Epoch;
        }

        if (state.Readiness == ResourceReadiness::Created)
        {
            ++createdCount;
        }
        else if (state.Readiness == ResourceReadiness::Complete ||
                 state.Readiness == ResourceReadiness::Failed)
        {
            ++settledCount;
            completeCount += state.Readiness == ResourceReadiness::Complete ? 1u : 0u;
        }
    }

    graph.CreatedRowCount = createdCount;
    graph.AllRowsSettled = std::cmp_equal(settledCount, graph.Rows.size());
    // the frame-target rows after Rows are always Created (Realize)
    graph.AllRowsRecordable = std::cmp_equal(createdCount + completeCount, graph.Rows.size());
}

// The compile thread's results (round 2 Q6): one acquire load per pipeline, until every pipeline has settled. The
// Tick thread reports LM705, once per failed pipeline, because the sink is not thread-safe.
void PollPipelines(GraphImpl& graph)
{
    if (graph.AllPipelinesSettled)
    {
        return;
    }

    bool settled = true;
    bool ready = true;

    for (size_t pipeline = 0u; pipeline < graph.PipelineStates.size(); ++pipeline)
    {
        const PipelineReadiness state = graph.PipelineAtomics[pipeline].load(std::memory_order_acquire);
        graph.PipelineStates[pipeline] = state;
        ready = ready && state == PipelineReadiness::Ready;

        if (state == PipelineReadiness::Pending)
        {
            settled = false;
            continue;
        }

        if (state == PipelineReadiness::Failed && graph.PipelineReported[pipeline] == 0u)
        {
            ReportPipeline(graph, static_cast<int32_t>(pipeline));
            graph.PipelineReported[pipeline] = 1u;
        }
    }

    graph.AllPipelinesSettled = settled;
    graph.AllPipelinesReady = ready;
}

void PollTimelineRegistration(GraphImpl& graph)
{
    if (graph.RegistrationReported || graph.TimelineRegistration.State() != rhi::FutureState::Failed)
    {
        return;
    }

    const rhi::ResourceError error = graph.TimelineRegistration.Error();

    const Diagnostic diag
    {
        .Code = DiagnosticCode::LM709,
        .Severity = DefaultSeverityOf(DiagnosticCode::LM709),
        .Actual = DiagnosticValue
        {
            .FieldName = "Result",
            .Kind = DiagnosticValueKind::Text,
            .Text = rhi::ToString(error),
            .Integer = static_cast<int64_t>(error),
            .Real = 0.0,
        },
    };

    graph.Sink.Report(diag);
    graph.RegistrationReported = true;
}

namespace
{

    ResourceReadiness ReadinessOf(const rhi::ResourceFuture<GraphicsResource>& future)
    {
        switch (future.State())
        {
        case rhi::FutureState::Created:
        {
            const rhi::GpuWait completion = future.Completion();
            const bool unsubmitted = completion.Value != 0u && !completion.Submitted;
            return unsubmitted ? ResourceReadiness::Pending : ResourceReadiness::Created;
        }
        case rhi::FutureState::Complete:
            return ResourceReadiness::Complete;
        case rhi::FutureState::Failed:
            return ResourceReadiness::Failed;
        case rhi::FutureState::Pending:
            [[fallthrough]];
        case rhi::FutureState::Invalid:
            break;
        }

        return ResourceReadiness::Pending;
    }

    ResourceReadiness ReadinessOfRow(const GraphImpl& graph, int32_t row)
    {
        const CompiledData& data = graph.Compiled.Data();
        ResourceReadiness readiness = ReadinessOf(graph.Rows[row].Future);

        for (int32_t extra = 1; extra < data.CopyCounts[row]; ++extra)
        {
            const ResourceReadiness copy = ReadinessOf(FutureOfCopy(graph, data.ExtraCopyBase[row] + extra - 1));
            const bool worse = copy == ResourceReadiness::Failed ||
                            (readiness != ResourceReadiness::Failed && static_cast<uint8_t>(copy) < static_cast<uint8_t>(readiness));

            if (worse)
            {
                readiness = copy;
            }
        }

        return readiness;
    }

    ResourceReadiness ReadinessOfHostRow(GraphImpl& graph, int32_t host_row)
    {
        const size_t slotCount = graph.FrameSlots.size();
        const size_t first = static_cast<size_t>(host_row) * slotCount;
        bool mapped = true;

        for (size_t index = first; index < first + slotCount; ++index)
        {
            HostCopy& copy = graph.HostCopies[index];
            const ResourceReadiness made = ReadinessOf(copy.Future);

            if (made == ResourceReadiness::Failed || copy.Mapped.State() == rhi::FutureState::Failed)
            {
                return ResourceReadiness::Failed;
            }

            if (made == ResourceReadiness::Complete && copy.Mapped.State() == rhi::FutureState::Invalid)
            {
                copy.Mapped = graph.Resources.MapBuffer(copy.Future.Get(), graph.Host.ByteSizeOf(host_row), 0u);
            }

            mapped = mapped && copy.Mapped.State() == rhi::FutureState::Complete;
        }

        return mapped && graph.Host.IsWritten(host_row) ? ResourceReadiness::Complete : ResourceReadiness::Pending;
    }

    ImageUsageBits ViewUsageOf(const CompiledData& data, int32_t view)
    {
        ImageUsageBits usage = ImageUsageBits::Invalid;

        for (const BindingSlot& slot : data.Slots)
        {
            if (slot.View != view)
            {
                continue;
            }

            usage |= slot.Kind == lodestone::BindingKind::StorageTexture ? ImageUsageBits::ComputeShaderUAV :
                                                                           ImageUsageBits::ComputeShaderSRV;
        }

        return usage;
    }

    void MakeView(GraphImpl& graph, int32_t view)
    {
        const CompiledData& data = graph.Compiled.Data();
        const FrozenView& frozen = data.Frozen.Views[view];
        const int32_t row = frozen.Parent.Value;
        ViewRuntime& runtime = graph.Views[view];

        if (runtime.Future.State() != rhi::FutureState::Invalid)
        {
            graph.Retired.push_back(std::move(runtime.Future));
        }

        const ResourceDescription& parent = graph.Rows[row].Future.Description();
        const lodestone::TextureFormat parentFormat = ImageFormatOf(data.Frozen, data.Frozen.Resources[row]);

        ImageViewCreateInfo info{};
        info.ViewType = ImageViewType::Type2D;
        info.Range = ImageRange
        {
            .AspectMask = frozen.Plane == 0 ? ImageAspectFlags::Plane0 : ImageAspectFlags::Plane1,
            .BaseMipLevel = 0u,
            .LevelCount = std::max(static_cast<uint32_t>(parent.MipLevels), 1u),
            .BaseArrayLayer = 0u,
            .LayerCount = std::max(static_cast<uint32_t>(parent.ArrayLayers), 1u),
        };
        info.FormatOverride = ToImageFormat(PlaneFormatOf(parentFormat, frozen.Plane));
        info.Usage = ViewUsageOf(data, view);

        runtime.Future = graph.Resources.CreateImageView(graph.Rows[row].Future.Get(), info);
        runtime.Epoch = graph.States[row].Epoch;
    }

    ResourceReadiness ReadinessWithViews(GraphImpl& graph, int32_t row, ResourceReadiness readiness)
    {
        const CompiledData& data = graph.Compiled.Data();

        for (int32_t view = 0; std::cmp_less(view, graph.Views.size()); ++view)
        {
            if (data.Frozen.Views[view].Parent.Value != row)
            {
                continue;
            }

            ViewRuntime& runtime = graph.Views[view];

            if (runtime.Future.State() == rhi::FutureState::Invalid || runtime.Epoch != graph.States[row].Epoch)
            {
                MakeView(graph, view);
            }

            const rhi::FutureState made = runtime.Future.State();

            if (made == rhi::FutureState::Failed)
            {
                return ResourceReadiness::Failed;
            }

            if (made != rhi::FutureState::Complete && made != rhi::FutureState::Created)
            {
                readiness = ResourceReadiness::Pending;
            }
        }

        return readiness;
    }

    void ReportRow(GraphImpl& graph, DiagnosticCode code, int32_t row)
    {
        const FrozenResource& frozen = graph.Compiled.Data().Frozen.Resources[row];

        Diagnostic diag
        {
            .Code = code,
            .Severity = DefaultSeverityOf(code),
            .Where = frozen.Where,
            .Resource = frozen.Key,
        };

        graph.Sink.Report(diag);
    }

    void ReportPipeline(GraphImpl& graph, int32_t pipeline)
    {
        const CompiledData& data = graph.Compiled.Data();
        const FrozenPass& pass = data.Frozen.Passes[data.Pipelines[pipeline].LayoutPass];

        const auto isThisPipeline = [pipeline](const PipelineJob& job)
        {
            return job.Pipeline == pipeline;
        };

        const auto job = std::ranges::find_if(graph.PipelineJobs, isThisPipeline);
        const bool known = job != graph.PipelineJobs.end();

        Diagnostic diag
        {
            .Code = DiagnosticCode::LM705,
            .Severity = DefaultSeverityOf(DiagnosticCode::LM705),
            .Where = pass.Where,
            .Pass = pass.Key,
            .Actual = DiagnosticValue
            {
                .FieldName = "Result",
                .Kind = DiagnosticValueKind::Text,
                .Text = known ? job->FailureText : std::string_view{ "unknown" },
                .Integer = known ? job->FailureCode : 0,
                .Real = 0.0,
            },
        };

        graph.Sink.Report(diag);
    }

    ImportMismatch KindMismatchOf(std::string_view expected)
    {
        return ImportMismatch{ .FieldName = "Type",
                               .Kind = DiagnosticValueKind::Text,
                               .ExpectedText = expected,
                               .ActualText = "another kind" };
    }

    ImportMismatch IntegerMismatch(std::string_view field_name, int64_t expected, int64_t actual)
    {
        return ImportMismatch{ .FieldName = field_name,
                               .Kind = DiagnosticValueKind::Integer,
                               .Expected = expected,
                               .Actual = actual };
    }

    ImportMismatch CheckBufferImport(const CompiledData& data, int32_t row, const ResourceDescription& description)
    {
        if (description.Type != ResourceType::Buffer)
        {
            return KindMismatchOf("Buffer");
        }

        const int64_t promised = data.Sized.Resources[row].ByteSize;

        if (promised != k_UnknownByteSize && std::cmp_less(description.ByteSize,promised))
        {
            return IntegerMismatch("ByteSize", promised, static_cast<int64_t>(description.ByteSize));
        }

        return ImportMismatch{};
    }

    ImportMismatch CheckImageImport(const CompiledData& data, int32_t row, const ResourceDescription& description)
    {
        if (description.Type != ResourceType::Image)
        {
            return KindMismatchOf("Image");
        }

        const ImageExpectation& expected = data.Frozen.Imports[data.Frozen.Resources[row].DeclarationIndex].Expectation;
        const std::optional<lodestone::TextureFormat> format = ToTextureFormat(description.Format);

        if (format != expected.Format)
        {
            return ImportMismatch{ .FieldName = "Format", .Kind = DiagnosticValueKind::Text,
                                   .ExpectedText = TextureFormatName(expected.Format),
                                   .ActualText = format.has_value() ? TextureFormatName(*format) : "no Lodestone format" };
        }

        if (description.ArrayLayers != expected.Layers)
        {
            return IntegerMismatch("Layers", expected.Layers, description.ArrayLayers);
        }

        if (expected.Kind != ImageExpectation::Kind::Exact)
        {
            return ImportMismatch{};
        }

        const std::array<ImportMismatch, 4u> exact
        {
            IntegerMismatch("Width", expected.Width, description.Width),
            IntegerMismatch("Height", expected.Height, description.Height),
            IntegerMismatch("Depth", expected.Depth, description.Depth),
            IntegerMismatch("MipLevels", expected.MipLevels, description.MipLevels),
        };

        for (const ImportMismatch& axis : exact)
        {
            if (axis.Expected != axis.Actual)
            {
                return axis;
            }
        }

        return ImportMismatch{};
    }

    ImportMismatch CheckImport(const CompiledData& data, int32_t row, const ResourceDescription& description)
    {

        if (data.Frozen.Resources[row].Kind == ResourceKind::Image)
        {
            return CheckImageImport(data, row, description);
        }

        return CheckBufferImport(data, row, description);
    }

    ImportMismatch MissingAddress()
    {
        return ImportMismatch{ .FieldName = "DeviceAddress",
                               .Kind = DiagnosticValueKind::Text,
                               .ExpectedText = "an address (a storage usage)",
                               .ActualText = "0" };
    }

    ImportMismatch MissingTableSlot()
    {
        return ImportMismatch{ .FieldName = "ViewSlot",
                               .Kind = DiagnosticValueKind::Text,
                               .ExpectedText = "a slot in the descriptor table (a view with a sampled or storage usage)",
                               .ActualText = "0" };
    }

    void ReportMismatch(GraphImpl& graph, int32_t row, const ImportMismatch& mismatch)
    {
        const FrozenResource& frozen = graph.Compiled.Data().Frozen.Resources[row];

        Diagnostic diag
        {
            .Code = DiagnosticCode::LM701,
            .Severity = DefaultSeverityOf(DiagnosticCode::LM701),
            .Where = frozen.Where,
            .Resource = frozen.Key,
        };

        diag.Expected = DiagnosticValue{ .FieldName = mismatch.FieldName, .Kind = mismatch.Kind,
                                         .Text = mismatch.ExpectedText, .Integer = mismatch.Expected };
        diag.Actual = DiagnosticValue{ .FieldName = mismatch.FieldName, .Kind = mismatch.Kind,
                                       .Text = mismatch.ActualText, .Integer = mismatch.Actual };
        graph.Sink.Report(diag);
    }

}

}
