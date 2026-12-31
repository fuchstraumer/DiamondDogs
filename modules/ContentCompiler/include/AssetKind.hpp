#pragma once
#ifndef DIAMOND_DOGS_CC_ASSET_KIND_HPP
#define DIAMOND_DOGS_CC_ASSET_KIND_HPP
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "async/Task.hpp"
#include "reflect/BuildInput.hpp"
#include "reflect/Describe.hpp"
#include "reflect/TypeInfo.hpp"
#include <array>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace cc
{
    struct AuthoredNode;

    // The recipe owns the content, so no snapshot stays pinned and no table has to outlive the graph.
    struct AssetParams
    {
        // the Describe name of the authored type, such as "ocean.SeaState"
        std::string Type;
        // canonical JSON of the value: prototypes flattened, and no asset ID, name or path in it
        std::string Data;
    };

    // Brings one authored asset into a graph. Read the output with DecodeAsset() or ReadAssetArtifact().
    struct AssetKind
    {
        static constexpr std::string_view Name{ "cc.Asset" };
        static constexpr uint32_t Version{ 1 };
        using Params = AssetParams;
        static constexpr std::array<Slot, 0> Slots{};
        static constexpr std::array Outputs
        {
            Output{ "Content", ArtifactKind::CpuBytes, "Asset" },
        };

        static foundation::Task<KindResult> Run(const Params& params, Inputs inputs, Context& context);
    };

    [[nodiscard]] AuthoredNode MakeAssetNode(std::string_view type, std::string_view data_json);

    struct AssetView
    {
        std::string_view Type;
        std::string_view Data;
    };

    // The views point into the artifact.
    [[nodiscard]] std::expected<AssetView, Diagnostic> ReadAssetArtifact(const Artifact& artifact);

    namespace detail
    {
        // An empty result means success.
        [[nodiscard]] std::vector<Diagnostic> DecodeAssetErased(const foundation::reflect::TypeInfo& type,
                                                                void* value,
                                                                const Artifact& artifact);
    }

    // Fails when the asset has another type, an unknown field, or a value outside its range. A missing field keeps
    // its default.
    template<foundation::reflect::DescribedStruct T>
    [[nodiscard]] std::expected<T, std::vector<Diagnostic>> DecodeAsset(const Artifact& artifact)
    {
        static_assert(!foundation::reflect::ContainsNonBuildInput(foundation::reflect::GetTypeInfo<T>()),
                      "a kind must not read an asset ID: the content of another asset comes in through a slot");

        T value{};
        std::vector<Diagnostic> problems =
            detail::DecodeAssetErased(foundation::reflect::GetTypeInfo<T>(), &value, artifact);

        if (!problems.empty())
        {
            return std::unexpected(std::move(problems));
        }

        return value;
    }
}

namespace foundation::reflect
{
    template<>
    struct Describe<cc::AssetParams>
    {
        using T = cc::AssetParams;

        static constexpr std::string_view Name = "cc.AssetParams";
        static constexpr std::tuple Fields
        {
            Field<T, std::string>{ "Type", &T::Type },
            Field<T, std::string>{ "Data", &T::Data },
        };
    };
}

#endif // !DIAMOND_DOGS_CC_ASSET_KIND_HPP
