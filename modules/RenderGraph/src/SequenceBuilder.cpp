#include "SequenceBuilder.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "Records.hpp"
#include <algorithm>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace loom
{

    PassGroupScope::PassGroupScope(SequenceBuilder& sequence, KeyRef group, int32_t scope) noexcept
        : sequence{ &sequence }, group{ group }, scope{ scope }
    {
    }

    PassGroupScope::~PassGroupScope()
    {
        Close();
    }

    void PassGroupScope::Close() noexcept
    {
        if (sequence == nullptr)
        {
            return;
        }

        sequence->closeGroup(scope);
        sequence = nullptr;
    }

    // A closed scope adds no more passes, so its RunIf has nothing to apply to
    void PassGroupScope::RunIf(ResourceKey<Buffer> predicate, int64_t byte_offset, PredicateSense sense,
                               std::source_location where)
    {
        if (sequence == nullptr)
        {
            return;
        }

        sequence->setGroupPredicate(scope, predicate.ToRef(), byte_offset, sense, where);
    }

    GroupPause::GroupPause(SequenceBuilder& sequence) noexcept : sequence{ &sequence }
    {
    }

    GroupPause::~GroupPause()
    {
        Resume();
    }

    void GroupPause::Resume() noexcept
    {
        if (sequence == nullptr)
        {
            return;
        }

        --sequence->pauseDepth;
        sequence = nullptr;
    }

    ParallelScope::ParallelScope(SequenceBuilder& sequence) noexcept : sequence{ &sequence }
    {
    }

    ParallelScope::~ParallelScope()
    {
        Close();
    }

    void ParallelScope::Close() noexcept
    {
        if (sequence == nullptr)
        {
            return;
        }

        sequence->closeParallel();
        sequence = nullptr;
    }

    SequenceBuilder::SequenceBuilder(GraphBuilder& graph, SequenceKey sequence, std::source_location where)
        : graph{ &graph }, record{ std::make_unique<SequenceRecord>() }
    {
        record->Key = sequence.ToRef();
        record->Where = where;
    }

    SequenceBuilder::~SequenceBuilder() = default;

    void SequenceBuilder::After(AnchorKey anchor, std::source_location where)
    {
        record->After.push_back(AnchorUseRecord{ .Anchor = anchor.ToRef(), .Where = where });
    }

    void SequenceBuilder::Before(AnchorKey anchor, std::source_location where)
    {
        record->Before.push_back(AnchorUseRecord{ .Anchor = anchor.ToRef(), .Where = where });
    }

    void SequenceBuilder::ExposeAnchor(AnchorKey anchor, std::source_location where)
    {
        ExposedAnchorRecord exposed{};
        exposed.Anchor = anchor.ToRef();
        exposed.Position = static_cast<int32_t>(record->Passes.size());
        exposed.Where = where;
        record->ExposedAnchors.push_back(exposed);
    }

    void SequenceBuilder::SetBindPrefix(std::string_view prefix)
    {
        bindPrefix = std::string{ prefix };
    }

    PassGroupScope SequenceBuilder::OpenGroup(PassGroupKey group)
    {
        const int32_t scope = nextScope++;
        openGroups.push_back(OpenGroupEntry{ .Group = group.ToRef(), .Scope = scope });
        return PassGroupScope{ *this, group.ToRef(), scope };
    }

    GroupPause SequenceBuilder::PauseGroups()
    {
        ++pauseDepth;
        return GroupPause{ *this };
    }

    ParallelScope SequenceBuilder::OpenParallel()
    {
        if (parallelDepth == 0)
        {
            ++parallelScope;
        }

        ++parallelDepth;
        return ParallelScope{ *this };
    }

    void SequenceBuilder::closeParallel() noexcept
    {
        --parallelDepth;
    }

    void SequenceBuilder::closeGroup(int32_t scope) noexcept
    {
        const auto found = std::ranges::find(openGroups, scope, &OpenGroupEntry::Scope);

        if (found != openGroups.end())
        {
            openGroups.erase(found);
        }
    }

    void SequenceBuilder::setGroupPredicate(int32_t scope, KeyRef predicate, int64_t byte_offset, PredicateSense sense,
                                            std::source_location where) noexcept
    {
        const auto found = std::ranges::find(openGroups, scope, &OpenGroupEntry::Scope);

        if (found == openGroups.end())
        {
            return;
        }

        found->Predicate = predicate;
        found->PredicateOffset = byte_offset;
        found->Sense = sense;
        found->PredicateWhere = where;
    }

    void SequenceBuilder::commitPass(PassBuilder& pass)
    {
        std::unique_ptr<PassRecord> passRecord = pass.takeRecord();
        const std::span<const OpenGroupEntry> joined = pauseDepth > 0 ? std::span<const OpenGroupEntry>{} :
                                                                        std::span<const OpenGroupEntry>{ openGroups };

        // A group opened twice (nested scopes) is one membership. Each predicated scope adds its predicate, so that
        // Freeze sees two when two apply (LM113).
        for (const OpenGroupEntry& entry : joined)
        {
            if (std::ranges::find(passRecord->Groups, entry.Group) == passRecord->Groups.end())
            {
                passRecord->Groups.push_back(entry.Group);
            }

            if (entry.Sense != PredicateSense::Invalid)
            {
                passRecord->Predicates.push_back(PredicateRecord
                {
                    .Buffer = entry.Predicate,
                    .Offset = entry.PredicateOffset,
                    .Sense = entry.Sense,
                    .Where = entry.PredicateWhere,
                });
            }
        }

        passRecord->ParallelScope = parallelDepth > 0 ? parallelScope : -1;
        record->Passes.push_back(std::move(*passRecord));
    }

    void SequenceBuilder::commitIteration(PassBuilder& pass, PassKey family, uint32_t index)
    {
        pass.record->Family = family.ToRef();
        pass.record->FamilyIndex = static_cast<int32_t>(index);
        commitPass(pass);
    }

    uint32_t SequenceBuilder::beginFamily(PassKey family, uint32_t count, std::source_location where)
    {
        record->Families.push_back(FamilyRecord{ .Key = family.ToRef(), .Count = static_cast<int64_t>(count), .Where = where });
        return detail::NextFamilyId(*graph);
    }

    PassKey SequenceBuilder::iterationKey(PassKey family, uint32_t index)
    {
        const std::string name = std::format("{}.{}", family.Name, index);
        // The family's own key is Module.Name, so the iteration key is too
        return PassKey::FromName(*graph, name);
    }

    std::unique_ptr<SequenceRecord> SequenceBuilder::takeRecord() noexcept
    {
        return std::move(record);
    }

}
