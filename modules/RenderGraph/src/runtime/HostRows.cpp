#include "HostRows.hpp"
#include "CompiledGraph.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomKeys.hpp"
#include "compile/CompiledData.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <source_location>
#include <span>

namespace loom
{

namespace
{

    // WebGPU writes a buffer in whole words
    constexpr size_t k_WordBytes = 4u;

    constexpr size_t RoundUpToWord(size_t bytes) noexcept
    {
        return (bytes + k_WordBytes - 1u) / k_WordBytes * k_WordBytes;
    }

    DiagnosticValue ByteSizeValue(size_t bytes)
    {
        return DiagnosticValue
        {
            .FieldName = "ByteSize",
            .Kind = DiagnosticValueKind::Integer,
            .Integer = static_cast<int64_t>(bytes),
        };
    }

}

    void HostRows::Prepare(const CompiledGraph& compiled, int32_t frame_slots)
    {
        const CompiledData& data = compiled.Data();
        slotCount = frame_slots;
        rows.clear();
        reportedKeys.clear();
        hostRowOfResource.assign(static_cast<size_t>(data.RowCount), -1);
        size_t offset = 0u;

        for (int32_t resource = 0; resource < static_cast<int32_t>(data.Frozen.Resources.size()); ++resource)
        {
            if (!IsHostWrittenRow(data, resource))
            {
                continue;
            }

            const size_t declaredBytes = static_cast<size_t>(data.Sized.Resources[resource].ByteSize);
            hostRowOfResource[resource] = Count();
            rows.push_back(Row
            {
                .Key = data.Frozen.Resources[resource].Key,
                .Resource = resource,
                .DeclaredBytes = declaredBytes,
                .ByteSize = RoundUpToWord(declaredBytes),
                .Offset = offset,
            });
            offset += rows.back().ByteSize;
        }

        storage.assign(offset, std::byte{ 0 });
        pendingBytes.assign(rows.size() * static_cast<size_t>(slotCount), 0u);
    }

    int32_t HostRows::Count() const noexcept
    {
        return static_cast<int32_t>(rows.size());
    }

    int32_t HostRows::IndexOf(int32_t row) const noexcept
    {
        return hostRowOfResource[row];
    }

    int32_t HostRows::RowOf(int32_t host_row) const noexcept
    {
        return rows[host_row].Resource;
    }

    size_t HostRows::ByteSizeOf(int32_t host_row) const noexcept
    {
        return rows[host_row].ByteSize;
    }

    int32_t HostRows::Write(KeyRef key, std::span<const std::byte> bytes, std::source_location where, DiagnosticSink& sink)
    {
        const auto sameKey = [&key](const Row& row)
        {
            return row.Key.Hash == key.Hash;
        };

        const auto found = std::ranges::find_if(rows, sameKey);

        if (found == rows.end())
        {
            report(key, 0u, bytes.size(), where, sink);
            return -1;
        }

        Row& row = *found;

        if (bytes.size() > row.DeclaredBytes)
        {
            report(key, row.DeclaredBytes, bytes.size(), where, sink);
            return -1;
        }

        // an app that writes the same bytes every frame must not rerun its WhenInputsChange passes
        std::byte* const stored = storage.data() + row.Offset;
        const bool same = bytes.empty() || std::memcmp(stored, bytes.data(), bytes.size()) == 0;

        if (row.Written && same)
        {
            return -1;
        }

        if (!same)
        {
            std::memcpy(stored, bytes.data(), bytes.size());
        }

        // the first write sends the whole row, so the bytes that no write covers are 0 in every object
        const size_t changed = row.Written ? RoundUpToWord(bytes.size()) : row.ByteSize;
        const int32_t hostRow = static_cast<int32_t>(found - rows.begin());
        row.Written = true;

        for (int32_t slot = 0; slot < slotCount; ++slot)
        {
            size_t& pending = pendingBytes[pendingIndex(hostRow, slot)];
            pending = std::max(pending, changed);
        }

        return row.Resource;
    }

    bool HostRows::IsWritten(int32_t host_row) const noexcept
    {
        return rows[host_row].Written;
    }

    std::span<const std::byte> HostRows::PendingBytes(int32_t host_row, int32_t frame_slot) const noexcept
    {
        return std::span<const std::byte>{ storage.data() + rows[host_row].Offset, pendingBytes[pendingIndex(host_row, frame_slot)] };
    }

    void HostRows::MarkFlushed(int32_t host_row, int32_t frame_slot) noexcept
    {
        pendingBytes[pendingIndex(host_row, frame_slot)] = 0u;
    }

    size_t HostRows::pendingIndex(int32_t host_row, int32_t frame_slot) const noexcept
    {
        return static_cast<size_t>(host_row) * static_cast<size_t>(slotCount) + static_cast<size_t>(frame_slot);
    }

    void HostRows::report(KeyRef key, size_t expected, size_t actual, std::source_location where, DiagnosticSink& sink)
    {
        if (std::ranges::find(reportedKeys, key.Hash) != reportedKeys.end())
        {
            return;
        }

        reportedKeys.push_back(key.Hash);

        const Diagnostic diagnostic
        {
            .Code = DiagnosticCode::LM708,
            .Severity = DefaultSeverityOf(DiagnosticCode::LM708),
            .Where = where,
            .Resource = key,
            .Expected = ByteSizeValue(expected),
            .Actual = ByteSizeValue(actual),
        };

        sink.Report(diagnostic);
    }

}
