#pragma once
#ifndef DIAMOND_DOGS_CC_ARTIFACT_TABLE_HPP
#define DIAMOND_DOGS_CC_ARTIFACT_TABLE_HPP
#include "ExecutorTypes.hpp"
#include <cstdint>
#include <deque>
#include <vector>

namespace cc
{
    // Single-threaded, ref-counted generational pool of live CPU and GPU artifacts.
    class ArtifactTable
    {
    public:
        ArtifactTable() = default;
        // owner must outlive the table; notified on the final Release() of each GPU artifact.
        explicit ArtifactTable(GpuArtifactOwner& owner) noexcept;
        // Asserts zero live artifacts in Debug to catch row/root leaks.
        ~ArtifactTable();
        ArtifactTable(const ArtifactTable&) = delete;
        ArtifactTable& operator=(const ArtifactTable&) = delete;
        ArtifactTable(ArtifactTable&&) noexcept = default;
        ArtifactTable& operator=(ArtifactTable&&) noexcept = default;

        // Starts with a refcount of 1 owned by the caller.
        [[nodiscard]] ArtifactRef Add(Artifact artifact);

        void Hold(ArtifactRef ref);
        void Release(ArtifactRef ref);
        // Releases a CpuBytes artifact, and returns it: moved if this was the last holder, or else a copy. A mapped file is
        // shared and never copied.
        [[nodiscard]] Artifact Take(ArtifactRef ref);
        [[nodiscard]] bool IsLastHolder(ArtifactRef ref) const;

        [[nodiscard]] bool IsLive(ArtifactRef ref) const noexcept;
        [[nodiscard]] const Artifact& Get(ArtifactRef ref) const;
        [[nodiscard]] int32_t LiveCount() const noexcept;
        // The private memory of every live artifact. Mapped files and GPU memory are not in it.
        [[nodiscard]] uint64_t HeapBytes() const noexcept;

    private:
        struct Entry
        {
            Artifact Value;
            uint32_t Generation{ 0 };
            int32_t Holders{ 0 };
        };

        // Deque keeps references from Get() valid across Add() while coroutines are suspended.
        std::deque<Entry> entries;
        std::vector<uint32_t> freeSlots;
        int32_t liveCount{ 0 };
        uint64_t heapBytes{ 0 };
        GpuArtifactOwner* gpuOwner{ nullptr };
    };
}

#endif // !DIAMOND_DOGS_CC_ARTIFACT_TABLE_HPP
