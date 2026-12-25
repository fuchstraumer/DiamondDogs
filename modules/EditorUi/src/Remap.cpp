#include "Remap.hpp"
#include <algorithm>
#include <array>
#include <format>

namespace dd::ui
{
    void RemapRegistry::Register(std::string_view type_name,
                                 std::string_view after_field,
                                 const Remap& remap)
    {
        for (Entry& entry : entries)
        {
            if (entry.Target != nullptr && entry.Target->Name() == remap.Name())
            {
                entry = Entry{ std::string{ type_name }, std::string{ after_field }, &remap };
                return;
            }
        }

        entries.push_back(Entry{ std::string{ type_name }, std::string{ after_field }, &remap });
    }

    const Remap* RemapRegistry::Find(std::string_view name) const noexcept
    {
        for (const Entry& entry : entries)
        {
            if (entry.Target != nullptr && entry.Target->Name() == name)
            {
                return entry.Target;
            }
        }

        return nullptr;
    }

    std::span<const RemapRegistry::Entry> RemapRegistry::Entries() const noexcept
    {
        return entries;
    }

    int32_t RemapRegistry::Count() const noexcept
    {
        return static_cast<int32_t>(std::ssize(entries));
    }

    int32_t ProposeRemap(const Remap& remap,
                         double control_value,
                         const void* object,
                         std::string_view field_prefix,
                         uint64_t target_id,
                         CommitKind commit,
                         EditProposalSink& proposals)
    {
        std::array<RemapWrite, k_MaxRemapWrites> writes{};
        const int32_t count = std::clamp(remap.Write(control_value, object, writes), 0, k_MaxRemapWrites);

        for (int32_t index = 0; index < count; ++index)
        {
            const RemapWrite& write = writes[static_cast<size_t>(index)];
            proposals.Push(EditProposal
            {
                .TargetId = target_id,
                .Path = field_prefix.empty() ? std::string{ write.Field }
                                             : std::format("{}.{}", field_prefix, write.Field),
                .Op = ProposalOp::SetScalar,
                .Commit = commit,
                .Value = write.Value,
                .IntArgument = 0,
            });
        }

        return count;
    }
}
