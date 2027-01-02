#include "runtime/AddressSlices.hpp"
#include "Records.hpp"
#include "ShaderLibraryTypes.hpp"
#include "bind/BoundGraph.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace loom
{

namespace
{

    constexpr uint32_t k_AddressBytes = 8u;

    // What one field of a block stores. Copy -1: no pass that shares the slice reads the field. FrameSlot -1: the object
    // is the same in every frame slot. View and Storage tell the handles of one image apart: a view has its own slot in
    // the descriptor table, and the storage handle of an image is another number than its sampled handle.
    struct FieldObject
    {
        int32_t Copy{ -1 };
        int32_t FrameSlot{ -1 };
        int32_t View{ -1 };
        bool Storage{ false };

        bool operator==(const FieldObject&) const noexcept = default;
    };

    struct Slice
    {
        uint32_t Offset{ 0u };
        std::vector<FieldObject> Fields;
    };

    bool ObjectCanChange(const CompiledData& data, int32_t row);

    // The slots of the pass that store their address or handle in `block`
    std::vector<int32_t> AddressesIn(const CompiledData& data, const BoundPass& bound, const BindingSlot& block);

    std::vector<FieldObject> FieldsOf(const CompiledData& data, const BindingSlot& block, std::span<const int32_t> addresses,
                                      int32_t frame_slot, int32_t phase);

    bool AreCompatible(const Slice& slice, std::span<const FieldObject> fields);

    // The first slice that `fields` fits, or a new one at the end, with `fields` added to it
    uint32_t ShareSlice(std::vector<Slice>& slices, std::vector<FieldObject>&& fields, uint32_t alignment, uint32_t& byte_size);

    // Adds `instances` entries for a slot, and returns the first
    int32_t AddOffsets(AddressSliceLayout& layout, int32_t slot_index, int32_t instances);

}

uint32_t AddressSliceLayout::OffsetOf(int32_t slot_index, int32_t instance) const noexcept
{
    return Offsets[static_cast<size_t>(FirstOffset[slot_index]) + instance];
}

AddressSliceLayout PackAddressSlices(const CompiledData& data, std::span<const int32_t> phases, int32_t frame_slots,
                                     uint32_t alignment)
{
    AddressSliceLayout layout;
    layout.FirstOffset.assign(data.Slots.size(), -1);
    std::vector<Slice> slices;

    for (size_t passIndex = 0u; passIndex < data.BoundPasses.size(); ++passIndex)
    {
        const BoundPass& bound = data.BoundPasses[passIndex];
        const int32_t instances = frame_slots * phases[passIndex];

        for (int32_t blockSlot = bound.FirstSlot; blockSlot < bound.FirstSlot + bound.SlotCount; ++blockSlot)
        {
            const BindingSlot& block = data.Slots[blockSlot];

            if (block.BuiltIn != BuiltInBinding::AddressBlock)
            {
                continue;
            }

            const std::vector<int32_t> addresses = AddressesIn(data, bound, block);
            const int32_t firstOffset = AddOffsets(layout, blockSlot, instances);

            for (const int32_t address : addresses)
            {
                AddOffsets(layout, address, instances);
            }

            for (int32_t instance = 0; instance < instances; ++instance)
            {
                const int32_t frameSlot = instance / phases[passIndex];
                const int32_t phase = instance % phases[passIndex];
                const uint32_t offset = ShareSlice(slices, FieldsOf(data, block, addresses, frameSlot, phase), alignment, layout.ByteSize);
                layout.Offsets[static_cast<size_t>(firstOffset) + instance] = offset;

                for (const int32_t address : addresses)
                {
                    layout.Offsets[static_cast<size_t>(layout.FirstOffset[address]) + instance] = offset + data.Slots[address].ValueOffset;
                }
            }
        }
    }

    layout.SliceCount = static_cast<int32_t>(slices.size());
    return layout;
}

namespace
{

    bool ObjectCanChange(const CompiledData& data, int32_t row)
    {
        return data.Frozen.Resources[row].Origin != ResourceOrigin::Declared || IsHostWrittenRow(data, row) ||
               IsTargetSized(data, row);
    }

    std::vector<int32_t> AddressesIn(const CompiledData& data, const BoundPass& bound, const BindingSlot& block)
    {
        std::vector<int32_t> addresses;

        for (int32_t slotIndex = bound.FirstSlot; slotIndex < bound.FirstSlot + bound.SlotCount; ++slotIndex)
        {
            const BindingSlot& slot = data.Slots[slotIndex];
            const bool inBlock = IsStoredValue(slot) && slot.Group == block.Group && slot.Binding == block.Binding;

            if (inBlock)
            {
                addresses.push_back(slotIndex);
            }
        }

        return addresses;
    }

    std::vector<FieldObject> FieldsOf(const CompiledData& data, const BindingSlot& block, std::span<const int32_t> addresses,
                                      int32_t frame_slot, int32_t phase)
    {
        std::vector<FieldObject> fields((block.BlockBytes + k_AddressBytes - 1u) / k_AddressBytes);

        for (const int32_t address : addresses)
        {
            const BindingSlot& slot = data.Slots[address];
            const int32_t row = slot.Resource.Value;

            // the phases are a multiple of every ring's copy count, so a phase picks the same copy as its frames do
            fields[slot.ValueOffset / k_AddressBytes] = FieldObject
            {
                .Copy = CopyOf(data, row, phase, slot.Previous),
                .FrameSlot = ObjectCanChange(data, row) ? frame_slot : -1,
                .View = slot.View,
                .Storage = slot.Kind == lodestone::BindingKind::StorageTexture,
            };
        }

        return fields;
    }

    bool AreCompatible(const Slice& slice, std::span<const FieldObject> fields)
    {
        if (slice.Fields.size() != fields.size())
        {
            return false;
        }

        for (size_t field = 0u; field < fields.size(); ++field)
        {
            const bool bothRead = slice.Fields[field].Copy >= 0 && fields[field].Copy >= 0;

            if (bothRead && slice.Fields[field] != fields[field])
            {
                return false;
            }
        }

        return true;
    }

    uint32_t ShareSlice(std::vector<Slice>& slices, std::vector<FieldObject>&& fields, uint32_t alignment, uint32_t& byte_size)
    {
        const auto fits = [&fields](const Slice& slice)
        {
            return AreCompatible(slice, fields);
        };

        const auto found = std::ranges::find_if(slices, fits);

        if (found == slices.end())
        {
            const uint32_t offset = byte_size;
            const uint32_t bytes = static_cast<uint32_t>(fields.size()) * k_AddressBytes;
            // a uniform buffer offset alignment is a power of two
            byte_size += (bytes + alignment - 1u) & ~(alignment - 1u);
            slices.push_back(Slice{ .Offset = offset, .Fields = std::move(fields) });
            return offset;
        }

        for (size_t field = 0u; field < fields.size(); ++field)
        {
            if (fields[field].Copy >= 0)
            {
                found->Fields[field] = fields[field];
            }
        }

        return found->Offset;
    }

    int32_t AddOffsets(AddressSliceLayout& layout, int32_t slot_index, int32_t instances)
    {
        const int32_t first = static_cast<int32_t>(layout.Offsets.size());
        layout.FirstOffset[slot_index] = first;
        layout.Offsets.resize(layout.Offsets.size() + static_cast<size_t>(instances), 0u);
        return first;
    }

}

}
