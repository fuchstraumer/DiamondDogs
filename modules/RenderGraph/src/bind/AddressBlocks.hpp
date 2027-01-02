#pragma once
#ifndef DIAMOND_DOGS_LOOM_BIND_ADDRESS_BLOCKS_HPP
#define DIAMOND_DOGS_LOOM_BIND_ADDRESS_BLOCKS_HPP
#include "ShaderManifestLayout.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

// AddressBlocks.cpp: the uniform buffers that store buffer device addresses and descriptor handles (the README, "Device
// addresses" and "Descriptor handles"), and what Loom refuses in them (LM313, LM314).
namespace loom
{
    struct FrozenPass;
    struct ResolvedPass;

    namespace bind
    {
        struct BindContext;
        struct PassLayout;

        enum class BlockKind : uint8_t
        {
            Invalid = 0,
            Ordinary = 1,       // every binding that stores no address or handle that the pass reads
            Address = 2,        // a uniform buffer with stored values only: Loom fills it
            Mixed = 3           // a uniform buffer with addresses or handles, and plain data (LM313)
        };

        // [resource] the kind of each merged resource of the pass's pipeline
        [[nodiscard]] std::vector<BlockKind> ClassifyBlocks(const ResolvedPass& resolved,
                                                            std::span<const lodestone::manifest::MergedResource> resources);

        // True when the app cannot bind the resource, because Loom owns the buffer or refuses it
        [[nodiscard]] bool StoresAddresses(const PassLayout& layout, size_t position);

        // LM313 for each mixed block, LM314 for each address or handle in the push constants
        void CheckAddresses(BindContext& context, const FrozenPass& pass, const PassLayout& layout);

        // True when another profile of the bundle has a uniform buffer of this name in the pass's module. A generated
        // Bindings list has the names of every profile, so it also names the blocks that only an address profile has.
        [[nodiscard]] bool IsBlockOfOtherProfile(const ResolvedPass& resolved, std::string_view binding_name);
    }
}

#endif // !DIAMOND_DOGS_LOOM_BIND_ADDRESS_BLOCKS_HPP
