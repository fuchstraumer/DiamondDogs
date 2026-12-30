#include "ArtifactTable.hpp"
#include "ExecutorTypes.hpp"
#include <cassert>
#include <cstdint>
#include <utility>

namespace
{
    [[nodiscard]] bool IsGpu(cc::ArtifactKind kind) noexcept
    {
        return kind == cc::ArtifactKind::GpuImage || kind == cc::ArtifactKind::GpuBuffer;
    }
}

namespace cc
{
    ArtifactTable::ArtifactTable(GpuArtifactOwner& owner) noexcept : gpuOwner{ &owner }
    {
    }

    ArtifactTable::~ArtifactTable()
    {
        assert(liveCount == 0 && "an artifact still has a holder: a row or a root did not release it");
    }

    ArtifactRef ArtifactTable::Add(Artifact artifact)
    {
        assert((!IsGpu(artifact.Kind) || (gpuOwner != nullptr && artifact.Gpu.IsValid())) &&
               "a GPU artifact needs a valid GpuArtifactId and a table with a GPU owner");

        uint32_t slot = 0;

        if (freeSlots.empty())
        {
            slot = static_cast<uint32_t>(entries.size());
            entries.emplace_back();
        }
        else
        {
            slot = freeSlots.back();
            freeSlots.pop_back();
        }

        Entry& entry = entries[slot];

        // generation 0 is never handed out, so a default ArtifactRef is never live
        ++entry.Generation;

        if (entry.Generation == 0)
        {
            entry.Generation = 1;
        }

        heapBytes += artifact.Bytes.size();
        entry.Value = std::move(artifact);
        entry.Holders = 1;
        ++liveCount;

        return ArtifactRef{ slot, entry.Generation };
    }

    void ArtifactTable::Hold(ArtifactRef ref)
    {
        assert(IsLive(ref) && "Hold needs a live artifact");

        ++entries[ref.Slot].Holders;
    }

    void ArtifactTable::Release(ArtifactRef ref)
    {
        assert(IsLive(ref) && "Release needs a live artifact");

        Entry& entry = entries[ref.Slot];
        --entry.Holders;

        if (entry.Holders > 0)
        {
            return;
        }

        // the table's state is final before the owner runs, so an owner that reads the table sees it consistent
        const Artifact freed = std::move(entry.Value);
        entry.Value = Artifact{};
        // a new generation now, so every handle to the freed artifact is stale at once
        ++entry.Generation;
        freeSlots.push_back(ref.Slot);
        --liveCount;
        heapBytes -= freed.Bytes.size();

        if (IsGpu(freed.Kind))
        {
            gpuOwner->ReleaseGpuArtifact(freed.Gpu);
        }
    }

    Artifact ArtifactTable::Take(ArtifactRef ref)
    {
        assert(IsLive(ref) && !IsGpu(entries[ref.Slot].Value.Kind) && "Take needs a live artifact with bytes");

        Entry& entry = entries[ref.Slot];
        Artifact taken;

        if (IsLastHolder(ref))
        {
            heapBytes -= entry.Value.Bytes.size();
            taken = std::exchange(entry.Value, Artifact{});
        }
        else
        {
            taken = entry.Value;
        }

        Release(ref);

        return taken;
    }

    bool ArtifactTable::IsLastHolder(ArtifactRef ref) const
    {
        assert(IsLive(ref) && "only a live artifact has holders");

        return entries[ref.Slot].Holders == 1;
    }

    bool ArtifactTable::IsLive(ArtifactRef ref) const noexcept
    {
        const bool inRange = ref.Slot < entries.size();

        if (!inRange || !ref.IsValid())
        {
            return false;
        }

        const Entry& entry = entries[ref.Slot];

        return entry.Generation == ref.Generation && entry.Holders > 0;
    }

    const Artifact& ArtifactTable::Get(ArtifactRef ref) const
    {
        assert(IsLive(ref) && "Get needs a live artifact");

        return entries[ref.Slot].Value;
    }

    int32_t ArtifactTable::LiveCount() const noexcept
    {
        return liveCount;
    }

    uint64_t ArtifactTable::HeapBytes() const noexcept
    {
        return heapBytes;
    }
}
