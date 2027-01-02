#pragma once
#ifndef DIAMOND_DOGS_LOOM_FROZEN_GRAPH_HPP
#define DIAMOND_DOGS_LOOM_FROZEN_GRAPH_HPP
#include "Declarations.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomKeys.hpp"
#include "PassStatements.hpp"
#include "Records.hpp"
#include "utility/Delegate.hpp"
#include <cstdint>
#include <optional>
#include <source_location>
#include <string>
#include <vector>

// Freeze's output, and the Resolve stage's input. Freeze reads a GraphRecord, checks that it refers to itself
// correctly (LM101-LM109), and writes this. Rules for everything here:
//  - Every key a record named is resolved to an index into one of the tables below. Later stages compare integers,
//    never names or hashes.
//  - The tables own copies of what they need. A FrozenGraph does not point into the GraphRecord, so the builder can
//    be destroyed after Freeze.
//  - Statements that the records held as vectors so Freeze could count them (shader, dispatch) are single values here:
//    Freeze has checked that there was exactly one.
//  - Freeze does not order anything. An anchor cycle is the Order stage's error (LM501), not Freeze's.
namespace loom
{

    // An index into one table of a FrozenGraph. The tag stops a pass index from being used as a resource index.
    template<typename Tag>
    struct FrozenIndex
    {
        int32_t Value{ -1 };

        [[nodiscard]] constexpr bool IsValid() const noexcept
        {
            return Value >= 0;
        }

        constexpr bool operator==(const FrozenIndex&) const noexcept = default;
    };

    using ResourceIndex = FrozenIndex<struct ResourceIndexTag>;
    using FrameTargetIndex = FrozenIndex<struct FrameTargetIndexTag>;
    using AnchorIndex = FrozenIndex<struct AnchorIndexTag>;
    using PassIndex = FrozenIndex<struct PassIndexTag>;
    using SequenceIndex = FrozenIndex<struct SequenceIndexTag>;

    // Freeze puts the two built-in anchors first, so every graph has them at these indices.
    inline constexpr AnchorIndex k_BeginFrameAnchorIndex{ 0 };
    inline constexpr AnchorIndex k_EndFrameAnchorIndex{ 1 };

    // Resources

    enum class ResourceOrigin : uint8_t
    {
        Invalid = 0,
        Declared = 1,       // Declare(Buffer, Image or Sampler declaration): the graph creates it
        Imported = 2        // Import(...): Supply gives it to the graph after Realize
    };

    // One row for every resource key, whatever its kind, so a bind needs one index only. DeclarationIndex points into
    // the table that Kind and Origin select: Buffers, Images, Samplers, Imports (images) or BufferImports.
    struct FrozenResource
    {
        KeyRef Key;
        ResourceKind Kind{ ResourceKind::Invalid };
        ResourceOrigin Origin{ ResourceOrigin::Invalid };
        int32_t DeclarationIndex{ -1 };
        std::source_location Where;
    };

    struct FrozenImage
    {
        ImageDeclaration Declaration;
        FrameTargetIndex ExtentTarget;      // valid only when Declaration.Extent.Kind is Target
        std::source_location Where;
    };

    // A view (ImageViewDeclaration). Not a resource row: a bind of the view key resolves to Parent, with View set.
    struct FrozenView
    {
        KeyRef Key;
        ResourceIndex Parent;
        int32_t Plane{ -1 };
        std::source_location Where;
    };

    struct FrozenFrameTarget
    {
        KeyRef Key;
        std::source_location Where;
    };

    struct FrozenOutput
    {
        FrameTargetIndex Target;
        OutputFallback OnSkip;
        std::source_location Where;
    };

    // Anchors

    enum class AnchorOrigin : uint8_t
    {
        Invalid = 0,
        Builtin = 1,        // BeginFrameAnchor and EndFrameAnchor
        Declared = 2,       // GraphBuilder::DeclareAnchor
        Exposed = 3         // SequenceBuilder::ExposeAnchor
    };

    struct FrozenAnchor
    {
        KeyRef Key;
        AnchorOrigin Origin{ AnchorOrigin::Invalid };

        // Exposed anchors only: the sequence, and the anchor's position in it (see ExposedAnchorRecord::Position).
        SequenceIndex Sequence;
        int32_t Position{ -1 };

        std::source_location Where;         // empty for a built-in anchor
    };

    struct FrozenAnchorUse
    {
        AnchorIndex Anchor;
        std::source_location Where;
    };

    struct FrozenAnchorOrder
    {
        AnchorIndex Earlier;
        AnchorIndex Later;
        std::source_location Where;
    };

    // Passes

    // Where a bind's key came from, for explain
    enum class BindSource : uint8_t
    {
        Bind = 0,           // an explicit Bind
        ByName,             // BindByName: the key "<prefix><binding name>"
        SameAsRootBind,     // BindByName of a SameAs binding: the key of its root's bind in the same pass
        SameAsRootKey       // BindByName of a SameAs binding with no root bind in the pass: the key "<prefix><root>"
    };

    struct FrozenBind
    {
        std::string BindingName;
        ResourceIndex Resource;
        ResourceKind Kind;
        BindNarrowing Narrowing;
        int32_t View{ -1 };                 // FrozenGraph::Views, when the bind names a view of Resource
        bool Previous{ false };
        bool FrameStart{ false };
        // BindByName found no key of this name. Bind resolves it from the shader: skipped when the selected variant
        // has no such binding, the root's key for a SameAs binding, LM103 otherwise. Resource is invalid until then.
        bool Deferred{ false };
        std::string DeferredKey;            // prefix + binding name, for the LM103 text
        BindSource Source{ BindSource::Bind };
        // BindArray: Resource is the filler, Elements the row of each array element (invalid when its key is not)
        bool Array{ false };
        std::vector<ResourceIndex> Elements;
        std::source_location Where;
    };

    struct FrozenDispatch
    {
        DispatchForm Form;
        ResourceIndex Resource;             // ThreadsOver: the image. Indirect: the argument buffer. Threads: invalid.
        int32_t View{ -1 };                 // ThreadsOver a view: FrozenGraph::Views; the threads cover the view
        int32_t X{ -1 };
        int32_t Y{ -1 };
        int32_t Z{ -1 };
        int64_t ArgumentOffset{ 0 };        // Indirect only
        std::source_location Where;
    };

    struct FrozenDraw
    {
        DrawForm Form{ DrawForm::Invalid };
        ResourceIndex Arguments;            // DrawIndirect and DrawIndirectCount
        int64_t ArgumentOffset{ 0 };
        ResourceIndex Count;                // DrawIndirectCount only
        int64_t CountOffset{ 0 };
        int32_t MaxDraws{ -1 };             // DrawIndirectCount only
        int32_t VertexOrIndexCount{ -1 };
        int32_t InstanceCount{ -1 };
        int32_t FirstVertexOrIndex{ -1 };
        int32_t FirstInstance{ -1 };
        int32_t VertexOffset{ k_UnsetVertexOffset };
        int32_t GroupCountX{ -1 };          // DrawMeshTasks only
        int32_t GroupCountY{ -1 };
        int32_t GroupCountZ{ -1 };
        std::source_location Where;
    };

    // Exactly one of Image and FrameTarget is valid, as TargetKind says.
    struct FrozenColorTarget
    {
        int32_t Slot{ -1 };
        TargetKind Kind{ TargetKind::Invalid };
        ResourceIndex Image;
        FrameTargetIndex FrameTarget;
        ColorLoad Load;
        AttachmentStore Store{ AttachmentStore::Invalid };
        BlendMode Blend{ BlendMode::Invalid };
        std::source_location Where;
    };

    // Image is invalid when the draw has no depth target.
    struct FrozenDepthTarget
    {
        ResourceIndex Image;
        DepthLoad Load;
        AttachmentStore Store{ AttachmentStore::Invalid };
        CompareOp Compare{ CompareOp::Invalid };
        DepthWrite Write{ DepthWrite::Invalid };
        std::source_location Where;
    };

    struct FrozenVertexBuffer
    {
        int32_t Slot{ -1 };
        ResourceIndex Buffer;
        std::source_location Where;
    };

    // Buffer is invalid when the draw has no index buffer.
    struct FrozenIndexBuffer
    {
        ResourceIndex Buffer;
        IndexType Type{ IndexType::Invalid };
        std::source_location Where;
    };

    // A Record pass's use. For an image, exactly one of Resource and FrameTarget is valid, as Target says.
    struct FrozenUse
    {
        ResourceKind Kind{ ResourceKind::Invalid };
        TargetKind Target{ TargetKind::Invalid };
        ResourceIndex Resource;
        FrameTargetIndex FrameTarget;
        ResourceAccess Access{ ResourceAccess::Invalid };
        ImageUse AsImage{ ImageUse::Invalid };
        BufferUse AsBuffer{ BufferUse::Invalid };
        std::source_location Where;
    };

    // RunIf. Buffer is invalid when the pass has no predicate.
    struct FrozenPredicate
    {
        ResourceIndex Buffer;
        int64_t Offset{ 0 };
        PredicateSense Sense{ PredicateSense::Invalid };
        std::source_location Where;
    };

    // One row for every pass kind. The fields that belong to another kind keep their invalid values.
    struct FrozenPass
    {
        KeyRef Key;
        PassKind Kind;
        RunPolicy Policy;
        QueueAffinity Affinity;
        std::source_location Where;

        // Freeze sorts the passes by declaration order, so a pass's index in FrozenGraph::Passes equals its
        // DeclarationOrder. The Order stage breaks ties with it (Q3c).
        int32_t DeclarationOrder{ -1 };

        // A pass inside a sequence: the sequence, and the pass's place in it. A top-level pass: invalid and -1.
        SequenceIndex Sequence;
        int32_t PositionInSequence{ -1 };

        ShaderRecord Shader;
        std::vector<PinRecord> Pins;
        std::vector<FrozenAnchorUse> After;
        std::vector<FrozenAnchorUse> Before;
        std::vector<FrozenBind> Binds;
        std::vector<ParamsRecord> Params;

        // Dispatch passes
        FrozenDispatch Dispatch;

        // Draw passes
        FrozenDraw Draw;
        std::vector<FrozenColorTarget> Colors;
        FrozenDepthTarget Depth;
        RasterState Raster;                 // RasterState's defaults when the draw stated none
        std::vector<FrozenVertexBuffer> VertexBuffers;
        FrozenIndexBuffer Index;

        // Record passes: Uses. Dispatch and draw passes: ReadsByHandle, each one a sampled read of an image
        std::vector<FrozenUse> Uses;

        // Record passes
        Delegate<void(RecordContext&)> Recorder;

        FrozenPredicate Predicate;

        std::vector<KeyRef> Groups;         // SequenceBuilder::OpenGroup
        KeyRef Family;                      // AddIterated: the family's base key; empty otherwise
        int32_t FamilyIndex{ -1 };
        int32_t ParallelScope{ -1 };        // PassRecord::ParallelScope: an index in the pass's own sequence
    };

    enum class TriggerSetKind : uint8_t
    {
        Invalid = 0,
        Sequence = 1,
        Group = 2,
        Family = 3
    };

    // The passes that one Trigger call fires: the OnTrigger passes of a sequence, a pass group or an AddIterated
    // family, in declaration order. Can be empty: a sequence with no OnTrigger pass.
    struct FrozenTriggerSet
    {
        KeyRef Key;
        TriggerSetKind Kind{ TriggerSetKind::Invalid };
        std::vector<int32_t> Passes;
        int32_t MemberCount{ 0 };           // every member, whatever its policy
    };

    // A sequence's passes are contiguous in FrozenGraph::Passes, in source order, because the builder gives them
    // consecutive declaration orders when the sequence commits.
    struct FrozenSequence
    {
        KeyRef Key;
        std::source_location Where;

        std::vector<FrozenAnchorUse> After;
        std::vector<FrozenAnchorUse> Before;
        PassIndex FirstPass;
        int32_t PassCount{ -1 };
        std::vector<AnchorIndex> ExposedAnchors;
    };

    struct FrozenGraph
    {
        std::string Name;
        std::string ShaderLibraryName;

        std::vector<PinRecord> Pins;        // graph pins; Freeze has checked that no axis is pinned twice (LM108)

        std::vector<FrozenResource> Resources;
        std::vector<BufferDeclaration> Buffers;
        std::vector<FrozenImage> Images;
        std::vector<SamplerDeclaration> Samplers;
        std::vector<ImportDeclaration> Imports;
        std::vector<BufferImportDeclaration> BufferImports;
        std::vector<FrozenView> Views;
        std::vector<FrozenFrameTarget> FrameTargets;
        std::vector<FrozenOutput> Outputs;

        std::vector<FrozenAnchor> Anchors;  // the two built-in anchors first
        std::vector<FrozenAnchorOrder> AnchorOrders;

        std::vector<FrozenPass> Passes;     // every pass, top-level and nested, in declaration order
        std::vector<FrozenSequence> Sequences;
        std::vector<FrozenTriggerSet> TriggerSets;
    };

    // Reports every Freeze error it finds, not only the first one. Returns no graph when it reported an error.
    [[nodiscard]] std::optional<FrozenGraph> Freeze(const GraphRecord& record, DiagnosticSink& sink);

    // An image row's format: a declared image states it, and an imported one promises it in its expectation.
    [[nodiscard]] lodestone::TextureFormat ImageFormatOf(const FrozenGraph& frozen, const FrozenResource& row);

}

#endif // !DIAMOND_DOGS_LOOM_FROZEN_GRAPH_HPP
