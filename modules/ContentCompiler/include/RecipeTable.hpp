#pragma once
#ifndef DIAMOND_DOGS_CC_RECIPE_TABLE_HPP
#define DIAMOND_DOGS_CC_RECIPE_TABLE_HPP
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "content/Key.hpp"
#include "content/RecipeKey.hpp"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace cc
{
    struct RecipeInputRef
    {
        std::string_view Slot;
        RecipeId Source;
        // Index into the producer kind's Outputs; canonical keys hash the output name, not this index.
        int32_t Output{ -1 };
    };

    struct Recipe
    {
        foundation::content::RecipeKey Key;
        KindId Kind;
        Quality Level{ Quality::Invalid };
        ParamsBox Params;
        // Stored in slot order; disconnected optional slots are omitted.
        std::vector<RecipeInputRef> Inputs;
    };

    struct PreparedRecipe
    {
        foundation::content::RecipeKey Key;
        std::vector<std::byte> Bytes;
    };

    // Append-only recipe interner (IDs start at 1). Lookups verify canonical bytes to report hash collisions.
    class RecipeTable
    {
    public:
        // Valid for the lifetime of the table.
        [[nodiscard]] const Recipe& Get(RecipeId id) const;
        [[nodiscard]] std::optional<RecipeId> Find(const foundation::content::RecipeKey& key) const;
        [[nodiscard]] size_t Count() const noexcept;

        [[nodiscard]] std::span<const std::byte> CanonicalBytes(RecipeId id) const;

        // Encodes and hashes a recipe without touching the table; safe to run across a whole graph before interning.
        [[nodiscard]] static PreparedRecipe Prepare(const KindRegistry& registry, KindId kind, Quality level,
                                                    const ParamsBox& params,
                                                    std::span<const foundation::content::RecipeInput> inputs);

        // Returns existing ID on byte match, nullopt if absent, or KeyCollision on hash match with differing bytes.
        [[nodiscard]] std::expected<std::optional<RecipeId>, Diagnostic>
        Lookup(const foundation::content::RecipeKey& key, std::span<const std::byte> bytes) const;

        // Sources must already be interned and each Output index must be valid for its producer kind.
        std::expected<RecipeId, Diagnostic> Intern(const KindRegistry& registry, KindId kind,
                                                   Quality level, const ParamsBox& params,
                                                   std::span<const RecipeInputRef> inputs);

        // Interns pre-encoded recipe bytes directly (used by Phase-2 ingest and collision tests).
        std::expected<RecipeId, Diagnostic> InternComputed(Recipe recipe, std::vector<std::byte> bytes);

    private:
        struct StoredRecipe
        {
            Recipe Value;
            std::vector<std::byte> Bytes;
        };

        RecipeId append(Recipe recipe, std::vector<std::byte> bytes);

        // Deque keeps references from Get() valid across table growth.
        std::deque<StoredRecipe> stored;
        std::unordered_map<foundation::content::RecipeKey, RecipeId,
                           foundation::content::KeyHasher<foundation::content::RecipeTag>> idsByKey;
    };
}

#endif // !DIAMOND_DOGS_CC_RECIPE_TABLE_HPP
