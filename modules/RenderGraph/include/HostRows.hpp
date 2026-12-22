#pragma once
#ifndef DIAMOND_DOGS_LOOM_HOST_ROWS_HPP
#define DIAMOND_DOGS_LOOM_HOST_ROWS_HPP
#include "LoomKeys.hpp"
#include <cstddef>
#include <cstdint>
#include <source_location>
#include <span>
#include <vector>

// The contents of the host-written rows: each declared buffer with CpuAccess::Upload. Graph::Write copies the bytes in
// here, and Tick copies them on to the object of one frame slot, once the GPU is done with that slot. Each slot gets
// every write that it has not seen, so a row that the app does not write keeps its last contents in every slot.
// Sized at Prepare, so Write and Tick allocate nothing.
namespace loom
{
    class CompiledGraph;
    class DiagnosticSink;

    class HostRows
    {
    public:
        // `frame_slots` is the count of objects that each row has
        void Prepare(const CompiledGraph& compiled, int32_t frame_slots);

        [[nodiscard]] int32_t Count() const noexcept;
        // The host row of a resource row, or -1 for any other row (a frame target too)
        [[nodiscard]] int32_t IndexOf(int32_t row) const noexcept;
        [[nodiscard]] int32_t RowOf(int32_t host_row) const noexcept;
        // The row's size, rounded up to a multiple of 4. The object needs this size.
        [[nodiscard]] size_t ByteSizeOf(int32_t host_row) const noexcept;

        // Replaces the first bytes.size() bytes of the row, and keeps the rest (0 before any write). Returns the
        // resource row when the contents changed (the first Write always does, with no bytes too), else -1. LM708, once
        // per key, when the key is not a host-written row or the bytes do not fit.
        [[nodiscard]] int32_t Write(KeyRef key, std::span<const std::byte> bytes, std::source_location where, DiagnosticSink& sink);

        // False until the first Write: the row counts as Pending, so its readers skip
        [[nodiscard]] bool IsWritten(int32_t host_row) const noexcept;
        // What the slot's object must get at offset 0: empty when it is up to date. A multiple of 4 bytes.
        [[nodiscard]] std::span<const std::byte> PendingBytes(int32_t host_row, int32_t frame_slot) const noexcept;
        void MarkFlushed(int32_t host_row, int32_t frame_slot) noexcept;

    private:
        struct Row
        {
            KeyRef Key;
            int32_t Resource{ -1 };
            size_t DeclaredBytes{ 0u };
            size_t ByteSize{ 0u };
            size_t Offset{ 0u };
            bool Written{ false };
        };

        [[nodiscard]] size_t pendingIndex(int32_t host_row, int32_t frame_slot) const noexcept;
        void report(KeyRef key, size_t expected, size_t actual, std::source_location where, DiagnosticSink& sink);

        std::vector<Row> rows;
        std::vector<int32_t> hostRowOfResource;
        std::vector<std::byte> storage;
        std::vector<size_t> pendingBytes;       // [host row * slotCount + slot]
        std::vector<uint64_t> reportedKeys;
        int32_t slotCount{ 0 };
    };

}

#endif // !DIAMOND_DOGS_LOOM_HOST_ROWS_HPP
