#pragma once
#ifndef DIAMOND_DOGS_CC_KIND_REGISTRY_HPP
#define DIAMOND_DOGS_CC_KIND_REGISTRY_HPP
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "ParamsBox.hpp"
#include "async/Task.hpp"
#include "content/JsonDecode.hpp"
#include "reflect/BuildInput.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "reflect/TypeInfo.hpp"
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cc
{
    namespace detail
    {
        // Empty, or parts of letters, digits, '_', '-' and '.' with one '/' between them.
        constexpr bool PayloadIsWellFormed(std::string_view payload) noexcept
        {
            bool isPartEmpty = true;

            for (const char character : payload)
            {
                const bool isLetter = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
                const bool isDigit = character >= '0' && character <= '9';
                const bool isMark = character == '_' || character == '-' || character == '.';

                if (character == '/' ? isPartEmpty : !(isLetter || isDigit || isMark))
                {
                    return false;
                }

                isPartEmpty = character == '/';
            }

            return payload.empty() || !isPartEmpty;
        }

        constexpr bool SlotsAreWellFormed(std::span<const Slot> slots) noexcept
        {
            for (size_t index = 0; index < slots.size(); ++index)
            {
                const Slot& slot = slots[index];

                const bool isIncomplete = slot.Name.empty() || slot.Use == SlotUse::Invalid ||
                                          slot.Accepts == ArtifactKind::Invalid || !PayloadIsWellFormed(slot.Payload);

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

        constexpr bool OutputsAreWellFormed(std::span<const Output> outputs) noexcept
        {
            if (outputs.empty())
            {
                return false;
            }

            for (size_t index = 0; index < outputs.size(); ++index)
            {
                const Output& output = outputs[index];

                const bool isIncomplete = output.Name.empty() || output.Produces == ArtifactKind::Invalid ||
                                          !PayloadIsWellFormed(output.Payload);

                if (isIncomplete)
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

        template<typename K>
        constexpr GpuInputUse GpuInputUseOf() noexcept
        {
            if constexpr (requires { K::GpuInputUsage; })
            {
                return K::GpuInputUsage;
            }
            else
            {
                return GpuInputUse::Submitted;
            }
        }

        template<typename K>
        concept StatesGpuMemory = requires { &K::GpuMemoryBytes; };

        // True for a kind that has GPU inputs, outputs or memory. A kind that starts a program which uses the GPU has none
        // of these: it must state its GpuUsage.
        template<typename K>
        constexpr bool TouchesGpu() noexcept
        {
            bool touches = StatesGpuMemory<K>;

            for (const Slot& slot : std::span<const Slot>{ K::Slots })
            {
                touches = touches || slot.Accepts != ArtifactKind::CpuBytes;
            }

            for (const Output& output : std::span<const Output>{ K::Outputs })
            {
                touches = touches || output.Produces != ArtifactKind::CpuBytes;
            }

            return touches;
        }

        template<typename K>
        constexpr GpuUse GpuUseOf() noexcept
        {
            if constexpr (requires { K::GpuUsage; })
            {
                return K::GpuUsage;
            }
            else
            {
                return TouchesGpu<K>() ? GpuUse::CardAndDriver : GpuUse::NoGpu;
            }
        }

        template<typename K>
        concept StatesRam = requires { &K::RamBytes; };

        // A wrong signature must not compile: the kind would otherwise run outside the memory budgets.
        template<typename K>
        concept GpuMemoryIsWellFormed = !StatesGpuMemory<K> ||
                                        requires(const typename K::Params& params, const Inputs& inputs)
        {
            { K::GpuMemoryBytes(params, inputs) } -> std::same_as<uint64_t>;
        };

        template<typename K>
        concept RamIsWellFormed = !StatesRam<K> || requires(const typename K::Params& params, const Inputs& inputs)
        {
            { K::RamBytes(params, inputs) } -> std::same_as<uint64_t>;
        };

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

        template<typename K>
        concept StartsChildProcess = requires { K::ChildProcess; };

        // A window shorter than this could never contain MaxCrashes children that hang one after another.
        template<typename K>
        concept ChildStatesItsLimits = !StartsChildProcess<K> ||
                                       ((K::ChildProcess.TimeoutSeconds > 0) && (K::ChildProcess.MaxCrashes > 0) &&
                                        (K::ChildProcess.CrashWindowSeconds / K::ChildProcess.MaxCrashes >=
                                         K::ChildProcess.TimeoutSeconds));

        // The executor ends the child when nobody wants the result.
        template<typename K>
        concept ChildCanBeStopped = !StartsChildProcess<K> || (StopUseOf<K>() == StopUse::StopsEarly);

        // RamBytes() is also the memory limit of the child.
        template<typename K>
        concept ChildStatesRam = !StartsChildProcess<K> || StatesRam<K>;

        constexpr bool HasToolSlot(std::span<const Slot> slots) noexcept
        {
            for (const Slot& slot : slots)
            {
                if (slot.Payload == k_ToolPayload && slot.Use == SlotUse::Required)
                {
                    return true;
                }
            }

            return false;
        }

        // Without the tool as an input, a new version of the program would not change any key.
        template<typename K>
        concept ChildHasToolSlot = !StartsChildProcess<K> || HasToolSlot(std::span<const Slot>{ K::Slots });

        template<typename K>
        constexpr const ChildProcessRules* ChildProcessRulesOf() noexcept
        {
            if constexpr (StartsChildProcess<K>)
            {
                return &K::ChildProcess;
            }
            else
            {
                return nullptr;
            }
        }

        // 0 for a kind that states no ParamsSchema.
        template<typename K>
        constexpr uint64_t PinnedSchemaOf() noexcept
        {
            if constexpr (requires { K::ParamsSchema; })
            {
                return K::ParamsSchema;
            }
            else
            {
                return 0;
            }
        }

        // If this fails, Params or a type inside it changed. Bump Version if old results are now wrong, then copy the
        // second number from the compiler error into ParamsSchema.
        template<typename K>
        concept StoredSchemaIsPinned = (StoreUseOf<K>() != StoreUse::Disk) ||
                                       (PinnedSchemaOf<K>() == foundation::reflect::SchemaHash<typename K::Params>());

        // Refuses vy::AssetId, and so vy::Ref and vy::Link: a rename or a copy of an asset must not change a key.
        template<typename K>
        concept ParamsAreBuildInputs =
            !foundation::reflect::ContainsNonBuildInput(foundation::reflect::GetTypeInfo<typename K::Params>());
    }

    template<typename K>
    concept Kind = requires
    {
        { K::Name } -> std::convertible_to<std::string_view>;
        requires (!std::string_view{ K::Name }.empty());
        { K::Version } -> std::convertible_to<uint32_t>;
        typename K::Params;
        requires foundation::reflect::DescribedStruct<typename K::Params>;
        // Required so JSON decoding can overlay parsed fields onto a default instance.
        requires std::default_initializable<typename K::Params>;
        requires detail::ParamsAreBuildInputs<K>;
        requires detail::StoredSchemaIsPinned<K>;
        requires detail::SlotsAreWellFormed(std::span<const Slot>{ K::Slots });
        requires detail::OutputsAreWellFormed(std::span<const Output>{ K::Outputs });
        requires (detail::StopUseOf<K>() != StopUse::Invalid);
        requires (detail::GpuInputUseOf<K>() != GpuInputUse::Invalid);
        requires (detail::GpuUseOf<K>() != GpuUse::Invalid);
        requires (!detail::TouchesGpu<K>() || detail::GpuUseOf<K>() != GpuUse::NoGpu);
        requires detail::OutputsFitStore(std::span<const Output>{ K::Outputs }, detail::StoreUseOf<K>());
        requires detail::GpuMemoryIsWellFormed<K>;
        requires detail::RamIsWellFormed<K>;
        requires detail::ChildStatesItsLimits<K>;
        requires detail::ChildCanBeStopped<K>;
        requires detail::ChildStatesRam<K>;
        requires detail::ChildHasToolSlot<K>;
        {
            K::Run(std::declval<const typename K::Params&>(), std::declval<Inputs>(),
                   std::declval<Context&>())
        } -> std::same_as<foundation::Task<KindResult>>;
    };

    using KindRunFunction = foundation::Task<KindResult>(*)(const void* params, Inputs inputs, Context& context);

    using KindMemoryFunction = uint64_t(*)(const void* params, const Inputs& inputs);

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
        StopUse StopUsage{ StopUse::Invalid };
        StoreUse StoreUsage{ StoreUse::Invalid };
        GpuInputUse GpuInputUsage{ GpuInputUse::Invalid };
        GpuUse GpuUsage{ GpuUse::Invalid };
        std::span<const Slot> Slots;
        std::span<const Output> Outputs;
        const void* ParamsType{ nullptr };
        std::string_view ParamsTypeName;
        KindRunFunction Run{ nullptr };
        // Null when the kind states no GpuMemoryBytes().
        KindMemoryFunction GpuMemoryBytes{ nullptr };
        // Null when the kind states no RamBytes().
        KindMemoryFunction RamBytes{ nullptr };
        // Null when the kind starts no child process.
        const ChildProcessRules* ChildProcess{ nullptr };
        KindParamsDecodeFunction DecodeParams{ nullptr };
    };

    namespace detail
    {
        template<typename K>
        foundation::Task<KindResult> RunKind(const void* params, Inputs inputs, Context& context)
        {
            const typename K::Params& typedParams = *static_cast<const typename K::Params*>(params);

            return K::Run(typedParams, std::move(inputs), context);
        }

        template<typename K>
        uint64_t KindGpuMemoryBytes(const void* params, const Inputs& inputs)
        {
            return K::GpuMemoryBytes(*static_cast<const typename K::Params*>(params), inputs);
        }

        template<typename K>
        constexpr KindMemoryFunction GpuMemoryFunctionOf() noexcept
        {
            if constexpr (StatesGpuMemory<K>)
            {
                return &KindGpuMemoryBytes<K>;
            }
            else
            {
                return nullptr;
            }
        }

        template<typename K>
        uint64_t KindRamBytes(const void* params, const Inputs& inputs)
        {
            return K::RamBytes(*static_cast<const typename K::Params*>(params), inputs);
        }

        template<typename K>
        constexpr KindMemoryFunction RamFunctionOf() noexcept
        {
            if constexpr (StatesRam<K>)
            {
                return &KindRamBytes<K>;
            }
            else
            {
                return nullptr;
            }
        }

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
                .StopUsage = StopUseOf<K>(),
                .StoreUsage = StoreUseOf<K>(),
                .GpuInputUsage = GpuInputUseOf<K>(),
                .GpuUsage = GpuUseOf<K>(),
                .Slots = std::span<const Slot>{ K::Slots },
                .Outputs = std::span<const Output>{ K::Outputs },
                .ParamsType = ParamsTypeIdentity<typename K::Params>(),
                .ParamsTypeName = foundation::reflect::Describe<typename K::Params>::Name,
                .Run = &RunKind<K>,
                .GpuMemoryBytes = GpuMemoryFunctionOf<K>(),
                .RamBytes = RamFunctionOf<K>(),
                .ChildProcess = ChildProcessRulesOf<K>(),
                .DecodeParams = &DecodeKindParams<K>,
            };
        }
    }

    // The card and the driver that make the GPU results of this session. Any text, as long as another card or driver has
    // another one.
    struct GpuIdentity
    {
        std::string Card;
        std::string Driver;

        friend bool operator==(const GpuIdentity&, const GpuIdentity&) = default;
    };

    class KindRegistry
    {
    public:
        // Returns DuplicateKindName on name collision; asserts if called after Freeze().
        template<Kind K>
        std::expected<KindId, Diagnostic> Register();

        // Call it before Freeze(). RegisterGpuKind() does. The identity is a part of the recipe keys, so it cannot change
        // in a session.
        void SetGpuIdentity(GpuIdentity identity);
        [[nodiscard]] const GpuIdentity& Gpu() const noexcept;

        // Asserts that there is a GpuIdentity if a kind stores results of the GPU on disk.
        void Freeze() noexcept;
        [[nodiscard]] bool IsFrozen() const noexcept;

        [[nodiscard]] std::optional<KindId> Find(std::string_view name) const;

        // Valid until the next Register() call.
        [[nodiscard]] const KindOps& Ops(KindId id) const;

        [[nodiscard]] size_t Count() const noexcept;

    private:
        std::expected<KindId, Diagnostic> addKind(KindOps ops);

        std::vector<KindOps> kinds;
        GpuIdentity gpu;
        bool frozen{ false };
    };

    template<Kind K>
    std::expected<KindId, Diagnostic> KindRegistry::Register()
    {
        return addKind(detail::MakeKindOps<K>());
    }
}

#endif // !DIAMOND_DOGS_CC_KIND_REGISTRY_HPP
