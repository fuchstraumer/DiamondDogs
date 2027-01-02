#pragma once
#ifndef DIAMOND_DOGS_LOOM_ADDRESS_SLICES_HPP
#define DIAMOND_DOGS_LOOM_ADDRESS_SLICES_HPP
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// AddressSlices.cpp: where each block of device addresses and descriptor handles goes in the backend's buffer (the
// README, "Device addresses" and "Descriptor handles").
// Device-free, so loom_tests checks it.
namespace loom
{
    struct CompiledData;

    // Each AddressBlock, Pointer and Handle slot of a pass has one offset per set instance (frame slot * phases + phase).
    struct AddressSliceLayout
    {
        std::vector<int32_t> FirstOffset;       // [slot] the slot's first entry in Offsets, or -1
        std::vector<uint32_t> Offsets;          // a block's slice, or the place of one address in it
        uint32_t ByteSize{ 0u };
        int32_t SliceCount{ 0 };

        [[nodiscard]] uint32_t OffsetOf(int32_t slot_index, int32_t instance) const noexcept;
    };

    // Gives set instances with compatible blocks one slice. Two blocks are compatible when they have one size and no
    // field that holds two different addresses: a field that a pass does not read can hold any address. Fewer slices
    // mean that more dispatches find their addresses in the GPU's constant cache.
    // A row whose object can change (an import, a host-written row, an image that follows a frame target) is a different
    // value in each frame slot, so that the CPU never replaces a value that a frame in flight reads.
    // `phases` has one entry per pass: the ring phases that its set instances cycle through.
    [[nodiscard]] AddressSliceLayout PackAddressSlices(const CompiledData& data, std::span<const int32_t> phases,
                                                       int32_t frame_slots, uint32_t alignment);
}

#endif // !DIAMOND_DOGS_LOOM_ADDRESS_SLICES_HPP
