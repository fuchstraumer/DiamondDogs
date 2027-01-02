#include "freeze/ResolveNames.hpp"
#include "PassStatements.hpp"
#include "freeze/Reports.hpp"
#include "Declarations.hpp"
#include "freeze/FreezeContext.hpp"
#include "freeze/ResolveDraw.hpp"
#include "freeze/ResolveKey.hpp"
#include "FrozenGraph.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomKeys.hpp"
#include "Records.hpp"
#include <cstdint>
#include <utility>
#include <string_view>
#include <optional>
#include <ranges>
#include <source_location>
#include <unordered_map>
#include <vector>

// Freeze's name resolution: each pass, sequence, image target, output and anchor order, from names to indices.
namespace loom::freeze
{

    std::vector<FrozenAnchorUse> ResolveAnchorUses(FreezeContext& context, const std::vector<AnchorUseRecord>& uses)
    {
        auto toFrozen = [&](const AnchorUseRecord& use) -> FrozenAnchorUse
        {
            return FrozenAnchorUse
            {
         .Anchor = ResolveAnchor(context, use.Anchor, use.Where),
         .Where = use.Where
            };
        };

        return uses |
        std::views::transform(toFrozen) |
        std::ranges::to<std::vector>();
    }

    namespace
    {
        // The explicit bind (Bind, BindPrevious, BindFrameStart) of a binding, or null
        const BindRecord* ExplicitBindOf(const std::vector<BindRecord>& binds, std::string_view binding_name)
        {
            for (const BindRecord& bind : binds)
            {
                if (!bind.ByName && bind.BindingName == binding_name)
                {
                    return &bind;
                }

            }

            return nullptr;
        }

        // True when an earlier BindByName in the pass already names this binding
        bool NamedBefore(const std::vector<BindRecord>& binds, const BindRecord& named)
        {
            for (const BindRecord& bind : binds)
            {
                if (&bind == &named)
                {
                    return false;
                }

                if (bind.ByName && bind.BindingName == named.BindingName)
                {
                    return true;
                }

            }

            return false;
        }

        // BindArray: the filler and each element are whole images (LM118 for a view)
        FrozenBind FreezeArrayBind(FreezeContext& context, const BindRecord& bind)
        {
            FrozenBind frozen
            {
                .BindingName = bind.BindingName,
                .Resource = ResolveWholeImage(context, bind.Resource, bind.Where),
                .Kind = bind.Kind,
                .Narrowing = bind.Narrowing,
                .Array = true,
                .Where = bind.Where
            };

            frozen.Elements.reserve(bind.Elements.size());

            for (const KeyRef& element : bind.Elements)
            {
                frozen.Elements.push_back(ResolveWholeImage(context, element, bind.Where));
            }

            return frozen;
        }

        FrozenBind FreezeExplicitBind(FreezeContext& context, const BindRecord& bind)
        {
            if (bind.Array)
            {
                return FreezeArrayBind(context, bind);
            }

            return FrozenBind
            {
                .BindingName = bind.BindingName,
                .Resource = ResolveResource(context, bind.Resource, ClassOf(bind.Kind), bind.Where),
                .Kind = bind.Kind,
                .Narrowing = bind.Narrowing,
                .View = ViewOfKey(context, bind.Resource),
                .Previous = bind.Previous,
                .FrameStart = bind.FrameStart,
                .Where = bind.Where
            };
        }

        // BindByName: the key named KeyName, with the class it was declared as. No key defers the bind to the Bind
        // stage, which reads the shader's tags (a SameAs binding takes its root's key). A key that is not a resource
        // is LM107.
        std::optional<FrozenBind> FreezeNamedBind(FreezeContext& context, const BindRecord& bind)
        {
            const KeyRef key{ bind.KeyName, bind.Resource.Hash };
            const auto found = context.Keys.find(key.Hash);
            if (found == context.Keys.end())
            {
                return FrozenBind
                {
                    .BindingName = bind.BindingName,
                    .Resource = ResourceIndex{ -1 },
                    .Kind = ResourceKind{},
                    .Narrowing = bind.Narrowing,
                    .Deferred = true,
                    .DeferredKey = bind.KeyName,
                    .Source = BindSource::ByName,
                    .Where = bind.Where
                };
            }

            const bool isResource = found->second.Class == KeyClass::Buffer ||
                                    found->second.Class == KeyClass::Image ||
                                    found->second.Class == KeyClass::Sampler;

            if (!isResource)
            {
                // LM107: the key is a pass, an anchor or another non-resource
                [[maybe_unused]] const ResourceIndex none = ResolveResource(context, key, KeyClass::Buffer, bind.Where);
                return std::nullopt;
            }

            const KeyClass keyClass = found->second.Class;
            return FrozenBind
            {
                .BindingName = bind.BindingName,
                .Resource = ResolveResource(context, key, keyClass, bind.Where),
                .Kind = KeyClassToKind(keyClass),
                .Narrowing = bind.Narrowing,
                .View = ViewOfKey(context, key),
                .Previous = false,
                .FrameStart = false,
                .Source = BindSource::ByName,
                .Where = bind.Where
            };
        }
    }

    std::vector<FrozenBind> ResolveBinds(FreezeContext& context, const KeyRef& passKey, const std::vector<BindRecord>& binds)
    {
        std::vector<FrozenBind> frozen;
        frozen.reserve(binds.size());

        for (const BindRecord& bind : binds)
        {
            if (!bind.ByName)
            {
                frozen.push_back(FreezeExplicitBind(context, bind));
                continue;
            }

            if (NamedBefore(binds, bind))
            {
                continue;
            }

            const BindRecord* explicitBind = ExplicitBindOf(binds, bind.BindingName);

            if (explicitBind != nullptr)
            {
                // a Bind with an access modifier narrows what BindByName would take, so it cannot go
                const bool sameKey = explicitBind->Resource.Hash == bind.Resource.Hash;
                const bool narrows = explicitBind->Narrowing != BindNarrowing::Reflected;

                if (sameKey && !narrows)
                {
                    // Freeze's MakeDiagnostic makes errors; LM119 is a note and must not stop Compile
                    Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM119, explicitBind->Where);
                    diag.Severity = DiagnosticSeverity::Note;
                    diag.Pass = passKey;
                    diag.Resource = explicitBind->Resource;
                    diag.Binding = bind.BindingName;
                    diag.OtherWhere = bind.Where;
                    context.Sink.Report(diag);
                }

                continue;
            }

            std::optional<FrozenBind> named = FreezeNamedBind(context, bind);

            if (named.has_value())
            {
                frozen.push_back(std::move(*named));
            }

        }

        return frozen;
    }

    FrozenDispatch ResolveDispatch(FreezeContext& context, const DispatchRecord& record)
    {
        if (record.Form == DispatchForm::ThreadsOver)
        {
            // make sure key for resource to use for threads over resolves right
            ResourceIndex imageRsrc = ResolveResource(context, record.Resource, KeyClass::Image, record.Where);
            return FrozenDispatch
            {
                .Form = record.Form,
                .Resource = imageRsrc,
                .View = ViewOfKey(context, record.Resource),
                .Where = record.Where
            };
        }
        else if (record.Form == DispatchForm::Indirect)
        {
            ResourceIndex bufferRsrc = ResolveResource(context, record.Resource, KeyClass::Buffer, record.Where);
            // vkCmdDispatchIndirect needs a 4-byte aligned offset; whether 12 bytes fit after it waits for Size
            const bool offsetValid = record.ArgumentOffset >= 0 && record.ArgumentOffset % 4 == 0;
            if (!offsetValid)
            {
                ReportOutOfRange(context, "ArgumentOffset", record.ArgumentOffset, record.Where);
            }

            return FrozenDispatch
            {
                .Form = record.Form,
                .Resource = bufferRsrc,
                .ArgumentOffset = record.ArgumentOffset,
                .Where = record.Where
            };
        }
        else
        {
            // invalid form caught already, so this last case is just default threads Form
            return FrozenDispatch
            {
                .Form = record.Form,
                .Resource = ResourceIndex{ -1 },
                .X = record.X,
                .Y = record.Y,
                .Z = record.Z,
                .Where = record.Where
            };
        }
    }

    namespace
    {
        // The app stores the handle before Tick, and Tick can give these images another object: a ring turns each
        // frame, and an OfTarget image follows a resize. The stored handle would then name the wrong object.
        bool TickReplacesObject(const FrozenGraph& graph, ResourceIndex image)
        {
            const FrozenResource& resource = graph.Resources[image.Value];

            if (resource.Origin != ResourceOrigin::Declared)
            {
                return false;
            }

            const ImageDeclaration& declaration = graph.Images[resource.DeclarationIndex].Declaration;
            return declaration.HistoryDepth > 0 || declaration.Extent.Kind == ExtentSource::Kind::Target;
        }

        // ReadsByHandle: whole images (LM118), each with one object (LM128)
        std::vector<FrozenUse> ResolveHandleReads(FreezeContext& context, const PassRecord& pass)
        {
            std::vector<FrozenUse> frozen;
            frozen.reserve(pass.Uses.size());

            for (const UseRecord& use : pass.Uses)
            {
                const ResourceIndex image = ResolveWholeImage(context, use.Resource, use.Where);

                if (!image.IsValid())
                {
                    continue;
                }

                if (TickReplacesObject(context.Graph, image))
                {
                    Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM128, use.Where);
                    diag.Pass = pass.Key;
                    diag.Resource = use.Resource;
                    context.Sink.Report(diag);
                    continue;
                }

                frozen.push_back(FrozenUse
                {
                    .Kind = use.Kind,
                    .Target = use.Target,
                    .Resource = image,
                    .Access = use.Access,
                    .AsImage = use.AsImage,
                    .Where = use.Where,
                });
            }

            return frozen;
        }
    }

    void ResolveShaderStatements(FreezeContext& context, const PassRecord& pass, FrozenPass& frozen)
    {
        if (pass.Shaders.size() != 1)
        {
            Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM105, pass.Where);
            context.Sink.Report(diag);
        }
        else [[likely]]
        {
            frozen.Shader = pass.Shaders.front();
        }

        frozen.Binds = ResolveBinds(context, pass.Key, pass.Binds);
        frozen.Uses = ResolveHandleReads(context, pass);
        frozen.Params = pass.Params;
    }

    void ResolveDispatchStatement(FreezeContext& context, const PassRecord& pass, FrozenPass& frozen)
    {
        if (pass.Dispatches.empty())
        {
            Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM110, pass.Where);
            context.Sink.Report(diag);
        }
        else if (pass.Dispatches.size() > 1)
        {
            Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM106, pass.Dispatches[0].Where);
            diag.OtherWhere = pass.Dispatches[1].Where;
            context.Sink.Report(diag);
        }
        else
        {
            frozen.Dispatch = ResolveDispatch(context, pass.Dispatches.front());
        }
    }

    FrozenPredicate ResolvePredicate(FreezeContext& context, const PassRecord& pass)
    {
        if (pass.Predicates.empty())
        {
            return FrozenPredicate{};
        }

        const PredicateRecord& first = pass.Predicates.front();

        // a Record pass's callback records its own commands, so Loom cannot put them under the predicate
        if (pass.Kind == PassKind::Record)
        {
            Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM122, first.Where);
            diag.Pass = pass.Key;
            diag.OtherWhere = pass.Where;
            context.Sink.Report(diag);
            return FrozenPredicate{};
        }

        // Vulkan cannot nest conditional rendering, so a pass has one predicate
        for (const PredicateRecord& extra : pass.Predicates | std::views::drop(1))
        {
            Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM113, extra.Where);
            diag.OtherWhere = first.Where;
            diag.Pass = pass.Key;
            context.Sink.Report(diag);
        }

        if (first.Sense == PredicateSense::Invalid)
        {
            ReportMissing(context, "Sense", first.Where);
        }

        // vkCmdBeginConditionalRenderingEXT needs a 4-byte aligned offset; whether 4 bytes fit after it waits for Size
        const bool offsetValid = first.Offset >= 0 && first.Offset % 4 == 0;

        if (!offsetValid)
        {
            ReportOutOfRange(context, "PredicateOffset", first.Offset, first.Where);
        }

        return FrozenPredicate
        {
            .Buffer = ResolveResource(context, first.Buffer, KeyClass::Buffer, first.Where),
            .Offset = first.Offset,
            .Sense = first.Sense,
            .Where = first.Where,
        };
    }

namespace
{

    // A use that only a graphics queue can do: a render target, a frame target, or vertex input
    bool IsGraphicsUse(const UseRecord& use)
    {
        const bool target = use.AsImage == ImageUse::ColorTarget || use.AsImage == ImageUse::DepthTarget;
        const bool vertexInput = use.AsBuffer == BufferUse::Vertex || use.AsBuffer == BufferUse::Index;
        return target || vertexInput || use.Target == TargetKind::FrameTarget;
    }

    void CheckQueueAffinity(FreezeContext& context, const PassRecord& pass)
    {
        if (pass.Affinity != QueueAffinity::AsyncCompute)
        {
            return;
        }

        if (pass.Kind == PassKind::Draw)
        {
            Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM124, pass.Where);
            diag.Pass = pass.Key;
            context.Sink.Report(diag);
            return;
        }

        for (const UseRecord& use : pass.Uses)
        {
            if (IsGraphicsUse(use))
            {
                Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM124, use.Where);
                diag.Pass = pass.Key;
                diag.OtherWhere = pass.Where;
                context.Sink.Report(diag);
                return;
            }

        }
    }

}

    FrozenPass ResolvePass(FreezeContext& context, const PassSource& source)
    {
        // Build the frozen pass starting now: 
        // copy Key,Kind,Policy,Where,Shader
        // set Sequence,PositionInSequence from PassSource
        // walk After, Before, Binds, and Dispatch
        FrozenPass frozenPass
        {
            .Key = source.Pass->Key,
            .Kind = source.Pass->Kind,
            .Policy = source.Pass->Policy,
            .Affinity = source.Pass->Affinity,
            .Where = source.Pass->Where,
            // declaration order (bc list is sorted) is just the current size of the passes list
            .DeclarationOrder = static_cast<int32_t>(context.Graph.Passes.size()),
            .Sequence = source.Sequence,
            .PositionInSequence = source.PositionInSequence,
            .Pins = source.Pass->Pins
        };
        frozenPass.Groups = source.Pass->Groups;
        frozenPass.Family = source.Pass->Family;
        frozenPass.FamilyIndex = source.Pass->FamilyIndex;
        frozenPass.ParallelScope = source.Pass->ParallelScope;

        // fairly straightforward: just convert the named records into indexed records
        frozenPass.Before = ResolveAnchorUses(context, source.Pass->Before);
        frozenPass.After = ResolveAnchorUses(context, source.Pass->After);

        // Each builder records only its own kind's statements, so each kind checks only its own.
        switch (source.Pass->Kind)
        {
        case PassKind::Dispatch:
            ResolveShaderStatements(context, *source.Pass, frozenPass);
            ResolveDispatchStatement(context, *source.Pass, frozenPass);
            break;
        case PassKind::Draw:
            ResolveShaderStatements(context, *source.Pass, frozenPass);
            ResolveDrawStatements(context, *source.Pass, frozenPass);
            break;
        case PassKind::Record:
            ResolveRecordStatements(context, *source.Pass, frozenPass);
            break;
        case PassKind::Invalid:
            break;
        }

        frozenPass.Predicate = ResolvePredicate(context, *source.Pass);
        CheckQueueAffinity(context, *source.Pass);
        return frozenPass;
    }

    void ResolvePasses(FreezeContext& context, const std::vector<PassSource>& sources)
    {
        // sources has at least been sorted to be in declaration order
        context.Graph.Passes.reserve(sources.size());
        for (const auto& source : sources)
        {
            context.Graph.Passes.emplace_back(ResolvePass(context, source));
        }
    }

    void ResolveSequenceRanges(FreezeContext& context)
    {
        // With the passes resolved as best as we can, and the same being true for Sequences, we can now
        // set the FirstPass and PassCount for each sequence based on the resolved passes
        for (auto&& [passIdx, pass] : context.Graph.Passes | std::views::enumerate)
        {
            const SequenceIndex owner = pass.Sequence;
            if (!owner.IsValid())
            {
                continue;
            }

            // the sequences were already written in `PublishSequences`, where we said that all we need to do
            // is update `FirstPass` and `PassCount`... now's the time!
            FrozenSequence& sequence = context.Graph.Sequences[owner.Value];

            if (!sequence.FirstPass.IsValid())
            {
                sequence.FirstPass = PassIndex{ static_cast<int32_t>(passIdx) };
                sequence.PassCount = 0;
            }

            ++sequence.PassCount;
        }
    }

    void ResolveSequences(FreezeContext& context)
    {
        for (auto&& [seqIdx, frozenSequence] : context.Graph.Sequences | std::views::enumerate)
        {
            // In publish, we built the frozen sequences from sequence records: the two tables should be
            // parallel... so we can use the seqIdx to find the original, which we need to get the anchors
            // from to resolve them
            const SequenceRecord& sequence = context.Record.Sequences[seqIdx];
            frozenSequence.After = ResolveAnchorUses(context, sequence.After);
            frozenSequence.Before = ResolveAnchorUses(context, sequence.Before);

            // We should call this *after* ResolveSequenceRanges, so we can reuse this walk to report
            // if a Sequence is still empty
            if (!frozenSequence.FirstPass.IsValid() || (frozenSequence.PassCount <= 0))
            {
                Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM111, frozenSequence.Where);
                context.Sink.Report(diag);
            }
        }
    }

    void ResolveImageTargets(FreezeContext& context)
    {
        for (FrozenImage& image : context.Graph.Images)
        {
            const ExtentSource& extentSource = image.Declaration.Extent;
            if (extentSource.Kind != ExtentSource::Kind::Target)
            {
                continue;
            }

            const int32_t targetIdx = ResolveKey(context,
                                                 extentSource.Target,
                                                 KeyClass::FrameTarget,
                                                 image.Where);
            image.ExtentTarget = FrameTargetIndex{ targetIdx };
        }
    }

    void ResolveOutputs(FreezeContext& context)
    {
        // make sure that each frame target is only claimed by a single output, to avoid conflicts and double usage errors
        std::vector<int32_t> claimedBy(context.Graph.FrameTargets.size(), -1);

        for (const auto&& [ idx, output ] : context.Record.Outputs | std::views::enumerate)
        {
            const int32_t targetIdx = ResolveKey(context,
                                                 output.Value.Target.ToRef(),
                                                 KeyClass::FrameTarget,
                                                 output.Where);
            const int32_t outputIdx = static_cast<int32_t>(context.Graph.Outputs.size());

            const FrameTargetIndex target{ targetIdx };
            context.Graph.Outputs.emplace_back(
                target,
                output.Value.OnSkip,
                output.Where);

            if (!target.IsValid())
            {
                // this was already reported by someone 
                // (so resolve key returned -1 and logged a diag)
                continue;
            }

            const int32_t earlier = claimedBy[target.Value];
            if (earlier >= 0)
            {
                Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM112, output.Where);
                diag.OtherWhere = context.Graph.Outputs[earlier].Where;
                diag.Resource = output.Value.Target.ToRef();
                context.Sink.Report(diag);
                continue;
            }

            claimedBy[target.Value] = outputIdx;
        }
    }

    void ResolveAnchorOrders(FreezeContext& context)
    {
        auto resolveOrder = [&context](const AnchorOrderRecord& order)
        {
            return FrozenAnchorOrder
            {
                .Earlier = ResolveAnchor(context, order.Earlier, order.Where),
                .Later = ResolveAnchor(context, order.Later, order.Where),
                .Where = order.Where
            };
        };
        // eagerly using ranges bc so many of these functions are either inline or in same TU, so 
        // should be eagerly inlined and make assembly nice and clean (pls)
        context.Graph.AnchorOrders = context.Record.AnchorOrders |
                                     std::views::transform(resolveOrder) |
                                     std::ranges::to<std::vector>();
    }

}
