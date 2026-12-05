#include "SequenceBuilder.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "Records.hpp"
#include <algorithm>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <utility>

namespace loom
{

    PassGroupScope::PassGroupScope(SequenceBuilder& _sequence, KeyRef _group) noexcept
        : sequence{ &_sequence }, group{ _group }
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

        sequence->closeGroup(group);
        sequence = nullptr;
    }

    GroupPause::GroupPause(SequenceBuilder& _sequence) noexcept : sequence{ &_sequence }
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

    SequenceBuilder::SequenceBuilder(GraphBuilder& _graph, SequenceKey sequence, std::source_location where)
        : graph{ &_graph }, record{ std::make_unique<SequenceRecord>() }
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
        openGroups.push_back(group.ToRef());
        return PassGroupScope{ *this, group.ToRef() };
    }

    GroupPause SequenceBuilder::PauseGroups()
    {
        ++pauseDepth;
        return GroupPause{ *this };
    }

    // Removes the last open entry of the group, so nested scopes of one group close in reverse order.
    void SequenceBuilder::closeGroup(KeyRef group) noexcept
    {
        const auto found = std::find(openGroups.rbegin(), openGroups.rend(), group);

        if (found != openGroups.rend())
        {
            openGroups.erase(std::next(found).base());
        }
    }

    void SequenceBuilder::commitPass(PassBuilder& pass)
    {
        std::unique_ptr<PassRecord> passRecord = pass.takeRecord();
        const std::span<const KeyRef> joined = pauseDepth > 0 ? std::span<const KeyRef>{} : std::span<const KeyRef>{ openGroups };

        // A group opened twice (nested scopes) is one membership
        for (const KeyRef& group : joined)
        {
            if (std::find(passRecord->Groups.begin(), passRecord->Groups.end(), group) == passRecord->Groups.end())
            {
                passRecord->Groups.push_back(group);
            }
        }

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
        const std::optional<PassKey> key = PassKey::FromName(*graph, name);

        // The family's own key is Module.Name, so the iteration key is too
        if (!key.has_value())
        {
            return family;
        }

        return *key;
    }

    std::unique_ptr<SequenceRecord> SequenceBuilder::takeRecord() noexcept
    {
        return std::move(record);
    }

}
