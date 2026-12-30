#include "RecipeTable.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "content/BytesSink.hpp"
#include "content/CanonicalSink.hpp"
#include "content/Encode.hpp"
#include "content/HashSink.hpp"
#include "content/Key.hpp"
#include "content/RecipeKey.hpp"
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    // Follows the inputs in the canonical bytes of a kind that uses the GPU. The other kinds have nothing there.
    constexpr std::string_view k_GpuMark = "dd.gpu";

    std::vector<std::byte> WriteCanonicalBytes(const cc::KindOps& kind,
                                               const cc::GpuIdentity& gpu,
                                               const cc::ParamsBox& params,
                                               std::span<const foundation::content::RecipeInput> inputs);
    foundation::content::RecipeKey HashCanonicalBytes(std::span<const std::byte> bytes);
}

namespace cc
{
    RecipeTable::~RecipeTable()
    {
        [[maybe_unused]] const auto isHeld = [](const StoredRecipe& recipe)
        {
            return recipe.Holds != 0;
        };
        assert(std::ranges::none_of(stored, isHeld) && "destroy every IngestResult before its table");
    }

    const Recipe& RecipeTable::Get(RecipeId id) const
    {
        assert(IsLive(id) && "the recipe was freed, or the id was not made by this table");

        return stored[id.Value - 1].Value;
    }

    bool RecipeTable::IsLive(RecipeId id) const noexcept
    {
        if (id.Value == 0 || id.Value > stored.size())
        {
            return false;
        }

        const StoredRecipe& recipe = stored[id.Value - 1];

        return recipe.IsLive && recipe.Generation == id.Generation;
    }

    bool RecipeTable::IsHeld(RecipeId id) const
    {
        assert(IsLive(id) && "the recipe was freed, or the id was not made by this table");

        return stored[id.Value - 1].Holds > 0;
    }

    std::optional<RecipeId> RecipeTable::Find(const foundation::content::RecipeKey& key) const
    {
        const auto found = idsByKey.find(key);

        if (found == idsByKey.end())
        {
            return std::nullopt;
        }

        return found->second;
    }

    size_t RecipeTable::Count() const noexcept
    {
        return stored.size() - freeSlots.size();
    }

    std::vector<RecipeId> RecipeTable::LiveRecipes() const
    {
        std::vector<RecipeId> live;
        live.reserve(Count());

        for (size_t index = 0; index < stored.size(); ++index)
        {
            if (stored[index].IsLive)
            {
                live.push_back(RecipeId{ static_cast<uint32_t>(index) + 1, stored[index].Generation });
            }
        }

        return live;
    }

    size_t RecipeTable::SlotCount() const noexcept
    {
        return stored.size();
    }

    std::vector<RecipeId> RecipeTable::FreeUnused(std::span<const RecipeId> used)
    {
        const std::vector<RecipeId> live = LiveRecipes();
        std::vector<bool> isNeeded(stored.size(), false);
        std::vector<RecipeId> pending(used.begin(), used.end());

        for (const RecipeId id : live)
        {
            if (IsHeld(id))
            {
                pending.push_back(id);
            }
        }

        while (!pending.empty())
        {
            const RecipeId id = pending.back();
            pending.pop_back();
            assert(IsLive(id) && "a recipe that is in use was freed before");

            if (isNeeded[id.Value - 1])
            {
                continue;
            }

            isNeeded[id.Value - 1] = true;

            for (const RecipeInputRef& input : stored[id.Value - 1].Value.Inputs)
            {
                pending.push_back(input.Source);
            }
        }

        std::vector<RecipeId> freed;

        for (const RecipeId id : live)
        {
            if (isNeeded[id.Value - 1])
            {
                continue;
            }

            StoredRecipe& recipe = stored[id.Value - 1];
            idsByKey.erase(recipe.Value.Key);
            recipe.Value = Recipe{};
            recipe.Bytes = std::vector<std::byte>{};
            recipe.IsLive = false;
            ++recipe.Generation;
            freeSlots.push_back(id.Value);
            freed.push_back(id);
        }

        return freed;
    }

    void RecipeTable::hold(RecipeId id)
    {
        assert(IsLive(id) && "only a recipe that is in the table can be held");

        ++stored[id.Value - 1].Holds;
    }

    void RecipeTable::release(RecipeId id) noexcept
    {
        assert(IsLive(id) && stored[id.Value - 1].Holds > 0 && "a release needs a matching hold");

        StoredRecipe& recipe = stored[id.Value - 1];
        --recipe.Holds;

        if (recipe.Holds == 0 && hasExecutor)
        {
            releasedSinceTake.push_back(id);
        }
    }

    std::vector<RecipeId> RecipeTable::takeReleased() noexcept
    {
        return std::exchange(releasedSinceTake, {});
    }

    std::span<const std::byte> RecipeTable::CanonicalBytes(RecipeId id) const
    {
        assert(IsLive(id) && "the recipe was freed, or the id was not made by this table");

        return stored[id.Value - 1].Bytes;
    }

    PreparedRecipe RecipeTable::Prepare(const KindRegistry& registry, KindId kind_id,
                                        const ParamsBox& params,
                                        std::span<const foundation::content::RecipeInput> inputs)
    {
        const KindOps& kind = registry.Ops(kind_id);
        assert(params.TypeIdentity() == kind.ParamsType && "the params do not belong to this kind");

        std::vector<std::byte> bytes = WriteCanonicalBytes(kind, registry.Gpu(), params, inputs);
        const foundation::content::RecipeKey key = HashCanonicalBytes(bytes);

        return PreparedRecipe{ key, std::move(bytes) };
    }

    std::expected<RecipeId, Diagnostic> RecipeTable::Intern(const KindRegistry& registry, KindId kind,
                                                            const ParamsBox& params,
                                                            std::span<const RecipeInputRef> inputs)
    {
        std::vector<foundation::content::RecipeInput> keyInputs;
        keyInputs.reserve(inputs.size());

        for (const RecipeInputRef& input : inputs)
        {
            const Recipe& source = Get(input.Source);
            const std::span<const Output> sourceOutputs = registry.Ops(source.Kind).Outputs;
            assert(input.Output >= 0 && input.Output < std::ssize(sourceOutputs) &&
                   "the output index is not an output of the source's kind");

            const Output& sourceOutput = sourceOutputs[input.Output];
            keyInputs.push_back(foundation::content::RecipeInput{ input.Slot, source.Key, sourceOutput.Name });
        }

        PreparedRecipe prepared = Prepare(registry, kind, params, keyInputs);

        const std::expected<std::optional<RecipeId>, Diagnostic> existing = Lookup(prepared.Key, prepared.Bytes);

        if (!existing.has_value())
        {
            return std::unexpected(existing.error());
        }

        if (existing->has_value())
        {
            return **existing;
        }

        Recipe recipe
        {
            .Key = prepared.Key,
            .Kind = kind,
            .Params = params,
            .Inputs = std::vector<RecipeInputRef>(inputs.begin(), inputs.end()),
        };

        return append(std::move(recipe), std::move(prepared.Bytes));
    }

    std::expected<RecipeId, Diagnostic> RecipeTable::InternComputed(Recipe recipe,
                                                                    std::vector<std::byte> bytes)
    {
        const std::expected<std::optional<RecipeId>, Diagnostic> existing = Lookup(recipe.Key, bytes);

        if (!existing.has_value())
        {
            return std::unexpected(existing.error());
        }

        if (existing->has_value())
        {
            return **existing;
        }

        return append(std::move(recipe), std::move(bytes));
    }

    std::expected<std::optional<RecipeId>, Diagnostic>
    RecipeTable::Lookup(const foundation::content::RecipeKey& key, std::span<const std::byte> bytes) const
    {
        const std::optional<RecipeId> found = Find(key);

        if (!found.has_value())
        {
            return std::optional<RecipeId>{};
        }

        const std::span<const std::byte> storedBytes = CanonicalBytes(*found);

        if (std::ranges::equal(storedBytes, bytes))
        {
            return found;
        }

        const std::string keyText = foundation::content::ToHex(key);
        const std::string message = std::format("recipe key {} is stored with other canonical bytes", keyText);

        return std::unexpected(Diagnostic
        {
            .Level = Severity::Error,
            .Code = DiagnosticCode::KeyCollision,
            .Message = message,
        });
    }

    RecipeId RecipeTable::append(Recipe recipe, std::vector<std::byte> bytes)
    {
        if (freeSlots.empty())
        {
            stored.emplace_back();
            freeSlots.push_back(static_cast<uint32_t>(stored.size()));
        }

        const uint32_t value = freeSlots.back();
        freeSlots.pop_back();

        StoredRecipe& slot = stored[value - 1];
        const RecipeId id{ value, slot.Generation };
        idsByKey.emplace(recipe.Key, id);
        slot.Value = std::move(recipe);
        slot.Bytes = std::move(bytes);
        slot.IsLive = true;

        return id;
    }
}

namespace
{
    std::vector<std::byte> WriteCanonicalBytes(const cc::KindOps& kind,
                                               const cc::GpuIdentity& gpu,
                                               const cc::ParamsBox& params,
                                               std::span<const foundation::content::RecipeInput> inputs)
    {
        foundation::content::BytesSink sink;
        foundation::content::detail::BeginRecipeKey(sink, kind.Name, kind.Version);
        params.Encode(sink);
        foundation::content::detail::AppendRecipeInputs(sink, inputs);

        if (kind.GpuUsage != cc::GpuUse::NoGpu)
        {
            sink.WriteString(k_GpuMark);
            sink.WriteString(gpu.Card);
        }

        if (kind.GpuUsage == cc::GpuUse::CardAndDriver)
        {
            sink.WriteString(gpu.Driver);
        }

        return sink.TakeBytes();
    }

    foundation::content::RecipeKey HashCanonicalBytes(std::span<const std::byte> bytes)
    {
        foundation::content::HashSink sink;
        sink.WriteRawBytes(bytes);

        return foundation::content::detail::FinishRecipeKey(sink);
    }
}
