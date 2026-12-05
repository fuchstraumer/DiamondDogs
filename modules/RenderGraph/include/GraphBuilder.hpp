#pragma once
#ifndef DIAMOND_DOGS_LOOM_GRAPH_BUILDER_HPP
#define DIAMOND_DOGS_LOOM_GRAPH_BUILDER_HPP
#include "LoomKeys.hpp"
#include "Declarations.hpp"
#include "Iteration.hpp"
#include "PassBuilders.hpp"
#include "PathListBuilder.hpp"
#include "SequenceBuilder.hpp"
#include <memory>
#include <string_view>
#include <source_location>
#include <utility>

namespace loom
{
    struct GraphRecord;

    /**
     * @brief GraphBuilder is responsible for constructing the rendering graph.
     *
     * It allows declaring resources, importing external targets, defining outputs, and specifying the
     * execution order of passes and sequences. Every function uses a default constructed source_location
     * so that when the graph is built, reports about where it breaks are trivially tracked back to the
     * causative source code location.
     */
    class GraphBuilder
    {
    public:
        GraphBuilder(std::string_view name, std::string_view shader_library_name);
        ~GraphBuilder();

        GraphBuilder(const GraphBuilder&) = delete;
        GraphBuilder& operator=(const GraphBuilder&) = delete;
        GraphBuilder(GraphBuilder&&) noexcept;
        GraphBuilder& operator=(GraphBuilder&&) noexcept;

        void Pin(std::string_view axis_name, AxisValue value,
                 std::source_location where = std::source_location::current());
        void Declare(const BufferDeclaration& declaration,
                     std::source_location where = std::source_location::current());
        void Declare(const ImageDeclaration& declaration,
                     std::source_location where = std::source_location::current());
        void Declare(const SamplerDeclaration& declaration,
                     std::source_location where = std::source_location::current());
        // A view of part of an image that this graph declares or imports. Not in a path: a path declares no views yet.
        void Declare(const ImageViewDeclaration& declaration,
                     std::source_location where = std::source_location::current());
        void Import(const ImportDeclaration& declaration,
                    std::source_location where = std::source_location::current());
        void Import(const BufferImportDeclaration& declaration,
                    std::source_location where = std::source_location::current());
        // The FrameTarget object itself goes to Realize, so Compile stays pure (T2, correction 2).
        void Import(FrameTargetKey target,
                    std::source_location where = std::source_location::current());
        void Output(const OutputDeclaration& declaration,
                    std::source_location where = std::source_location::current());

        // Declares two resources, "<key>.0" and "<key>.1", from one declaration, for passes that take turns reading one
        // and writing the other (Iteration.hpp). Each member keeps its own lifetime, so the memory of either can alias
        // like any other resource. A member cannot have history: HistoryDepth must be 0, and no pass may read it with
        // BindPrevious (LM121).
        [[nodiscard]] PingPong<Buffer> DeclarePingPong(const BufferDeclaration& declaration,
                                                       std::source_location where = std::source_location::current());
        [[nodiscard]] PingPong<Image> DeclarePingPong(const ImageDeclaration& declaration,
                                                      std::source_location where = std::source_location::current());
        // As DeclarePingPong, with `count` members (at least 2, LM109)
        [[nodiscard]] ResourceRing<Buffer> DeclareRing(const BufferDeclaration& declaration, uint32_t count,
                                                       std::source_location where = std::source_location::current());
        [[nodiscard]] ResourceRing<Image> DeclareRing(const ImageDeclaration& declaration, uint32_t count,
                                                      std::source_location where = std::source_location::current());

        void DeclareAnchor(AnchorKey anchor,
                           std::source_location where = std::source_location::current());
        void OrderAnchors(AnchorKey earlier, AnchorKey later,
                          std::source_location where = std::source_location::current());

        // `where` is forwarded into the child builder, so Freeze points at the caller, not at this header (S4).
        template<typename Build>
        void AddDispatch(PassKey pass, RunPolicy run_policy, QueueAffinity queue_affinity, Build&& build,
                         std::source_location where = std::source_location::current())
        {
            DispatchBuilder builder{ pass, run_policy, queue_affinity, where };
            std::forward<Build>(build)(builder);
            commitPass(builder);
        }

        template<typename Build>
        void AddDraw(PassKey pass, RunPolicy run_policy, QueueAffinity queue_affinity, Build&& build,
                     std::source_location where = std::source_location::current())
        {
            DrawBuilder builder{ pass, run_policy, queue_affinity, where };
            std::forward<Build>(build)(builder);
            commitPass(builder);
        }

        template<typename Build>
        void AddRecord(PassKey pass, RunPolicy run_policy, QueueAffinity queue_affinity, Build&& build,
                       std::source_location where = std::source_location::current())
        {
            RecordBuilder builder{ pass, run_policy, queue_affinity, where };
            std::forward<Build>(build)(builder);
            commitPass(builder);
        }

        template<typename Build>
        void AddSequence(SequenceKey sequence, Build&& build,
                         std::source_location where = std::source_location::current())
        {
            SequenceBuilder builder{ *this, sequence, where };
            std::forward<Build>(build)(builder);
            commitSequence(builder);
        }

        // Step 5: alternative bodies, one per device tier. The lambda gets a PathListBuilder; Compile keeps the first
        // path that the device satisfies (or the one CompileInputs::ForcedPaths names).
        template<typename Build>
        void AddPaths(PathListKey list, Build&& build, std::source_location where = std::source_location::current())
        {
            PathListBuilder builder{ list, where };
            std::forward<Build>(build)(builder);
            commitPaths(builder);
        }

        // What the builder recorded, for Freeze and for tests. GraphRecord is defined in src/Records.hpp.
        [[nodiscard]] const GraphRecord& Record() const noexcept;

    private:
        friend uint32_t detail::NextFamilyId(GraphBuilder& graph);

        // The committers take the child builder, not its record: the records are incomplete in this header.
        void commitPass(PassBuilder& pass);
        void commitSequence(SequenceBuilder& sequence);
        void commitPaths(PathListBuilder& paths);

        std::unique_ptr<GraphRecord> record;
    };
}

#endif // !DIAMOND_DOGS_LOOM_GRAPH_BUILDER_HPP
