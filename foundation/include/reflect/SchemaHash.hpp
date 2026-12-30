#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_REFLECT_SCHEMA_HASH_HPP
#define DIAMOND_DOGS_FOUNDATION_REFLECT_SCHEMA_HASH_HPP
#include "reflect/TypeInfo.hpp"
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace foundation::reflect
{

/** @brief Returns the 256-bit BLAKE3 digest of the structure of a type: kinds, integer width and signedness,
 *  struct and enum names, field names and types in declaration order, enum case names and values, fixed element
 *  counts, and variant alternatives. It ignores Doc, UiWidget, and all FieldMetadata, so editing display text
 *  never changes it. A type that contains itself through a vector hashes a back reference at the repeat.
 *  SchemaDigest<T>() and SchemaDigestOf(GetTypeInfo<T>()) return the same value. */
[[nodiscard]] constexpr std::array<uint8_t, 32> SchemaDigestOf(const TypeInfo& type) noexcept;

template<typename T>
[[nodiscard]] consteval std::array<uint8_t, 32> SchemaDigest() noexcept;

/** @brief Returns the first 8 bytes of SchemaDigestOf(type) decoded as a little-endian 64-bit integer.
 *  SchemaHash<T>() and SchemaHashOf(GetTypeInfo<T>()) return the same value. */
[[nodiscard]] constexpr uint64_t SchemaHashOf(const TypeInfo& type) noexcept;

template<typename T>
[[nodiscard]] consteval uint64_t SchemaHash() noexcept;

namespace detail
{
    // Pure constexpr C++23 implementation of the BLAKE3 cryptographic hash function.
    // Based on the BLAKE3 specification by the BLAKE3 team (CC0 1.0 / Apache 2.0).
    inline constexpr uint32_t k_Blake3BlockLen = 64u;
    inline constexpr uint32_t k_Blake3ChunkLen = 1024u;
    // 16 levels of 1024-byte chunks cover up to 64 MiB of reflection descriptor stream while keeping cvStack at 512 B.
    inline constexpr size_t k_Blake3MaxDepth = 16u;

    inline constexpr uint32_t k_Blake3FlagChunkStart = 1u << 0;
    inline constexpr uint32_t k_Blake3FlagChunkEnd = 1u << 1;
    inline constexpr uint32_t k_Blake3FlagParent = 1u << 2;
    inline constexpr uint32_t k_Blake3FlagRoot = 1u << 3;

    inline constexpr std::array<uint32_t, 8> k_Blake3Iv
    {
        0x6A09E667u, 0xBB67AE85u, 0x3C6EF372u, 0xA54FF53Au,
        0x510E527Fu, 0x9B05688Cu, 0x1F83D9ABu, 0x5BE0CD19u,
    };

    inline constexpr std::array<uint8_t, 16> k_Blake3MsgPermutation
    {
        2u, 6u, 3u, 10u, 7u, 0u, 4u, 13u,
        1u, 11u, 12u, 5u, 9u, 14u, 15u, 8u,
    };

    [[nodiscard]] constexpr uint32_t LoadLe32(const uint8_t* bytes) noexcept
    {
        return static_cast<uint32_t>(bytes[0])
               | (static_cast<uint32_t>(bytes[1]) << 8)
               | (static_cast<uint32_t>(bytes[2]) << 16)
               | (static_cast<uint32_t>(bytes[3]) << 24);
    }

    constexpr void StoreLe32(uint8_t* out, uint32_t value) noexcept
    {
        out[0] = static_cast<uint8_t>(value & 0xFFu);
        out[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
        out[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
        out[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
    }

    constexpr void Blake3G(std::array<uint32_t, 16>& state,
                           size_t a,
                           size_t b,
                           size_t c,
                           size_t d,
                           uint32_t mx,
                           uint32_t my) noexcept
    {
        state[a] = state[a] + state[b] + mx;
        state[d] = std::rotr(state[d] ^ state[a], 16);
        state[c] = state[c] + state[d];
        state[b] = std::rotr(state[b] ^ state[c], 12);
        state[a] = state[a] + state[b] + my;
        state[d] = std::rotr(state[d] ^ state[a], 8);
        state[c] = state[c] + state[d];
        state[b] = std::rotr(state[b] ^ state[c], 7);
    }

    constexpr void Blake3Round(std::array<uint32_t, 16>& state, const std::array<uint32_t, 16>& m) noexcept
    {
        // Mix columns.
        Blake3G(state, 0u, 4u, 8u, 12u, m[0], m[1]);
        Blake3G(state, 1u, 5u, 9u, 13u, m[2], m[3]);
        Blake3G(state, 2u, 6u, 10u, 14u, m[4], m[5]);
        Blake3G(state, 3u, 7u, 11u, 15u, m[6], m[7]);
        // Mix diagonals.
        Blake3G(state, 0u, 5u, 10u, 15u, m[8], m[9]);
        Blake3G(state, 1u, 6u, 11u, 12u, m[10], m[11]);
        Blake3G(state, 2u, 7u, 8u, 13u, m[12], m[13]);
        Blake3G(state, 3u, 4u, 9u, 14u, m[14], m[15]);
    }

    [[nodiscard]] constexpr std::array<uint32_t, 16> Blake3Permute(const std::array<uint32_t, 16>& m) noexcept
    {
        std::array<uint32_t, 16> permuted{};

        for (size_t i = 0u; i < 16u; ++i)
        {
            permuted[i] = m[k_Blake3MsgPermutation[i]];
        }

        return permuted;
    }

    [[nodiscard]] constexpr std::array<uint32_t, 8> Blake3Compress(const std::array<uint32_t, 8>& cv,
                                                                   const std::array<uint32_t, 16>& block_words,
                                                                   uint64_t counter,
                                                                   uint32_t block_len,
                                                                   uint32_t flags) noexcept
    {
        std::array<uint32_t, 16> state
        {
            cv[0], cv[1], cv[2], cv[3],
            cv[4], cv[5], cv[6], cv[7],
            k_Blake3Iv[0], k_Blake3Iv[1], k_Blake3Iv[2], k_Blake3Iv[3],
            static_cast<uint32_t>(counter),
            static_cast<uint32_t>(counter >> 32),
            block_len,
            flags,
        };

        std::array<uint32_t, 16> m = block_words;

        for (int32_t round = 0; round < 7; ++round)
        {
            Blake3Round(state, m);

            if (round < 6)
            {
                m = Blake3Permute(m);
            }
        }

        std::array<uint32_t, 8> out{};

        for (size_t i = 0u; i < 8u; ++i)
        {
            out[i] = state[i] ^ state[i + 8u];
        }

        return out;
    }

    [[nodiscard]] constexpr std::array<uint32_t, 16> BytesToBlockWords(
        const std::array<uint8_t, k_Blake3BlockLen>& block) noexcept
    {
        std::array<uint32_t, 16> words{};

        for (size_t i = 0u; i < 16u; ++i)
        {
            words[i] = LoadLe32(block.data() + (i * 4u));
        }

        return words;
    }

    struct Blake3Output
    {
        std::array<uint32_t, 8> InputCv{};
        std::array<uint32_t, 16> BlockWords{};
        uint64_t Counter{ 0u };
        uint32_t BlockLen{ 0u };
        uint32_t Flags{ 0u };

        [[nodiscard]] constexpr std::array<uint32_t, 8> ChainingValue() const noexcept
        {
            return Blake3Compress(InputCv, BlockWords, Counter, BlockLen, Flags);
        }

        [[nodiscard]] constexpr std::array<uint8_t, 32> RootBytes() const noexcept
        {
            const std::array<uint32_t, 8> words =
                Blake3Compress(InputCv, BlockWords, Counter, BlockLen, Flags | k_Blake3FlagRoot);
            std::array<uint8_t, 32> bytes{};

            for (size_t i = 0u; i < 8u; ++i)
            {
                StoreLe32(bytes.data() + (i * 4u), words[i]);
            }

            return bytes;
        }
    };

    [[nodiscard]] constexpr Blake3Output Blake3ParentOutput(const std::array<uint32_t, 8>& left_cv,
                                                            const std::array<uint32_t, 8>& right_cv) noexcept
    {
        std::array<uint32_t, 16> block_words{};

        for (size_t i = 0u; i < 8u; ++i)
        {
            block_words[i] = left_cv[i];
            block_words[i + 8u] = right_cv[i];
        }

        return Blake3Output
        {
            .InputCv = k_Blake3Iv,
            .BlockWords = block_words,
            .Counter = 0u,
            .BlockLen = k_Blake3BlockLen,
            .Flags = k_Blake3FlagParent,
        };
    }

    class Blake3Hasher
    {
    public:
        constexpr Blake3Hasher() noexcept = default;

        constexpr void UpdateByte(uint8_t byte) noexcept
        {
            // Since blocksCompressed <= 15, blockLen < 64 guarantees the chunk is not full yet.
            if (blockLen < k_Blake3BlockLen)
            {
                block[blockLen] = byte;
                blockLen += 1u;

                return;
            }

            const std::array<uint8_t, 1> single{ byte };
            Update(std::span<const uint8_t>{ single });
        }

        constexpr void Update(std::span<const uint8_t> input) noexcept
        {
            size_t offset = 0u;

            while (offset < input.size())
            {
                if (chunkLen() == k_Blake3ChunkLen)
                {
                    const std::array<uint32_t, 8> chunk_cv = makeChunkOutput().ChainingValue();
                    const uint64_t total_chunks = chunkCounter + 1u;
                    addChunkChainingValue(chunk_cv, total_chunks);
                    resetChunk(total_chunks);
                }

                if (blockLen == k_Blake3BlockLen)
                {
                    chunkCv = Blake3Compress(chunkCv,
                                             BytesToBlockWords(block),
                                             chunkCounter,
                                             k_Blake3BlockLen,
                                             chunkStartFlag());
                    blocksCompressed += 1u;
                    block.fill(0u);
                    blockLen = 0u;
                }

                const size_t remaining_in_chunk = static_cast<size_t>(k_Blake3ChunkLen - chunkLen());
                const size_t remaining_in_block = static_cast<size_t>(k_Blake3BlockLen - blockLen);
                size_t take = input.size() - offset;

                if (take > remaining_in_chunk)
                {
                    take = remaining_in_chunk;
                }

                if (take > remaining_in_block)
                {
                    take = remaining_in_block;
                }

                for (size_t i = 0u; i < take; ++i)
                {
                    block[blockLen + i] = input[offset + i];
                }

                blockLen += static_cast<uint32_t>(take);
                offset += take;
            }
        }

        [[nodiscard]] constexpr std::array<uint8_t, 32> Finalize() const noexcept
        {
            Blake3Output output = makeChunkOutput();
            size_t remaining = cvStackLen;

            while (remaining > 0u)
            {
                remaining -= 1u;
                output = Blake3ParentOutput(cvStack[remaining], output.ChainingValue());
            }

            return output.RootBytes();
        }

    private:
        [[nodiscard]] constexpr uint32_t chunkLen() const noexcept
        {
            return (blocksCompressed * k_Blake3BlockLen) + blockLen;
        }

        [[nodiscard]] constexpr uint32_t chunkStartFlag() const noexcept
        {
            return blocksCompressed == 0u ? k_Blake3FlagChunkStart : 0u;
        }

        [[nodiscard]] constexpr Blake3Output makeChunkOutput() const noexcept
        {
            return Blake3Output
            {
                .InputCv = chunkCv,
                .BlockWords = BytesToBlockWords(block),
                .Counter = chunkCounter,
                .BlockLen = blockLen,
                .Flags = chunkStartFlag() | k_Blake3FlagChunkEnd,
            };
        }

        constexpr void resetChunk(uint64_t next_counter) noexcept
        {
            chunkCv = k_Blake3Iv;
            chunkCounter = next_counter;
            block.fill(0u);
            blockLen = 0u;
            blocksCompressed = 0u;
        }

        constexpr void addChunkChainingValue(std::array<uint32_t, 8> new_cv, uint64_t total_chunks) noexcept
        {
            while ((total_chunks & 1u) == 0u)
            {
                cvStackLen -= 1u;
                new_cv = Blake3ParentOutput(cvStack[cvStackLen], new_cv).ChainingValue();
                total_chunks >>= 1u;
            }

            cvStack[cvStackLen] = new_cv;
            cvStackLen += 1u;
        }

        std::array<uint32_t, 8> chunkCv = k_Blake3Iv;
        uint64_t chunkCounter{ 0u };
        std::array<uint8_t, k_Blake3BlockLen> block{};
        uint32_t blockLen{ 0u };
        uint32_t blocksCompressed{ 0u };
        std::array<std::array<uint32_t, 8>, k_Blake3MaxDepth> cvStack{};
        size_t cvStackLen{ 0u };
    };

    inline constexpr int32_t k_SchemaMaxDepth = 32;
    // Tags that keep a back reference and a depth overflow apart from a TypeKind.
    inline constexpr uint8_t k_BackReferenceTag = 0xF0u;
    inline constexpr uint8_t k_DepthOverflowTag = 0xF1u;

    constexpr void MixInteger(Blake3Hasher& hasher, uint64_t value) noexcept
    {
        std::array<uint8_t, 8> bytes{};

        for (size_t i = 0u; i < 8u; ++i)
        {
            bytes[i] = static_cast<uint8_t>((value >> (i * 8u)) & 0xFFu);
        }

        hasher.Update(std::span<const uint8_t>{ bytes });
    }

    constexpr void MixText(Blake3Hasher& hasher, std::string_view text) noexcept
    {
        MixInteger(hasher, static_cast<uint64_t>(text.size()));

        for (const char character : text)
        {
            hasher.UpdateByte(static_cast<uint8_t>(character));
        }
    }

    constexpr void MixType(Blake3Hasher& hasher,
                           const TypeInfo& type,
                           std::array<const TypeInfo*, k_SchemaMaxDepth>& stack,
                           int32_t depth) noexcept
    {
        for (int32_t index = 0; index < depth; ++index)
        {
            if (stack[static_cast<size_t>(index)] == &type)
            {
                hasher.UpdateByte(k_BackReferenceTag);
                MixInteger(hasher, static_cast<uint64_t>(depth - index));

                return;
            }
        }

        if (depth >= k_SchemaMaxDepth)
        {
            hasher.UpdateByte(k_DepthOverflowTag);

            return;
        }

        stack[static_cast<size_t>(depth)] = &type;
        hasher.UpdateByte(static_cast<uint8_t>(type.Kind));

        switch (type.Kind)
        {
        case TypeKind::Int:
            MixInteger(hasher, static_cast<uint64_t>(type.IntegerWidthBytes));
            hasher.UpdateByte(type.IntegerIsSigned ? 1u : 0u);
            break;
        case TypeKind::Enum:
            MixText(hasher, type.Name);
            MixInteger(hasher, static_cast<uint64_t>(type.IntegerWidthBytes));
            hasher.UpdateByte(type.IntegerIsSigned ? 1u : 0u);
            MixInteger(hasher, static_cast<uint64_t>(type.Cases.size()));

            for (const EnumCaseInfo& enumCase : type.Cases)
            {
                MixText(hasher, enumCase.Name);
                MixInteger(hasher, static_cast<uint64_t>(enumCase.Value));
            }

            break;
        case TypeKind::Struct:
            MixText(hasher, type.Name);
            MixInteger(hasher, static_cast<uint64_t>(type.Fields.size()));

            for (const FieldInfo& field : type.Fields)
            {
                MixText(hasher, field.Name);
                MixType(hasher, field.Type(), stack, depth + 1);
            }

            break;
        case TypeKind::Sequence:
            MixInteger(hasher, static_cast<uint64_t>(type.FixedElementCount));
            MixType(hasher, type.Element(), stack, depth + 1);
            break;
        case TypeKind::Optional:
            MixType(hasher, type.Element(), stack, depth + 1);
            break;
        case TypeKind::Variant:
            MixInteger(hasher, static_cast<uint64_t>(type.Alternatives.size()));

            for (const TypeInfoGetter alternative : type.Alternatives)
            {
                MixType(hasher, alternative(), stack, depth + 1);
            }

            break;
        default:
            break;
        }
    }
}

constexpr std::array<uint8_t, 32> SchemaDigestOf(const TypeInfo& type) noexcept
{
    detail::Blake3Hasher hasher;
    std::array<const TypeInfo*, detail::k_SchemaMaxDepth> stack{};
    detail::MixType(hasher, type, stack, 0);

    return hasher.Finalize();
}

template<typename T>
consteval std::array<uint8_t, 32> SchemaDigest() noexcept
{
    return SchemaDigestOf(GetTypeInfo<T>());
}

constexpr uint64_t SchemaHashOf(const TypeInfo& type) noexcept
{
    const std::array<uint8_t, 32> digest = SchemaDigestOf(type);
    uint64_t value = 0u;

    for (size_t i = 0u; i < 8u; ++i)
    {
        value |= static_cast<uint64_t>(digest[i]) << (i * 8u);
    }

    return value;
}

template<typename T>
consteval uint64_t SchemaHash() noexcept
{
    return SchemaHashOf(GetTypeInfo<T>());
}

}

#endif // !DIAMOND_DOGS_FOUNDATION_REFLECT_SCHEMA_HASH_HPP
