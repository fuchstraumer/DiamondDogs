#pragma once
#ifndef DIAMOND_DOGS_GPU_PYRAMID_LOOM_HPP
#define DIAMOND_DOGS_GPU_PYRAMID_LOOM_HPP
#include "Declarations.hpp"
#include "LoomKeys.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace loom
{
    class RecordBuilder;
    class RecordContext;
    class SequenceBuilder;
}

// Fills the mip chain of a Loom image with pyramid::MipGenerator, as one Record pass. Loom sees the whole image as one
// ReadWrite storage use (General layout): it orders the pass after the writer of mip 0 and before the readers of the
// chain, and records those barriers. The barriers between the steps of the chain are the generator's own.
namespace pyramid
{
    class MipGenerator;
    class MipTarget;

    /** @brief The state of one chain: the generator to record with, and a MipTarget for each object that Loom gave
     *  for the image. Each history copy or resized object gets its own target. The caller owns the chain, and it must
     *  outlive the compiled graph (the pass's delegate does not own it). */
    class LoomMipChain
    {
    public:
        LoomMipChain(const MipGenerator& _generator, loom::ResourceKey<loom::Image> _image) noexcept;
        ~LoomMipChain();
        LoomMipChain(const LoomMipChain&) = delete;
        LoomMipChain& operator=(const LoomMipChain&) = delete;

        /** @brief The pass callback. On a failure it records nothing, and Error() tells why */
        void Record(loom::RecordContext& context);

        /** @brief Why the last Record recorded nothing; empty after a Record that recorded the chain */
        [[nodiscard]] std::string_view Error() const noexcept;
        /** @brief The targets made so far: one per object. A resize adds one */
        [[nodiscard]] uint32_t TargetCount() const noexcept;
        [[nodiscard]] loom::ResourceKey<loom::Image> Image() const noexcept;

    private:
        struct CachedTarget
        {
            uint64_t Object{ 0u };
            std::unique_ptr<MipTarget> Target;
        };

        [[nodiscard]] const MipTarget* targetFor(loom::RecordContext& context);

        const MipGenerator& generator;
        loom::ResourceKey<loom::Image> image;
        // A target is never destroyed before the chain: a resized-away object can still be in flight, and the
        // chain cannot see when its last submit ends
        std::vector<CachedTarget> targets;
        std::string error;
    };

    /** @brief Declares the chain's use of its image and its callback, in a Record pass that the caller adds. The chain
     *  writes the image, so outside a sequence the caller orders it after the writer of mip 0 with an anchor (LM502) */
    void DeclareMipChain(loom::RecordBuilder& pass, LoomMipChain& chain);

    /** @brief Adds the chain as the sequence's next pass: the sequence orders it after the pass before it */
    void AddMipChain(loom::SequenceBuilder& sequence, loom::PassKey pass, loom::RunPolicy run_policy, LoomMipChain& chain);
}

#endif // !DIAMOND_DOGS_GPU_PYRAMID_LOOM_HPP
