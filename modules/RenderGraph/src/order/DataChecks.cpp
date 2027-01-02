#include "order/DataChecks.hpp"
#include "PassStatements.hpp"
#include "Records.hpp"
#include "Declarations.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "freeze/FrozenGraph.hpp"
#include "order/OrderContext.hpp"
#include "order/OrderedGraph.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <source_location>
#include <tuple>
#include <utility>
#include <vector>

// Is the data correct: unordered accesses (LM502) and reads before any write (LM503). Errors: they fail Order().

namespace loom::order
{

    void RecordHazard(const OrderContext& context,
                        std::vector<Hazard>& hazards,
                        int32_t slot,
                        const CollatedAccesses::AccessRef& lhs,
                        const CollatedAccesses::AccessRef& rhs)
    {
        const bool inOrder = lhs.PassIdx < rhs.PassIdx;
        const CollatedAccesses::AccessRef& low = inOrder ? lhs : rhs;
        const CollatedAccesses::AccessRef& high = inOrder ? rhs : lhs;
        const std::source_location& lowWhere = context.PassAccesses[low.PassIdx][low.AccessIdx].Where;
        const std::source_location& highWhere = context.PassAccesses[high.PassIdx][high.AccessIdx].Where;
        hazards.push_back({ .LowPass=low.PassIdx, .HighPass=high.PassIdx, .Slot=slot, .LowWhere=lowWhere, .HighWhere=highWhere });
    }

    void ReportHazards(const OrderContext& context, const std::vector<Hazard>& hazards)
    {
        for (size_t i = 0; i < hazards.size(); ++i)
        {
            const Hazard& curr = hazards[i];
            const bool samePair = (i > 0) &&
                                    (curr.LowPass == hazards[i - 1].LowPass) &&
                                    (curr.HighPass == hazards[i - 1].HighPass);

            if (samePair && (hazards[i - 1].Slot == curr.Slot))
            {
                continue;
            }

            Diagnostic diagnostic
            {
                .Code = DiagnosticCode::LM502,
                .Severity = samePair ? DiagnosticSeverity::Note : DiagnosticSeverity::Error,
                .Where = curr.LowWhere,
                .OtherWhere = curr.HighWhere,
                .Pass = context.Frozen.Passes[curr.LowPass].Key,
                .Resource = ResourceOfSlot(context, ResourceSlot{ curr.Slot })
            };

            DiagnosticValue diagValue
            {
                .FieldName = "OtherPass",
                .Kind = DiagnosticValueKind::Text,
                .Text = context.Frozen.Passes[curr.HighPass].Key.Name
            };

            diagnostic.Actual = diagValue;

            context.Sink.Report(diagnostic);
        }
    }

    std::vector<uint8_t> CheckHazards(OrderContext& context, const CollatedAccesses& collated, const Reachability& reachability)
    {
        std::vector<Hazard> hazards;

        for (int32_t slot = 0; slot < context.SlotCount; ++slot)
        {
            const auto& writers = collated.Writers[slot];
            const auto& readers = collated.Readers[slot];
            const auto& frameStartReaders = collated.FrameStartReaders[slot];

            // no writers: there's no way to have hazards if this slot is only read
            // one writer: `AddDataFlowEdges` ordered it before each reader, except a reader in the
            // writer's own parallel scope
            if (writers.empty())
            {
                continue;
            }

            // write-write: ever pair of writer passes
            for (size_t first = 0; first < writers.size(); ++first)
            {
                const NodeIndex firstNode = NodeOfPass(PassIndex{ writers[first].PassIdx });
                for (size_t second = first + 1; second < writers.size(); ++second)
                {
                    const NodeIndex secondNode{ writers[second].PassIdx };
                    if (!Ordered(reachability, firstNode, secondNode))
                    {
                        RecordHazard(context, hazards, slot, writers[first], writers[second]);
                    }
                }
            }

            // write-read: every writer against every reader
            for (const auto writer : writers)
            {
                const NodeIndex writerNode{ writer.PassIdx };

                for (const auto reader : readers)
                {
                    const NodeIndex readerNode{ reader.PassIdx };
                    // If we are investigating a read-write resource,
                    // we need to check for self-reference
                    if (writerNode == readerNode)
                    {
                        continue;
                    }

                    if (!Ordered(reachability, writerNode, readerNode))
                    {
                        RecordHazard(context, hazards, slot, writer, reader);
                    }
                }

                // `AddFrameStartEdges` ordered these before the writer, with the same exception
                for (const auto reader : frameStartReaders)
                {
                    const NodeIndex readerNode{ reader.PassIdx };

                    if (writerNode != readerNode && !Ordered(reachability, writerNode, readerNode))
                    {
                        RecordHazard(context, hazards, slot, writer, reader);
                    }
                }
            }
        }

        const auto hazardKey = [](const Hazard& hazard)
        {
            return std::tuple{ hazard.LowPass, hazard.HighPass, hazard.Slot };
        };
        // using hazardKey extracts the three numeric components of the hazard that we can 
        // use to sort (and `{}` becomes default sort comparator, std::less<> by default)
        std::ranges::stable_sort(hazards, {}, hazardKey);
        ReportHazards(context, hazards);
        
        std::vector<uint8_t> hazardSlots(context.SlotCount, 0);
        for (const auto& hazard : hazards)
        {
            hazardSlots[hazard.Slot] = 1;
        }

        return hazardSlots;
    }

    void ReportReadBeforeWrite(const OrderContext& context,
                                const ResourceSlot slot,
                                const CollatedAccesses::AccessRef& first_reader,
                                const CollatedAccesses::AccessRef& first_writer)
    {
        const auto& passAccesses = context.PassAccesses[first_reader.PassIdx];
        const auto& where = passAccesses[first_reader.AccessIdx].Where;
        Diagnostic diag
        {
            .Code = DiagnosticCode::LM503,
            .Severity = DiagnosticSeverity::Error,
            .Where = where,
            .Pass = context.Frozen.Passes[first_reader.PassIdx].Key,
            .Resource = ResourceOfSlot(context, slot)
        };

        if (first_writer.PassIdx != -1)
        {
            const auto& writerAccesses = context.PassAccesses[first_writer.PassIdx];
            const auto& otherWhere = writerAccesses[first_writer.AccessIdx].Where;
            diag.OtherWhere = otherWhere;
            DiagnosticValue diagValue
            {
                .FieldName = "OtherPass",
                .Kind = DiagnosticValueKind::Text,
                .Text = context.Frozen.Passes[first_writer.PassIdx].Key.Name
            };
            diag.Actual = diagValue;
        }

        context.Sink.Report(diag);
    }

    void CheckReadsBeforeWrites(OrderContext& context,
                                const CollatedAccesses& collated,
                                const std::vector<int32_t>& positions,
                                const std::vector<uint8_t>& hazard_slots)
    {
        using AccessRef = CollatedAccesses::AccessRef;
        for (int32_t i = 0; i < context.SlotCount; ++i)
        {
            const auto& readers = collated.Readers[i];
            const bool hasSource = HasSource(context, ResourceSlot{i}) ||
                                   HasPersistentWriter(context, collated, ResourceSlot{i});
            const bool hasHazard = hazard_slots[i] != 0;
            // if nothing reads this, if it has data sources outside the graph, or if we already
            // marked that it has a hazard - skip it
            if (readers.empty() || hasSource || hasHazard)
            {
                continue;
            }

            const auto positionOf = [&positions](const AccessRef& ref)
            {
                const NodeIndex node = NodeOfPass(PassIndex{ref.PassIdx});
                return positions[node.Value];
            };

            const AccessRef firstReader = std::ranges::min(readers, {}, positionOf);

            const auto& writers = collated.Writers[i];

            // We have no writers, but we also already know we don't have any input data
            // sources for this slot - that's a problem!
            if (writers.empty())
            {
                static constexpr AccessRef k_InvalidWriter{ -1, -1 };
                ReportReadBeforeWrite(context, ResourceSlot{i}, firstReader, k_InvalidWriter);
                continue;
            }

            const AccessRef firstWriter = std::ranges::min(writers, {}, positionOf);

            if (positionOf(firstReader) <= positionOf(firstWriter))
            {
                ReportReadBeforeWrite(context, ResourceSlot{i}, firstReader, firstWriter);
            }

        }
    }

    // The contents at frame start exist only when something outside this frame's writes made them: the persistence
    // rule of LM503. A Frame lifetime resource keeps nothing across frames (aliasing may reuse its memory), so it never
    // has contents at frame start, even with a persistent writer.
    void CheckFrameStartSources(OrderContext& context, const CollatedAccesses& collated)
    {
        for (int32_t slotIdx = 0; slotIdx < context.SlotCount; ++slotIdx)
        {
            const auto& readers = collated.FrameStartReaders[slotIdx];

            if (readers.empty())
            {
                continue;
            }

            const ResourceSlot slot{ slotIdx };
            const bool hasContents = !IsFrameLifetime(context, slot) &&
                                     (HasSource(context, slot) ||
                                      HasPersistentWriter(context, collated, slot) ||
                                      HasNoContentsAction(context, slot));

            if (hasContents)
            {
                continue;
            }

            for (const CollatedAccesses::AccessRef& reader : readers)
            {
                const Diagnostic diagnostic
                {
                    .Code = DiagnosticCode::LM506,
                    .Severity = DiagnosticSeverity::Error,
                    .Where = context.PassAccesses[reader.PassIdx][reader.AccessIdx].Where,
                    .Pass = context.Frozen.Passes[reader.PassIdx].Key,
                    .Resource = ResourceOfSlot(context, slot)
                };

                context.Sink.Report(diagnostic);
            }
        }
    }

    bool HasNoContentsAction(const OrderContext& context, ResourceSlot slot)
    {
        const int32_t resourceCount = static_cast<int32_t>(context.Frozen.Resources.size());

        if (slot.Value >= resourceCount)
        {
            return false;
        }

        const FrozenResource& resource = context.Frozen.Resources[slot.Value];

        // Before the Kind switch: an import's DeclarationIndex points into the imports
        if (resource.Origin == ResourceOrigin::Imported)
        {
            return false;
        }

        switch (resource.Kind)
        {
        case ResourceKind::Buffer:
            return context.Frozen.Buffers[resource.DeclarationIndex].NoHistoryAction != OnNoHistory::Invalid;
        case ResourceKind::Image:
            return context.Frozen.Images[resource.DeclarationIndex].Declaration.NoHistoryAction != OnNoHistory::Invalid;
        case ResourceKind::Sampler:
            return false;
        case ResourceKind::Invalid:
            std::unreachable();
        }

        return false;
    }

    bool IsFrameLifetime(const OrderContext& context, ResourceSlot slot)
    {
        const int32_t resourceCount = static_cast<int32_t>(context.Frozen.Resources.size());

        if (slot.Value >= resourceCount)
        {
            return false;
        }

        const FrozenResource& resource = context.Frozen.Resources[slot.Value];

        // Before the Kind switch: an import's DeclarationIndex points into the imports
        if (resource.Origin == ResourceOrigin::Imported)
        {
            return false;
        }

        switch (resource.Kind)
        {
        case ResourceKind::Buffer:
            return context.Frozen.Buffers[resource.DeclarationIndex].Lifetime == ResourceLifetime::Frame;
        case ResourceKind::Image:
            return context.Frozen.Images[resource.DeclarationIndex].Declaration.Lifetime == ResourceLifetime::Frame;
        case ResourceKind::Sampler:
            return false;
        case ResourceKind::Invalid:
            std::unreachable();
        }

        return false;
    }

    void CheckPredicatedHistoryWrites(OrderContext& context)
    {
        for (int32_t passIdx = 0; passIdx < context.PassCount; ++passIdx)
        {
            const FrozenPass& pass = context.Frozen.Passes[passIdx];

            if (!pass.Predicate.Buffer.IsValid())
            {
                continue;
            }

            for (const PassAccess& access : context.PassAccesses[passIdx])
            {
                const bool writes = access.Access == ResourceAccess::Write || access.Access == ResourceAccess::ReadWrite;

                if (!writes || access.Previous || HistoryDepthOfSlot(context, access.Slot) == 0)
                {
                    continue;
                }

                const Diagnostic diagnostic
                {
                    .Code = DiagnosticCode::LM507,
                    .Severity = DiagnosticSeverity::Error,
                    .Where = access.Where,
                    .OtherWhere = pass.Predicate.Where,
                    .Pass = pass.Key,
                    .Resource = ResourceOfSlot(context, access.Slot)
                };

                context.Sink.Report(diagnostic);
            }
        }
    }

    void CheckHostRowWrites(OrderContext& context)
    {
        const int32_t resourceCount = static_cast<int32_t>(context.Frozen.Resources.size());

        for (int32_t passIdx = 0; passIdx < context.PassCount; ++passIdx)
        {
            for (const PassAccess& access : context.PassAccesses[passIdx])
            {
                const bool writes = access.Access == ResourceAccess::Write || access.Access == ResourceAccess::ReadWrite;

                if (!writes || access.Slot.Value >= resourceCount)
                {
                    continue;
                }

                const FrozenResource& resource = context.Frozen.Resources[access.Slot.Value];
                const bool declaredBuffer = resource.Kind == ResourceKind::Buffer && resource.Origin == ResourceOrigin::Declared;

                if (!declaredBuffer || context.Frozen.Buffers[resource.DeclarationIndex].Cpu != CpuAccess::Upload)
                {
                    continue;
                }

                const Diagnostic diagnostic
                {
                    .Code = DiagnosticCode::LM508,
                    .Severity = DiagnosticSeverity::Error,
                    .Where = access.Where,
                    .OtherWhere = resource.Where,
                    .Pass = context.Frozen.Passes[passIdx].Key,
                    .Resource = resource.Key
                };

                context.Sink.Report(diagnostic);
            }
        }
    }

    int32_t HistoryDepthOfSlot(const OrderContext& context, ResourceSlot slot)
    {
        const int32_t resourceCount = static_cast<int32_t>(context.Frozen.Resources.size());

        if (slot.Value >= resourceCount)
        {
            return 0;
        }

        const FrozenResource& resource = context.Frozen.Resources[slot.Value];

        // Before the Kind switch: an import's DeclarationIndex points into the imports
        if (resource.Origin == ResourceOrigin::Imported)
        {
            return 0;
        }

        switch (resource.Kind)
        {
        case ResourceKind::Buffer:
            return context.Frozen.Buffers[resource.DeclarationIndex].HistoryDepth;
        case ResourceKind::Image:
            return context.Frozen.Images[resource.DeclarationIndex].Declaration.HistoryDepth;
        case ResourceKind::Sampler:
            return 0;
        case ResourceKind::Invalid:
            std::unreachable();
        }

        return 0;
    }

    bool HasPersistentWriter(const OrderContext& context, const CollatedAccesses& collated, ResourceSlot slot)
    {
        const auto persists = [&context](const CollatedAccesses::AccessRef& writer)
        {
            return context.Frozen.Passes[writer.PassIdx].Policy != RunPolicy::EveryFrame;
        };

        return std::ranges::any_of(collated.Writers[slot.Value], persists);
    }

    bool HasSource(const OrderContext& context, ResourceSlot slot)
    {
        const int32_t resourceCount = static_cast<int32_t>(context.Frozen.Resources.size());
        if (slot.Value >= resourceCount)
        {
            // Slot is a frame target, meaning it does not have an external source
            return false;
        }

        const FrozenResource& resource = context.Frozen.Resources[slot.Value];
        if (resource.Origin == ResourceOrigin::Imported)
        {
            // Imported resources have an external source
            return true;
        }

        auto bufferHasSrc = [&](const int32_t decl_index) -> bool
        {
            const BufferDeclaration& bufferDecl = context.Frozen.Buffers[decl_index];
            return bufferDecl.Cpu == CpuAccess::Upload;
        };

        auto imageHasSrc = [&](const int32_t decl_index) -> bool
        {
            const FrozenImage& image = context.Frozen.Images[decl_index];
            return image.Declaration.Cpu == CpuAccess::Upload;
        };

        const int32_t declIndex = resource.DeclarationIndex;
        switch (resource.Kind)
        {
        case ResourceKind::Buffer:
            return bufferHasSrc(declIndex);
        case ResourceKind::Image:
            return imageHasSrc(declIndex);
        case ResourceKind::Sampler:
            // samplers have a source by virtue of not having real "contents" that create hazards
            return true;
        case ResourceKind::Invalid:
            std::unreachable(); // resources have all had their kind set by now
        }

        // Otherwise, the resource does not have an external source
        // (initial data fields don't yet exist)
        return false;
    }

}


