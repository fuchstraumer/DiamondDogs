#pragma once
#ifndef DIAMOND_DOGS_CC_KIND_REGISTRY_HPP
#define DIAMOND_DOGS_CC_KIND_REGISTRY_HPP
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "ParamsBox.hpp"
#include "async/Task.hpp"
#include "content/JsonDecode.hpp"
#include "reflect/Describe.hpp"
#include "reflect/TypeInfo.hpp"
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace cc
{
    namespace detail
    {
        // constexpr, so that the Kind concept can check the slots of a kind at compile time
        constexpr bool SlotsAreWellFormed(std::span<const Slot> slots) noexcept
        {
            for (size_t index = 0; index < slots.size(); ++index)
            {
                const Slot& slot = slots[index];

                const bool isIncomplete = slot.Name.empty() || slot.Use == SlotUse::Invalid ||
                                          slot.Accepts == ArtifactKind::Invalid;

                if (isIncomplete)
                {
                    return false;
                }

                for (size_t earlier = 0; earlier < index; ++earlier)
                {
                    if (slots[earlier].Name == slot.Name)
                    {
                        return false;
                    }
                }
            }

            return true;
        }

        // constexpr for the same reason: at least one output, a name each, no repeated name, a real artifact kind
        constexpr bool OutputsAreWellFormed(std::span<const Output> outputs) noexcept
        {
            if (outputs.empty())
            {
                return false;
            }

            for (size_t index = 0; index < outputs.size(); ++index)
            {
                const Output& output = outputs[index];

                if (output.Name.empty() || output.Produces == ArtifactKind::Invalid)
                {
                    return false;
                }

                for (size_t earlier = 0; earlier < index; ++earlier)
                {
                    if (outputs[earlier].Name == output.Name)
                    {
                        return false;
                    }
                }
            }

            return true;
        }

        // InKey for a kind that states no QualityUsage
        template<typename K>
        constexpr QualityUse QualityUseOf() noexcept
        {
            if constexpr (requires { K::QualityUsage; })
            {
                return K::QualityUsage;
            }
            else
            {
                return QualityUse::InKey;
            }
        }

        // RunsToEnd for a kind that states no StopUsage
        template<typename K>
        constexpr StopUse StopUseOf() noexcept
        {
            if constexpr (requires { K::StopUsage; })
            {
                return K::StopUsage;
            }
            else
            {
                return StopUse::RunsToEnd;
            }
        }

        // MemoryOnly for a kind that states no StoreUsage
        template<typename K>
        constexpr StoreUse StoreUseOf() noexcept
        {
            if constexpr (requires { K::StoreUsage; })
            {
                return K::StoreUsage;
            }
            else
            {
                return StoreUse::MemoryOnly;
            }
        }

        constexpr bool OutputsFitStore(std::span<const Output> outputs, StoreUse use) noexcept
        {
            if (use == StoreUse::MemoryOnly)
            {
                return true;
            }

            for (const Output& output : outputs)
            {
                if (output.Produces != ArtifactKind::CpuBytes)
                {
                    return false;
                }
            }

            return use == StoreUse::Disk;
        }
    }

    // A kind is a struct with a name, a version, a params type, its slots, its outputs and a Run function.
    template<typename K>
    concept Kind = requires
    {
        { K::Name } -> std::convertible_to<std::string_view>;
        requires (!std::string_view{ K::Name }.empty());
        { K::Version } -> std::convertible_to<uint32_t>;
        typename K::Params;
        requires foundation::reflect::DescribedStruct<typename K::Params>;
        // a graph file decodes params over the default value
        requires std::default_initializable<typename K::Params>;
        requires detail::SlotsAreWellFormed(std::span<const Slot>{ K::Slots });
        requires detail::OutputsAreWellFormed(std::span<const Output>{ K::Outputs });
        requires (detail::QualityUseOf<K>() != QualityUse::Invalid);
        requires (detail::StopUseOf<K>() != StopUse::Invalid);
        requires detail::OutputsFitStore(std::span<const Output>{ K::Outputs }, detail::StoreUseOf<K>());
        {
            K::Run(std::declval<const typename K::Params&>(), std::declval<Inputs>(),
                   std::declval<Context&>())
        } -> std::same_as<foundation::Task<KindResult>>;
    };

    // Run takes the params as a pointer to the kind's Params type, which the thunk of Register<K> casts back.
    using KindRunFunction = foundation::Task<KindResult>(*)(const void* params, Inputs inputs, Context& context);

    // The params of one authored node, decoded from JSON. Params is empty when Issues has an error.
    struct ParamsDecode
    {
        ParamsBox Params;
        foundation::content::DecodeResult Issues;
    };

    using KindParamsDecodeFunction = ParamsDecode(*)(std::string_view json_text,
                                                     const foundation::content::DecodeOptions& options);

    struct KindOps
    {
        std::string_view Name;
        uint32_t Version{ 0 };
        QualityUse QualityUsage{ QualityUse::Invalid };
        StopUse StopUsage{ StopUse::Invalid };
        StoreUse StoreUsage{ StoreUse::Invalid };
        // points into the kind's static array
        std::span<const Slot> Slots;
        // points into the kind's static array
        std::span<const Output> Outputs;
        const void* ParamsType{ nullptr };
        std::string_view ParamsTypeName;
        KindRunFunction Run{ nullptr };
        KindParamsDecodeFunction DecodeParams{ nullptr };
    };

    // The level that a recipe of this kind has when a caller asks for the given one: Any when the kind ignores it.
    [[nodiscard]] Quality RecipeLevel(const KindOps& kind, Quality requested) noexcept;

    namespace detail
    {
        template<typename K>
        foundation::Task<KindResult> RunKind(const void* params, Inputs inputs, Context& context)
        {
            const typename K::Params& typedParams = *static_cast<const typename K::Params*>(params);

            return K::Run(typedParams, std::move(inputs), context);
        }

        // Starts from the default value of the params type, so a field that the JSON leaves out keeps its default.
        template<typename K>
        ParamsDecode DecodeKindParams(std::string_view json_text, const foundation::content::DecodeOptions& options)
        {
            using P = typename K::Params;

            P value{};
            ParamsDecode decoded;
            decoded.Issues = foundation::content::DecodeJsonErased(foundation::reflect::GetTypeInfo<P>(), &value,
                                                                   json_text, options);

            if (decoded.Issues.Succeeded())
            {
                decoded.Params = ParamsBox::Make(std::move(value));
            }

            return decoded;
        }

        template<typename K>
        KindOps MakeKindOps()
        {
            return KindOps
            {
                .Name = K::Name,
                .Version = K::Version,
                .QualityUsage = QualityUseOf<K>(),
                .StopUsage = StopUseOf<K>(),
                .StoreUsage = StoreUseOf<K>(),
                .Slots = std::span<const Slot>{ K::Slots },
                .Outputs = std::span<const Output>{ K::Outputs },
                .ParamsType = ParamsTypeIdentity<typename K::Params>(),
                .ParamsTypeName = foundation::reflect::Describe<typename K::Params>::Name,
                .Run = &RunKind<K>,
                .DecodeParams = &DecodeKindParams<K>,
            };
        }
    }

    class KindRegistry
    {
    public:
        // Returns DuplicateKindName for a name that is registered already. Asserts after Freeze.
        template<Kind K>
        std::expected<KindId, Diagnostic> Register();

        void Freeze() noexcept;
        [[nodiscard]] bool IsFrozen() const noexcept;

        [[nodiscard]] std::optional<KindId> Find(std::string_view name) const;

        // The reference stays valid until the next Register.
        [[nodiscard]] const KindOps& Ops(KindId id) const;

        [[nodiscard]] size_t Count() const noexcept;

    private:
        std::expected<KindId, Diagnostic> addKind(KindOps ops);

        std::vector<KindOps> kinds;
        bool frozen{ false };
    };

    template<Kind K>
    std::expected<KindId, Diagnostic> KindRegistry::Register()
    {
        return addKind(detail::MakeKindOps<K>());
    }
}

#endif // !DIAMOND_DOGS_CC_KIND_REGISTRY_HPP
