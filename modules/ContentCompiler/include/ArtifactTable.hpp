#pragma once
#ifndef DIAMOND_DOGS_CC_ARTIFACT_TABLE_HPP
#define DIAMOND_DOGS_CC_ARTIFACT_TABLE_HPP
#include "ExecutorTypes.hpp"
#include <cstdint>
#include <deque>
#include <vector>

namespace cc
{
    // Owns every artifact. A handle is a slot and a generation, so a stale handle is caught instead of read. Each
    // artifact has a holder count: rows and roots hold it, and the last Release frees it. One thread, plain counts.
    class ArtifactTable
    {
    public:
        // A table for CPU artifacts only: Add asserts on a GPU artifact.
        ArtifactTable() = default;
        // The last Release of a GPU artifact gives it back to owner, which must outlive the table.
        explicit ArtifactTable(GpuArtifactOwner& owner) noexcept;
        // Asserts that every artifact was released: a hold left over is a leak in a row or a root.
        ~ArtifactTable();
        ArtifactTable(const ArtifactTable&) = delete;
        ArtifactTable& operator=(const ArtifactTable&) = delete;
        ArtifactTable(ArtifactTable&&) noexcept = default;
        ArtifactTable& operator=(ArtifactTable&&) noexcept = default;

        // The new artifact has one holder: the caller.
        [[nodiscard]] ArtifactRef Add(Artifact artifact);

        void Hold(ArtifactRef ref);
        // Frees the artifact when its last holder releases it. The slot is reused with a new generation.
        void Release(ArtifactRef ref);

        [[nodiscard]] bool IsLive(ArtifactRef ref) const noexcept;
        // The handle must be live.
        [[nodiscard]] const Artifact& Get(ArtifactRef ref) const;
        [[nodiscard]] int32_t LiveCount() const noexcept;

    private:
        struct Entry
        {
            Artifact Value;
            uint32_t Generation{ 0 };
            int32_t Holders{ 0 };
        };

        // a deque, so that a reference from Get survives an Add while a run is suspended
        std::deque<Entry> entries;
        std::vector<uint32_t> freeSlots;
        int32_t liveCount{ 0 };
        GpuArtifactOwner* gpuOwner{ nullptr };
    };
}

#endif // !DIAMOND_DOGS_CC_ARTIFACT_TABLE_HPP
