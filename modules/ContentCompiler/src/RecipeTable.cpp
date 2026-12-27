#include "RecipeTable.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeParams.hpp"
#include "content/BytesSink.hpp"
#include "content/CanonicalSink.hpp"
#include "content/Encode.hpp"
#include "content/HashSink.hpp"
#include "content/Key.hpp"
#include "content/RecipeKey.hpp"
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace
{
    void WriteRecipeParams(foundation::content::CanonicalSink& sink, cc::Quality level,
                           const cc::ParamsBox& params);
    std::vector<std::byte> WriteCanonicalBytes(const cc::KindOps& kind, cc::Quality level,
                                               const cc::ParamsBox& params,
                                               std::span<const foundation::content::RecipeInput> inputs);
    foundation::content::RecipeKey HashCanonicalBytes(std::span<const std::byte> bytes);
}

namespace cc
{
    const Recipe& RecipeTable::Get(RecipeId id) const
    {
        assert(id.Value >= 1 && id.Value <= stored.size() && "the id was not made by this table");

        return stored[id.Value - 1].Value;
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
        return stored.size();
    }

    std::span<const std::byte> RecipeTable::CanonicalBytes(RecipeId id) const
    {
        assert(id.Value >= 1 && id.Value <= stored.size() && "the id was not made by this table");

        return stored[id.Value - 1].Bytes;
    }

    PreparedRecipe RecipeTable::Prepare(const KindRegistry& registry, KindId kind_id, Quality level,
                                        const ParamsBox& params,
                                        std::span<const foundation::content::RecipeInput> inputs)
    {
        const KindOps& kind = registry.Ops(kind_id);
        assert(params.TypeIdentity() == kind.ParamsType && "the params do not belong to this kind");

        std::vector<std::byte> bytes = WriteCanonicalBytes(kind, RecipeLevel(kind, level), params, inputs);
        const foundation::content::RecipeKey key = HashCanonicalBytes(bytes);

        return PreparedRecipe{ key, std::move(bytes) };
    }

    std::expected<RecipeId, Diagnostic> RecipeTable::Intern(const KindRegistry& registry, KindId kind,
                                                            Quality level, const ParamsBox& params,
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

        PreparedRecipe prepared = Prepare(registry, kind, level, params, keyInputs);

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
            .Level = RecipeLevel(registry.Ops(kind), level),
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
        const RecipeId id{ static_cast<uint32_t>(stored.size()) + 1 };
        const foundation::content::RecipeKey key = recipe.Key;

        stored.push_back(StoredRecipe{ std::move(recipe), std::move(bytes) });
        idsByKey.emplace(key, id);

        return id;
    }
}

namespace
{
    // The same stream as Encode makes for cc::RecipeParams<P>, written by hand because the params are
    // type-erased.
    void WriteRecipeParams(foundation::content::CanonicalSink& sink, cc::Quality level,
                           const cc::ParamsBox& params)
    {
        sink.BeginStruct(cc::k_RecipeParamsName);
        sink.BeginField("Quality");
        foundation::content::Encode(level, sink);
        sink.BeginField("Params");
        params.Encode(sink);
        sink.EndStruct();
    }

    std::vector<std::byte> WriteCanonicalBytes(const cc::KindOps& kind, cc::Quality level,
                                               const cc::ParamsBox& params,
                                               std::span<const foundation::content::RecipeInput> inputs)
    {
        foundation::content::BytesSink sink;
        foundation::content::detail::BeginRecipeKey(sink, kind.Name, kind.Version);
        WriteRecipeParams(sink, level, params);
        foundation::content::detail::AppendRecipeInputs(sink, inputs);

        return sink.TakeBytes();
    }

    foundation::content::RecipeKey HashCanonicalBytes(std::span<const std::byte> bytes)
    {
        foundation::content::HashSink sink;
        sink.WriteRawBytes(bytes);

        return foundation::content::detail::FinishRecipeKey(sink);
    }
}
