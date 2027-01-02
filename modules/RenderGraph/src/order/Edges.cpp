#include "order/Edges.hpp"
#include "freeze/FrozenGraph.hpp"
#include "order/OrderContext.hpp"
#include "order/OrderedGraph.hpp"
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <source_location>
#include <vector>

// Where edges come from: one builder per EdgeReason.

namespace loom::order
{

    namespace
    {

        // The passes of a sequence that have one place in its order: [FirstPass, EndPass)
        struct SequenceStep
        {
            int32_t FirstPass{ -1 };
            int32_t EndPass{ -1 };
        };

        std::vector<SequenceStep> StepsOf(const OrderContext& context, const FrozenSequence& sequence);
        void AddStepEdges(OrderContext& context, const SequenceStep& earlier, const SequenceStep& later);
        void AddAnchorToStepEdges(OrderContext& context, AnchorIndex anchor, const SequenceStep& step,
                                  EdgeReason reason, const std::source_location& where);
        void AddStepToAnchorEdges(OrderContext& context, const SequenceStep& step, AnchorIndex anchor,
                                  EdgeReason reason, const std::source_location& where);

    }

    void AddEdge(OrderContext& context,
                    NodeIndex from,
                    NodeIndex to,
                    EdgeReason reason,
                    std::source_location where,
                    ResourceSlot slot)
    {
        context.Edges.emplace_back(from,
                                   to,
                                   reason,
                                   slot,
                                   where);
    }

    void AddAnchorEdges(OrderContext& context)
    {
        for (const FrozenAnchorOrder& anchorOrder : context.Frozen.AnchorOrders)
        {
            const NodeIndex earlyNode = NodeOfAnchor(context, anchorOrder.Earlier);
            const NodeIndex lateNode = NodeOfAnchor(context, anchorOrder.Later);
            AddEdge(context, earlyNode, lateNode, EdgeReason::AnchorOrder, anchorOrder.Where);
        }

        for (int32_t i = 0; i < context.PassCount; ++i)
        {
            const FrozenPass& pass = context.Frozen.Passes[i];
            const NodeIndex passNode = NodeOfPass(PassIndex{ i });

            for (const FrozenAnchorUse& use : pass.After)
            {
                const NodeIndex earlierNode = NodeOfAnchor(context, use.Anchor);
                AddEdge(context, earlierNode, passNode, EdgeReason::After, use.Where);
            }

            for (const FrozenAnchorUse& use : pass.Before)
            {
                const NodeIndex laterNode = NodeOfAnchor(context, use.Anchor);
                AddEdge(context, passNode, laterNode, EdgeReason::Before, use.Where);
            }
        }
    }

    void AddFrameBoundEdges(OrderContext& context)
    {
        const NodeIndex begin = NodeOfAnchor(context, k_BeginFrameAnchorIndex);
        const NodeIndex end = NodeOfAnchor(context, k_EndFrameAnchorIndex);

        for (int32_t i = 0; i < context.PassCount; ++i)
        {
            const NodeIndex passNode = NodeOfPass(PassIndex{ i });
            const std::source_location& where = context.Frozen.Passes[i].Where;

            // every pass gets these anchors - because they all have to occur within these bounds
            AddEdge(context, begin, passNode, EdgeReason::FrameBounds, where);
            AddEdge(context, passNode, end, EdgeReason::FrameBounds, where);
        }

        // This walk has to start after the index of the built-in anchors - otherwise we'd be adding
        // cyclic deps of these anchors to themselves!
        for (int32_t anchorIndex = k_EndFrameAnchorIndex.Value + 1; anchorIndex < std::ssize(context.Frozen.Anchors); ++anchorIndex)
        {
            const NodeIndex anchorNode = NodeOfAnchor(context, AnchorIndex{ anchorIndex });
            const std::source_location& where = context.Frozen.Anchors[anchorIndex].Where;
            // and now it really is just this simple: add the frame ordering anchors, exactly as above.
            AddEdge(context, begin, anchorNode, EdgeReason::FrameBounds, where);
            AddEdge(context, anchorNode, end, EdgeReason::FrameBounds, where);
        }
    }

    void AddSequenceEdges(OrderContext& context)
    {
        // A sequence is a list of steps, and a step is one pass, or every pass of a parallel scope. Each pass of a step
        // gets an edge to each pass of the next one. The sequence is not a node itself, so its own anchors order the
        // passes of its first and last steps. The passes already have their frame bounds.
        for (const FrozenSequence& sequence : context.Frozen.Sequences)
        {
            const std::vector<SequenceStep> steps = StepsOf(context, sequence);

            for (size_t stepIndex = 1u; stepIndex < steps.size(); ++stepIndex)
            {
                AddStepEdges(context, steps[stepIndex - 1u], steps[stepIndex]);
            }

            for (const FrozenAnchorUse& anchor : sequence.After)
            {
                AddAnchorToStepEdges(context, anchor.Anchor, steps.front(), EdgeReason::After, anchor.Where);
            }

            for (const FrozenAnchorUse& anchor : sequence.Before)
            {
                AddStepToAnchorEdges(context, steps.back(), anchor.Anchor, EdgeReason::Before, anchor.Where);
            }

            // An exposed anchor sits between two steps. LM127 refused one inside a step.
            for (const AnchorIndex anchorIndex : sequence.ExposedAnchors)
            {
                const FrozenAnchor& anchor = context.Frozen.Anchors[anchorIndex.Value];
                const int32_t nextPass = sequence.FirstPass.Value + anchor.Position;

                for (const SequenceStep& step : steps)
                {
                    if (step.EndPass == nextPass)
                    {
                        AddStepToAnchorEdges(context, step, anchorIndex, EdgeReason::ExposedAnchor, anchor.Where);
                    }

                    if (step.FirstPass == nextPass)
                    {
                        AddAnchorToStepEdges(context, anchorIndex, step, EdgeReason::ExposedAnchor, anchor.Where);
                    }
                }
            }
        }
    }

    void AddDataFlowEdges(OrderContext& context, const CollatedAccesses& collated)
    {
        // now that we have collated accesses by slot, we can iterate over each slot
        // and determine the data flow edges based on the read and write accesses for that slot
        for (int32_t slotIdx = 0; slotIdx < context.SlotCount; ++slotIdx)
        {
            const auto& readers = collated.Readers[slotIdx];
            const auto& writers = collated.Writers[slotIdx];
            if (writers.size() != 1)
            {
                continue;
            }

            const CollatedAccesses::AccessRef& writerRef = writers.front();
            const PassIndex writerPass{ writerRef.PassIdx };
            for (const auto& reader : readers)
            {
                const PassIndex readerPass{ reader.PassIdx };
                if (readerPass == writerPass || InOneParallelScope(context, readerPass.Value, writerPass.Value))
                {
                    continue;
                }

                const auto& accesses = context.PassAccesses[readerPass.Value];
                const auto& where = accesses[reader.AccessIdx].Where;
                AddEdge(context,
                        NodeOfPass(writerPass),
                        NodeOfPass(readerPass),
                        EdgeReason::DataFlow,
                        where,
                        ResourceSlot{ slotIdx });
            }
        }
    }

    void AddFrameStartEdges(OrderContext& context, const CollatedAccesses& collated)
    {
        // A BindFrameStart reader reads the contents from before this frame's writes, so it runs before every writer
        // of the slot, however many writers there are. A pass that also writes the slot needs no edge to itself.
        for (int32_t slotIdx = 0; slotIdx < context.SlotCount; ++slotIdx)
        {
            for (const CollatedAccesses::AccessRef& reader : collated.FrameStartReaders[slotIdx])
            {
                const std::source_location& where = context.PassAccesses[reader.PassIdx][reader.AccessIdx].Where;

                for (const CollatedAccesses::AccessRef& writer : collated.Writers[slotIdx])
                {
                    if (writer.PassIdx == reader.PassIdx || InOneParallelScope(context, writer.PassIdx, reader.PassIdx))
                    {
                        continue;
                    }

                    AddEdge(context,
                            NodeOfPass(PassIndex{ reader.PassIdx }),
                            NodeOfPass(PassIndex{ writer.PassIdx }),
                            EdgeReason::FrameStart,
                            where,
                            ResourceSlot{ slotIdx });
                }
            }
        }
    }

    namespace
    {

        std::vector<SequenceStep> StepsOf(const OrderContext& context, const FrozenSequence& sequence)
        {
            std::vector<SequenceStep> steps;
            steps.reserve(static_cast<size_t>(sequence.PassCount));
            const int32_t firstPass = sequence.FirstPass.Value;
            const int32_t endPass = firstPass + sequence.PassCount;

            for (int32_t passIndex = firstPass; passIndex < endPass; ++passIndex)
            {
                if (passIndex > firstPass && InOneParallelScope(context, passIndex - 1, passIndex))
                {
                    steps.back().EndPass = passIndex + 1;
                    continue;
                }

                steps.push_back(SequenceStep{ .FirstPass = passIndex, .EndPass = passIndex + 1 });
            }

            return steps;
        }

        void AddStepEdges(OrderContext& context, const SequenceStep& earlier, const SequenceStep& later)
        {
            for (int32_t laterPass = later.FirstPass; laterPass < later.EndPass; ++laterPass)
            {
                // the later pass's location, because its place in the source sets the order
                const std::source_location& where = context.Frozen.Passes[laterPass].Where;

                for (int32_t earlierPass = earlier.FirstPass; earlierPass < earlier.EndPass; ++earlierPass)
                {
                    AddEdge(context,
                            NodeOfPass(PassIndex{ earlierPass }),
                            NodeOfPass(PassIndex{ laterPass }),
                            EdgeReason::SequenceChain,
                            where);
                }
            }
        }

        void AddAnchorToStepEdges(OrderContext& context, AnchorIndex anchor, const SequenceStep& step,
                                  EdgeReason reason, const std::source_location& where)
        {
            for (int32_t passIndex = step.FirstPass; passIndex < step.EndPass; ++passIndex)
            {
                AddEdge(context, NodeOfAnchor(context, anchor), NodeOfPass(PassIndex{ passIndex }), reason, where);
            }
        }

        void AddStepToAnchorEdges(OrderContext& context, const SequenceStep& step, AnchorIndex anchor,
                                  EdgeReason reason, const std::source_location& where)
        {
            for (int32_t passIndex = step.FirstPass; passIndex < step.EndPass; ++passIndex)
            {
                AddEdge(context, NodeOfPass(PassIndex{ passIndex }), NodeOfAnchor(context, anchor), reason, where);
            }
        }

    }

}
