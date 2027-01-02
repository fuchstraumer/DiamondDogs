#include "freeze/Publish.hpp"
#include "freeze/Reports.hpp"
#include "freeze/FreezeContext.hpp"
#include "Declarations.hpp"
#include "LoomFormats.hpp"
#include "FrozenGraph.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomKeys.hpp"
#include "Records.hpp"
#include <cstdint>
#include <ranges>
#include <source_location>
#include <utility>
#include <algorithm>
#include <vector>

// Publish: every key into the symbol table (LM102, LM107), and the declarations into the frozen tables.
namespace loom::freeze
{

    namespace
    {

        // True when the position is between two passes of one parallel scope
        bool SplitsParallelScope(const SequenceRecord& sequence, int32_t position);

    }

    bool Publish(FreezeContext& context, KeyRef key, KeyClass key_class, int32_t index, std::source_location where)
    {
        // initial publish, checking just the key first
        const auto found = context.Keys.find(key.Hash);
        if (found == context.Keys.end())
        {
            context.Keys.emplace(key.Hash, KeyEntry{ .Class = key_class, .Index = index, .Where = where });
            return true;
        }

        const bool duplicateNameOfClass = found->second.Class == key_class;
        // either duplicate name of the same class, or collision of having name assigned twice to different
        // types
        DiagnosticCode errorCode = duplicateNameOfClass ? DiagnosticCode::LM102 : DiagnosticCode::LM107;
        Diagnostic diag = MakeDiagnostic(errorCode, where);
        diag.OtherWhere = found->second.Where;
        diag.Resource = key;
        context.Sink.Report(diag);
        return false;
    }

    void PublishBuiltinAnchor(FreezeContext& context, AnchorKey anchor)
    {
        const int32_t anchorIndex = static_cast<int32_t>(context.Graph.Anchors.size());

        // A built-in has no call site, so a caller's DeclareAnchor of the same name reports against this one.
        if (!Publish(context, anchor.ToRef(), KeyClass::Anchor, anchorIndex, std::source_location{}))
        {
            return;
        }

        context.Graph.Anchors.emplace_back(anchor.ToRef(),
                                           AnchorOrigin::Builtin,
                                           SequenceIndex{},
                                           -1,
                                           std::source_location{});
    }

    void PublishBuiltinAnchors(FreezeContext& context)
    {
        PublishBuiltinAnchor(context, BeginFrameAnchor);
        PublishBuiltinAnchor(context, EndFrameAnchor);
    }

    void PublishBuffers(FreezeContext& context)
    {
        for (const DeclarationRecord<BufferDeclaration>& decl : context.Record.Buffers)
        {
            const int32_t resourceIndex = static_cast<int32_t>(context.Graph.Resources.size());
            const KeyRef key = decl.Value.Key.ToRef();
            if (!Publish(context, key, KeyClass::Buffer, resourceIndex, decl.Where))
            {
                continue; // don't publish: diag sink on the context will have already reported the issue
            }

            FrozenResource resource
            {
                .Key=key,
                .Kind=ResourceKind::Buffer,
                .Origin=ResourceOrigin::Declared,
                .DeclarationIndex=static_cast<int32_t>(context.Graph.Buffers.size()),
                .Where=decl.Where
            };

            context.Graph.Resources.emplace_back(resource);
            context.Graph.Buffers.emplace_back(decl.Value);
        }
    }

    void PublishImages(FreezeContext& context)
    {
        for (const DeclarationRecord<ImageDeclaration>& decl : context.Record.Images)
        {
            const int32_t resourceIndex = static_cast<int32_t>(context.Graph.Resources.size());
            const KeyRef key = decl.Value.Key.ToRef();
            if (!Publish(context, key, KeyClass::Image, resourceIndex, decl.Where))
            {
                continue;
            }

            FrozenResource resource
            {
                .Key=key,
                .Kind=ResourceKind::Image,
                .Origin=ResourceOrigin::Declared,
                .DeclarationIndex=static_cast<int32_t>(context.Graph.Images.size()),
                .Where=decl.Where
            };

            context.Graph.Resources.emplace_back(resource);
            
            FrozenImage image
            {
                .Declaration=decl.Value,
                .ExtentTarget={}, // can't set extent target during the publish pass - leave it out
                .Where=decl.Where // copy Where to avoid walking the whole rsrc table to resolve this later
            };
            context.Graph.Images.emplace_back(image);
        }
    }

    void PublishSamplers(FreezeContext& context)
    {
        for (const DeclarationRecord<SamplerDeclaration>& decl : context.Record.Samplers)
        {
            const int32_t resourceIndex = static_cast<int32_t>(context.Graph.Resources.size());
            const KeyRef key = decl.Value.Key.ToRef();
            if (!Publish(context, key, KeyClass::Sampler, resourceIndex, decl.Where))
            {
                continue;
            }

            FrozenResource resource
            {
                .Key=key,
                .Kind=ResourceKind::Sampler,
                .Origin=ResourceOrigin::Declared,
                .DeclarationIndex=static_cast<int32_t>(context.Graph.Samplers.size()),
                .Where=decl.Where
            };

            context.Graph.Resources.emplace_back(resource);
            context.Graph.Samplers.emplace_back(decl.Value);
        }
    }

    void PublishImports(FreezeContext& context)
    {
        for (const DeclarationRecord<ImportDeclaration>& decl : context.Record.Imports)
        {
            const int32_t resourceIndex = static_cast<int32_t>(context.Graph.Resources.size());
            const KeyRef key = decl.Value.Key.ToRef();
            if (!Publish(context, key, KeyClass::Image, resourceIndex, decl.Where))
            {
                continue;
            }

            // Only images can be imported today; ImportDeclaration's key is a ResourceKey<Image>.
            FrozenResource resource
            {
                .Key=key,
                .Kind=ResourceKind::Image,
                .Origin=ResourceOrigin::Imported,
                .DeclarationIndex=static_cast<int32_t>(context.Graph.Imports.size()),
                .Where=decl.Where
            };

            context.Graph.Resources.emplace_back(resource);
            context.Graph.Imports.emplace_back(decl.Value);
        }

        for (const DeclarationRecord<BufferImportDeclaration>& decl : context.Record.BufferImports)
        {
            const int32_t resourceIndex = static_cast<int32_t>(context.Graph.Resources.size());
            const KeyRef key = decl.Value.Key.ToRef();

            if (!Publish(context, key, KeyClass::Buffer, resourceIndex, decl.Where))
            {
                continue;
            }

            FrozenResource resource
            {
                .Key=key,
                .Kind=ResourceKind::Buffer,
                .Origin=ResourceOrigin::Imported,
                .DeclarationIndex=static_cast<int32_t>(context.Graph.BufferImports.size()),
                .Where=decl.Where
            };

            context.Graph.Resources.emplace_back(resource);
            context.Graph.BufferImports.emplace_back(decl.Value);
        }
    }

    // Fork 3: the struct holds every range, and only a whole plane, with the derived format, is built
    bool IsWholePlane(const ImageViewDeclaration& view)
    {
        return view.FirstMip == 0 && view.MipCount == k_AllMips && view.FirstLayer == 0 &&
               view.LayerCount == k_AllLayers && view.Format == k_NoTextureFormat;
    }

    void PublishViews(FreezeContext& context)
    {
        for (const DeclarationRecord<ImageViewDeclaration>& decl : context.Record.Views)
        {
            const KeyRef key = decl.Value.Key.ToRef();
            const KeyRef parentKey = decl.Value.Of.ToRef();
            const auto found = context.Keys.find(parentKey.Hash);

            if (found == context.Keys.end())
            {
                Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM103, decl.Where);
                diag.Resource = parentKey;
                context.Sink.Report(diag);
                continue;
            }

            // copied: Publish below can rehash the table
            const KeyEntry parent = found->second;

            if (parent.Class != KeyClass::Image || parent.View >= 0)
            {
                Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM117, decl.Where);
                diag.OtherWhere = parent.Where;
                diag.Resource = parentKey;
                context.Sink.Report(diag);
                continue;
            }

            if (!IsWholePlane(decl.Value))
            {
                Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM118, decl.Where);
                diag.Resource = key;
                context.Sink.Report(diag);
                continue;
            }

            const lodestone::TextureFormat parentFormat = ImageFormatOf(context.Graph, context.Graph.Resources[parent.Index]);

            if (PlaneFormatOf(parentFormat, decl.Value.Plane) == k_NoTextureFormat)
            {
                ReportOutOfRange(context, "Plane", decl.Value.Plane, decl.Where);
                continue;
            }

            const int32_t viewIndex = static_cast<int32_t>(context.Graph.Views.size());

            if (!Publish(context, key, KeyClass::Image, parent.Index, decl.Where))
            {
                continue;
            }

            context.Keys[key.Hash].View = viewIndex;
            context.Graph.Views.push_back(FrozenView
            {
                .Key = key,
                .Parent = ResourceIndex{ parent.Index },
                .Plane = decl.Value.Plane,
                .Where = decl.Where,
            });
        }
    }

    void PublishAnchors(FreezeContext& context)
    {
        for (const AnchorDeclarationRecord& decl : context.Record.Anchors)
        {
            const int32_t anchorIndex = static_cast<int32_t>(context.Graph.Anchors.size());

            if (!Publish(context, decl.Anchor, KeyClass::Anchor, anchorIndex, decl.Where))
            {
                continue;
            }

        context.Graph.Anchors.emplace_back(
            decl.Anchor, AnchorOrigin::Declared, SequenceIndex{}, -1, decl.Where);
        }
    }

    void PublishFrameTargets(FreezeContext& context)
    {
        for (const FrameTargetImportRecord& decl : context.Record.FrameTargets)
        {
            const int32_t targetIndex = static_cast<int32_t>(context.Graph.FrameTargets.size());

            if (!Publish(context, decl.Target, KeyClass::FrameTarget, targetIndex, decl.Where))
            {
                continue;
            }

            context.Graph.FrameTargets.emplace_back(decl.Target, decl.Where);
        }
    }

    void PublishExposedAnchors(FreezeContext& context,
                        const SequenceRecord& sequence_record,
                        SequenceIndex sequence_index,
                        FrozenSequence& sequence)
    {
        for (const ExposedAnchorRecord& exposed : sequence_record.ExposedAnchors)
        {
            if (SplitsParallelScope(sequence_record, exposed.Position))
            {
                Diagnostic diagnostic = MakeDiagnostic(DiagnosticCode::LM127, exposed.Where);
                diagnostic.Resource = exposed.Anchor;
                context.Sink.Report(diagnostic);
            }

            const AnchorIndex anchorIndex{ static_cast<int32_t>(context.Graph.Anchors.size()) };

            if (!Publish(context, exposed.Anchor, KeyClass::Anchor, anchorIndex.Value, exposed.Where))
            {
                continue;
            }

        context.Graph.Anchors.emplace_back(
            exposed.Anchor, AnchorOrigin::Exposed, sequence_index, exposed.Position, exposed.Where);
            sequence.ExposedAnchors.push_back(anchorIndex);
        }
    }

    void PublishSequences(FreezeContext& context)
    {
        for (const SequenceRecord& decl : context.Record.Sequences)
        {
            const SequenceIndex sequenceIndex{ static_cast<int32_t>(context.Graph.Sequences.size()) };

            if (!Publish(context, decl.Key, KeyClass::Sequence, sequenceIndex.Value, decl.Where))
            {
                continue;
            }

            FrozenSequence sequence{};
            sequence.Key = decl.Key;
            sequence.Where = decl.Where;

            PublishExposedAnchors(context, decl, sequenceIndex, sequence);
            context.Graph.Sequences.push_back(std::move(sequence));
        }
    }

    std::vector<PassSource> CollectPasses(const GraphRecord& record)
    {
        // Collect all top-level passes first
        auto passSrcFromRecord =
        [&](const PassRecord& pass) -> PassSource
        {
            return PassSource{ .Pass = &pass, .Sequence = {}, .PositionInSequence = -1 };
        };

        std::vector<PassSource> sources = std::views::transform(record.Passes, passSrcFromRecord) |
                                            std::ranges::to<std::vector<PassSource>>();
        
        // Then, collect the nested passes - those within a sequence. Each nested pass is associated with it's
        // sequence via the index of the sequence within the GraphRecord::Sequences vector. This allows us to
        // later reconstruct ordering, as we also give each nested pass its position within the sequence. From
        // this, we will sort all passes on the declaration order, which has been set by `GraphBuilder` when
        // commit dispatches or sequences. (and we get that bc each `PassSource` contains a pointer to the
        // original `PassRecord`, which has its `DeclarationOrder` set correctly)
        for (int32_t sequence = 0; sequence < std::ssize(record.Sequences); ++sequence)
        {
            const std::vector<PassRecord>& passes = record.Sequences[sequence].Passes;

            for (int32_t position = 0; position < std::ssize(passes); ++position)
            {
                sources.push_back(PassSource{ .Pass = &passes[position],
                                                .Sequence = SequenceIndex{ sequence },
                                                .PositionInSequence = position });
            }
        }

        std::ranges::sort(sources, EarlierDeclared);
        return sources;
    }

    void PublishPasses(FreezeContext& context, const std::vector<PassSource>& sources)
    {
        for (int32_t passIndex = 0; passIndex < std::ssize(sources); ++passIndex)
        {
            const PassRecord& pass = *sources[passIndex].Pass;
            Publish(context, pass.Key, KeyClass::Pass, passIndex, pass.Where);
        }
    }

    namespace
    {

        bool SplitsParallelScope(const SequenceRecord& sequence, int32_t position)
        {
            if (position <= 0 || std::cmp_greater_equal(position, sequence.Passes.size()))
            {
                return false;
            }

            const PassRecord& before = sequence.Passes[position - 1];
            const PassRecord& after = sequence.Passes[position];
            return before.ParallelScope >= 0 && before.ParallelScope == after.ParallelScope;
        }

    }

}
