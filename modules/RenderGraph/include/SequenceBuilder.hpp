#pragma once
#ifndef DIAMOND_DOGS_LOOM_SEQUENCE_BUILDER_HPP
#define DIAMOND_DOGS_LOOM_SEQUENCE_BUILDER_HPP
#include "Declarations.hpp"
#include "Iteration.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include <cstdint>
#include <memory>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace loom
{

    struct SequenceRecord;
    class GraphBuilder;
    class SequenceBuilder;

    // The scope that SequenceBuilder::OpenGroup returns. Each pass that the sequence adds while the scope is open joins
    // the group. The scope closes when it is destroyed, or earlier with Close(). Scopes can nest, and a pass joins every
    // group that is open.
    class [[nodiscard]] PassGroupScope
    {
    public:
        ~PassGroupScope();

        PassGroupScope(const PassGroupScope&) = delete;
        PassGroupScope& operator=(const PassGroupScope&) = delete;
        PassGroupScope(PassGroupScope&&) = delete;
        PassGroupScope& operator=(PassGroupScope&&) = delete;

        // Closes the group now. A second call does nothing.
        void Close() noexcept;

        // ShaderPassBuilder::RunIf for each pass that this scope adds after the call, until it closes. Call it right
        // after OpenGroup to predicate the whole group. A pass inside two predicated scopes, or with its own RunIf too,
        // is LM113; a Record pass is LM122.
        void RunIf(ResourceKey<Buffer> predicate, int64_t byte_offset, PredicateSense sense,
                   std::source_location where = std::source_location::current());

    private:
        friend class SequenceBuilder;

        PassGroupScope(SequenceBuilder& sequence, KeyRef group, int32_t scope) noexcept;

        SequenceBuilder* sequence{ nullptr };
        KeyRef group;
        int32_t scope{ -1 };        // SequenceBuilder::OpenGroupEntry::Scope
    };

    // The scope that SequenceBuilder::PauseGroups returns. While it is open, the passes that the sequence adds join no
    // group, whatever group scopes are open. It ends when it is destroyed, or earlier with Resume(). Pauses nest.
    class [[nodiscard]] GroupPause
    {
    public:
        ~GroupPause();

        GroupPause(const GroupPause&) = delete;
        GroupPause& operator=(const GroupPause&) = delete;
        GroupPause(GroupPause&&) = delete;
        GroupPause& operator=(GroupPause&&) = delete;

        // Ends the pause now. A second call does nothing.
        void Resume() noexcept;

    private:
        friend class SequenceBuilder;

        explicit GroupPause(SequenceBuilder& sequence) noexcept;

        SequenceBuilder* sequence{ nullptr };
    };

    // The scope that SequenceBuilder::OpenParallel returns. The passes that the sequence adds while it is open are
    // independent of each other. It closes when it is destroyed, or earlier with Close(). A nested scope joins the
    // outer one.
    class [[nodiscard]] ParallelScope
    {
    public:
        ~ParallelScope();

        ParallelScope(const ParallelScope&) = delete;
        ParallelScope& operator=(const ParallelScope&) = delete;
        ParallelScope(ParallelScope&&) = delete;
        ParallelScope& operator=(ParallelScope&&) = delete;

        // Closes the scope now. A second call does nothing.
        void Close() noexcept;

    private:
        friend class SequenceBuilder;

        explicit ParallelScope(SequenceBuilder& sequence) noexcept;

        SequenceBuilder* sequence{ nullptr };
    };

    // The builder an AddSequence lambda receives. Its passes run in source order: the Order stage chains each pass to
    // the next (Q3d), except inside a ParallelScope. An exposed anchor sits between the pass added before it and the
    // pass added after it.
    class SequenceBuilder
    {
    public:
        ~SequenceBuilder();

        SequenceBuilder(const SequenceBuilder&) = delete;
        SequenceBuilder& operator=(const SequenceBuilder&) = delete;
        SequenceBuilder(SequenceBuilder&&) = delete;
        SequenceBuilder& operator=(SequenceBuilder&&) = delete;

        void After(AnchorKey anchor, std::source_location where = std::source_location::current());
        void Before(AnchorKey anchor, std::source_location where = std::source_location::current());
        void ExposeAnchor(AnchorKey anchor, std::source_location where = std::source_location::current());
        // The key prefix of BindByName in this sequence's dispatch and draw passes ("Planet." binds "Owners" to the
        // key "Planet.Owners"). Applies to the passes added after the call.
        void SetBindPrefix(std::string_view prefix);

        // Every pass added while the returned scope is open joins `group`. Graph::Trigger(group) fires the group's
        // OnTrigger passes. A group can span sequences: open it in each.
        [[nodiscard]] PassGroupScope OpenGroup(PassGroupKey group);
        // While the returned pause is open, added passes join no group: for a pass that sits between group members
        // but must not fire with them (a debug dump with its own trigger). The open group scopes stay open.
        [[nodiscard]] GroupPause PauseGroups();
        // The passes added while the returned scope is open can run at the same time on the GPU. All of them run after
        // the pass before the scope, and before the pass after it. Two of them that share a resource that either one
        // writes are LM502. An anchor exposed between two of them is LM127.
        [[nodiscard]] ParallelScope OpenParallel();

        // `where` is forwarded into the pass builder, so Freeze points at this call, not at this header (S4).
        template<typename Build>
        void AddDispatch(PassKey pass, RunPolicy run_policy, QueueAffinity queue_affinity, Build&& build,
                         std::source_location where = std::source_location::current())
        {
            DispatchBuilder builder{ pass, run_policy, queue_affinity, where };
            builder.bindPrefix = bindPrefix;
            std::forward<Build>(build)(builder);
            commitPass(builder);
        }

        // A family of `count` dispatch passes that run one after another, keyed "<pass>.0" to "<pass>.<count - 1>".
        // `build(DispatchBuilder&, const Iteration&)` runs once for each pass. Graph::Trigger(pass) fires the whole
        // family. The count is fixed when the graph is built: a new count needs a new compile.
        template<typename Build>
        void AddIterated(PassKey pass, uint32_t count, RunPolicy run_policy, QueueAffinity queue_affinity, Build&& build,
                         std::source_location where = std::source_location::current())
        {
            const uint32_t family = beginFamily(pass, count, where);

            for (uint32_t index = 0u; index < count; ++index)
            {
                DispatchBuilder builder{ iterationKey(pass, index), run_policy, queue_affinity, where };
                builder.bindPrefix = bindPrefix;
                const Iteration iteration{ .Index = index, .Count = count, .Family = family };
                build(builder, iteration);
                commitIteration(builder, pass, index);
            }
        }

        template<typename Build>
        void AddDraw(PassKey pass, RunPolicy run_policy, QueueAffinity queue_affinity, Build&& build,
                     std::source_location where = std::source_location::current())
        {
            DrawBuilder builder{ pass, run_policy, queue_affinity, where };
            builder.bindPrefix = bindPrefix;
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

    private:
        friend class GraphBuilder;
        friend class PassGroupScope;
        friend class GroupPause;
        friend class ParallelScope;

        SequenceBuilder(GraphBuilder& graph, SequenceKey sequence, std::source_location where);

        // Takes the builder, not its record: PassRecord is incomplete here, so its unique_ptr must not be destroyed in
        // this header.
        void commitPass(PassBuilder& pass);
        void commitIteration(PassBuilder& pass, PassKey family, uint32_t index);
        // Records the family and returns its Iteration::Family value.
        [[nodiscard]] uint32_t beginFamily(PassKey family, uint32_t count, std::source_location where);
        // "<family>.<index>", kept by the graph (CC-R5)
        [[nodiscard]] PassKey iterationKey(PassKey family, uint32_t index);
        void closeGroup(int32_t scope) noexcept;
        void closeParallel() noexcept;
        void setGroupPredicate(int32_t scope, KeyRef predicate, int64_t byte_offset, PredicateSense sense,
                               std::source_location where) noexcept;

        [[nodiscard]] std::unique_ptr<SequenceRecord> takeRecord() noexcept;

        // One open PassGroupScope. Scope tells nested scopes of one group apart. Predicate is empty until the scope's
        // RunIf.
        struct OpenGroupEntry
        {
            KeyRef Group;
            int32_t Scope{ -1 };
            KeyRef Predicate;
            int64_t PredicateOffset{ -1 };
            PredicateSense Sense{ PredicateSense::Invalid };
            std::source_location PredicateWhere;
        };

        GraphBuilder* graph{ nullptr };
        std::unique_ptr<SequenceRecord> record;
        std::string bindPrefix;
        std::vector<OpenGroupEntry> openGroups;
        int32_t nextScope{ 0 };
        int32_t pauseDepth{ 0 };        // open GroupPause scopes; above 0, no pass joins a group
        int32_t parallelDepth{ 0 };     // open ParallelScopes; above 0, a pass joins parallelScope
        int32_t parallelScope{ -1 };    // the index of the latest outermost ParallelScope in this sequence
    };

}

#endif // !DIAMOND_DOGS_LOOM_SEQUENCE_BUILDER_HPP
