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
        ParamsBox Params;
        // Stored in slot order; disconnected optional slots are omitted.
        std::vector<RecipeInputRef> Inputs;
    };

    struct PreparedRecipe
    {
        foundation::content::RecipeKey Key;
        std::vector<std::byte> Bytes;
    };

    // Recipe interner (IDs start at 1). Lookups verify canonical bytes to report hash collisions. One executor at most
    // uses a table, because that executor decides which recipes are unused.
    class RecipeTable
    {
    public:
        RecipeTable() = default;
        // Asserts that no RecipeHold is left.
        ~RecipeTable();
        // Each RecipeHold points to its table.
        RecipeTable(const RecipeTable&) = delete;
        RecipeTable& operator=(const RecipeTable&) = delete;
        RecipeTable(RecipeTable&&) = delete;
        RecipeTable& operator=(RecipeTable&&) = delete;

        // The reference is valid until FreeUnused() frees the recipe.
        [[nodiscard]] const Recipe& Get(RecipeId id) const;
        [[nodiscard]] bool IsLive(RecipeId id) const noexcept;
        // True for a recipe that a RecipeHold names, and not for the ones that only stay because of it.
        [[nodiscard]] bool IsHeld(RecipeId id) const;
        [[nodiscard]] std::optional<RecipeId> Find(const foundation::content::RecipeKey& key) const;
        // The recipes that are in the table now.
        [[nodiscard]] size_t Count() const noexcept;
        [[nodiscard]] std::vector<RecipeId> LiveRecipes() const;
        // The largest RecipeId::Value that was given out.
        [[nodiscard]] size_t SlotCount() const noexcept;

        // Frees every recipe that no hold and no recipe in used needs, directly or as an input, and returns the ids.
        std::vector<RecipeId> FreeUnused(std::span<const RecipeId> used);

        [[nodiscard]] std::span<const std::byte> CanonicalBytes(RecipeId id) const;

        // Encodes and hashes a recipe without touching the table; safe to run across a whole graph before interning.
        [[nodiscard]] static PreparedRecipe Prepare(const KindRegistry& registry, KindId kind,
                                                    const ParamsBox& params,
                                                    std::span<const foundation::content::RecipeInput> inputs);

        // Returns existing ID on byte match, nullopt if absent, or KeyCollision on hash match with differing bytes.
        [[nodiscard]] std::expected<std::optional<RecipeId>, Diagnostic>
        Lookup(const foundation::content::RecipeKey& key, std::span<const std::byte> bytes) const;

        // Sources must already be interned and each Output index must be valid for its producer kind.
        std::expected<RecipeId, Diagnostic> Intern(const KindRegistry& registry, KindId kind,
                                                   const ParamsBox& params,
                                                   std::span<const RecipeInputRef> inputs);

        // Interns pre-encoded recipe bytes directly (used by Phase-2 ingest and collision tests).
        std::expected<RecipeId, Diagnostic> InternComputed(Recipe recipe, std::vector<std::byte> bytes);

    private:
        friend class Executor;
        friend class RecipeHold;

        struct StoredRecipe
        {
            Recipe Value;
            std::vector<std::byte> Bytes;
            uint32_t Generation{ 0 };
            int32_t Holds{ 0 };
            bool IsLive{ false };
        };

        void hold(RecipeId id);
        void release(RecipeId id) noexcept;
        // Returns the recipes whose last hold went since the last call. A new hold can have come after that.
        [[nodiscard]] std::vector<RecipeId> takeReleased() noexcept;
        RecipeId append(Recipe recipe, std::vector<std::byte> bytes);

        // Indexed by (RecipeId::Value - 1). Deque keeps references from Get() valid across table growth.
        std::deque<StoredRecipe> stored;
        // Values of RecipeId.
        std::vector<uint32_t> freeSlots;
        // Empty without an executor, because nobody would take them.
        std::vector<RecipeId> releasedSinceTake;
        bool hasExecutor{ false };
        std::unordered_map<foundation::content::RecipeKey, RecipeId,
                           foundation::content::KeyHasher<foundation::content::RecipeTag>> idsByKey;
    };
}

#endif // !DIAMOND_DOGS_CC_RECIPE_TABLE_HPP
