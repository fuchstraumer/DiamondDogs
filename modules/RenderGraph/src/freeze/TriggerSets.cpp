#include "freeze/TriggerSets.hpp"
#include "freeze/FreezeContext.hpp"
#include "freeze/Publish.hpp"
#include "freeze/Reports.hpp"
#include "freeze/Validate.hpp"
#include "FrozenGraph.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "Records.hpp"
#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace loom::freeze
{

namespace
{

    void AddMember(FrozenTriggerSet& set, const FrozenPass& pass, int32_t pass_index)
    {
        ++set.MemberCount;

        if (pass.Policy == RunPolicy::OnTrigger)
        {
            set.Passes.push_back(pass_index);
        }
    }

    void ResolveFamilies(FreezeContext& context)
    {
        for (const SequenceRecord& sequence : context.Record.Sequences)
        {
            for (const FamilyRecord& family : sequence.Families)
            {
                if (family.Count < 1)
                {
                    ReportOutOfRange(context, "Count", family.Count, family.Where);
                    continue;
                }

                const int32_t setIndex = static_cast<int32_t>(context.Graph.TriggerSets.size());

                if (!Publish(context, family.Key, KeyClass::PassFamily, setIndex, family.Where))
                {
                    continue;
                }

                FrozenTriggerSet set{ .Key = family.Key, .Kind = TriggerSetKind::Family, .Passes = {}, .MemberCount = 0 };

                for (int32_t passIndex = 0; passIndex < std::ssize(context.Graph.Passes); ++passIndex)
                {
                    const FrozenPass& pass = context.Graph.Passes[passIndex];

                    if (pass.Family == family.Key)
                    {
                        AddMember(set, pass, passIndex);
                    }
                }

                context.Graph.TriggerSets.push_back(std::move(set));
            }
        }
    }

    void ResolveSequenceSets(FreezeContext& context)
    {
        for (const FrozenSequence& sequence : context.Graph.Sequences)
        {
            FrozenTriggerSet set{ .Key = sequence.Key, .Kind = TriggerSetKind::Sequence, .Passes = {}, .MemberCount = 0 };

            for (int32_t offset = 0; offset < sequence.PassCount; ++offset)
            {
                const int32_t passIndex = sequence.FirstPass.Value + offset;
                AddMember(set, context.Graph.Passes[passIndex], passIndex);
            }

            context.Graph.TriggerSets.push_back(std::move(set));
        }
    }

    // A group is published when its first pass is seen, at that pass's location.
    void ResolveGroups(FreezeContext& context)
    {
        std::unordered_map<uint64_t, int32_t> setOfGroup;
        std::vector<std::source_location> firstWhere;

        for (int32_t passIndex = 0; passIndex < std::ssize(context.Graph.Passes); ++passIndex)
        {
            const FrozenPass& pass = context.Graph.Passes[passIndex];

            for (const KeyRef& group : pass.Groups)
            {
                auto found = setOfGroup.find(group.Hash);

                if (found == setOfGroup.end())
                {
                    const int32_t setIndex = static_cast<int32_t>(context.Graph.TriggerSets.size());

                    if (!Publish(context, group, KeyClass::PassGroup, setIndex, pass.Where))
                    {
                        setOfGroup.emplace(group.Hash, -1);
                        continue;
                    }

                    context.Graph.TriggerSets.push_back(
                        FrozenTriggerSet{ .Key = group, .Kind = TriggerSetKind::Group, .Passes = {}, .MemberCount = 0 });
                    found = setOfGroup.emplace(group.Hash, setIndex).first;
                }

                if (found->second < 0)
                {
                    continue;
                }

                FrozenTriggerSet& set = context.Graph.TriggerSets[found->second];

                if (set.MemberCount == 0)
                {
                    firstWhere.resize(context.Graph.TriggerSets.size());
                    firstWhere[found->second] = pass.Where;
                }

                AddMember(set, pass, passIndex);
            }
        }

        for (int32_t setIndex = 0; setIndex < std::ssize(context.Graph.TriggerSets); ++setIndex)
        {
            const FrozenTriggerSet& set = context.Graph.TriggerSets[setIndex];

            if (set.Kind != TriggerSetKind::Group || !set.Passes.empty())
            {
                continue;
            }

            Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM120, firstWhere[setIndex]);
            diag.Pass = set.Key;
            context.Sink.Report(diag);
        }
    }

}

    void ResolveTriggerSets(FreezeContext& context)
    {
        ResolveFamilies(context);
        ResolveSequenceSets(context);
        ResolveGroups(context);
    }

    void CheckRotations(FreezeContext& context)
    {
        std::unordered_set<int32_t> memberRows;

        for (const RotationRecord& rotation : context.Record.Rotations)
        {
            if (rotation.Count < 2)
            {
                ReportOutOfRange(context, "Count", rotation.Count, rotation.Where);
            }

            for (const KeyRef& member : rotation.Members)
            {
                const auto found = context.Keys.find(member.Hash);

                // A member that did not publish was already reported (LM102 or LM107)
                if (found == context.Keys.end())
                {
                    continue;
                }

                const ResourceIndex row{ found->second.Index };
                memberRows.insert(row.Value);

                if (HistoryDepthOf(context.Graph, row) > 0)
                {
                    Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM121, rotation.Where);
                    diag.Resource = member;
                    context.Sink.Report(diag);
                }
            }
        }

        if (memberRows.empty())
        {
            return;
        }

        for (const FrozenPass& pass : context.Graph.Passes)
        {
            for (const FrozenBind& bind : pass.Binds)
            {
                if (!bind.Previous || !memberRows.contains(bind.Resource.Value))
                {
                    continue;
                }

                Diagnostic diag = MakeDiagnostic(DiagnosticCode::LM121, bind.Where);
                diag.Pass = pass.Key;
                // No Binding: the frozen graph, which owns the name, is dropped when Freeze fails
                diag.Resource = context.Graph.Resources[bind.Resource.Value].Key;
                context.Sink.Report(diag);
            }
        }
    }

}
