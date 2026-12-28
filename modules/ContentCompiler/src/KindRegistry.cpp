#include "KindRegistry.hpp"
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <format>
#include <optional>
#include <string_view>
#include <utility>

namespace cc
{
    void KindRegistry::SetGpuIdentity(GpuIdentity identity)
    {
        assert(!frozen && "SetGpuIdentity after Freeze");
        assert((gpu == GpuIdentity{} || gpu == identity) && "one registry is for one card and one driver");

        gpu = std::move(identity);
    }

    const GpuIdentity& KindRegistry::Gpu() const noexcept
    {
        return gpu;
    }

    void KindRegistry::Freeze() noexcept
    {
        [[maybe_unused]] const auto storesGpuResults = [](const KindOps& kind)
        {
            return kind.StoreUsage == StoreUse::Disk && kind.GpuUsage != GpuUse::NoGpu;
        };
        assert((!gpu.Card.empty() || std::ranges::none_of(kinds, storesGpuResults)) &&
               "without a GpuIdentity, another card or driver would load these results: call SetGpuIdentity");

        frozen = true;
    }

    bool KindRegistry::IsFrozen() const noexcept
    {
        return frozen;
    }

    std::optional<KindId> KindRegistry::Find(std::string_view name) const
    {
        const auto found = std::ranges::find(kinds, name, &KindOps::Name);

        if (found == kinds.end())
        {
            return std::nullopt;
        }

        const ptrdiff_t index = found - kinds.begin();

        return KindId{ static_cast<uint32_t>(index) + 1 };
    }

    const KindOps& KindRegistry::Ops(KindId id) const
    {
        assert(id.Value >= 1 && id.Value <= kinds.size() && "the id was not made by this registry");

        return kinds[id.Value - 1];
    }

    size_t KindRegistry::Count() const noexcept
    {
        return kinds.size();
    }

    std::expected<KindId, Diagnostic> KindRegistry::addKind(KindOps ops)
    {
        assert(!frozen && "Register after Freeze");

        if (Find(ops.Name).has_value())
        {
            return std::unexpected(Diagnostic
            {
                .Level = Severity::Error,
                .Code = DiagnosticCode::DuplicateKindName,
                .Message = std::format("a kind named \"{}\" is registered already", ops.Name),
            });
        }

        kinds.push_back(std::move(ops));

        return KindId{ static_cast<uint32_t>(kinds.size()) };
    }
}
