#pragma once
#ifndef DIAMOND_DOGS_VERITY_TYPES_VERITY_REFS_HPP
#define DIAMOND_DOGS_VERITY_TYPES_VERITY_REFS_HPP
#include "reflect/Describe.hpp"
#include "reflect/ValueTraits.hpp"
#include "verity/VerityIds.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <variant>

namespace vy
{
/** @brief A typed build-input reference to another asset or one of its internal objects. */
template<typename T>
struct Ref
{
    AssetId Id{};
    std::string PathHint;
    ObjectId Object{};

    friend bool operator==(const Ref&, const Ref&) noexcept = default;
};

/** @brief A typed navigation-only link to another asset. Refused by content compiler kinds. */
template<typename T>
struct Link
{
    AssetId Id{};
    std::string PathHint;

    friend bool operator==(const Link&, const Link&) noexcept = default;
};

/** @brief A content-addressed reference to an immutable binary payload in the blob store. */
struct BlobRef
{
    BlobDigest Digest{};
    int64_t SizeBytes{ 0 };

    friend bool operator==(const BlobRef&, const BlobRef&) noexcept = default;
};

template<typename T>
struct IsRef : std::false_type
{
};

template<typename T>
struct IsRef<Ref<T>> : std::true_type
{
};

template<typename T>
inline constexpr bool IsRefV = IsRef<std::remove_cvref_t<T>>::value;

template<typename T>
struct IsLink : std::false_type
{
};

template<typename T>
struct IsLink<Link<T>> : std::true_type
{
};

template<typename T>
inline constexpr bool IsLinkV = IsLink<std::remove_cvref_t<T>>::value;

template<typename T>
struct IsBlobRef : std::false_type
{
};

template<>
struct IsBlobRef<BlobRef> : std::true_type
{
};

template<typename T>
inline constexpr bool IsBlobRefV = IsBlobRef<std::remove_cvref_t<T>>::value;

template<typename T>
struct RefTarget;

template<typename T>
struct RefTarget<Ref<T>>
{
    using Type = T;
};

template<typename T>
struct RefTarget<Link<T>>
{
    using Type = T;
};

template<typename T>
using RefTargetT = typename RefTarget<std::remove_cvref_t<T>>::Type;

template<typename T>
consteval bool ContainsLink() noexcept;

namespace detail
{
template<typename Owner, typename Member>
consteval bool FieldContainsLink(const foundation::reflect::Field<Owner, Member>&) noexcept
{
    return ContainsLink<Member>();
}

template<typename T, size_t... Indices>
consteval bool StructFieldsContainLink(std::index_sequence<Indices...>) noexcept
{
    return (FieldContainsLink(std::get<Indices>(foundation::reflect::Describe<T>::Fields)) || ...);
}

template<typename... Alternatives>
consteval bool VariantContainsLinkImpl(std::variant<Alternatives...>*) noexcept
{
    return (ContainsLink<Alternatives>() || ...);
}
} // namespace detail

/** @brief Returns true at compile time when T directly or transitively contains a vy::Link field. */
template<typename T>
consteval bool ContainsLink() noexcept
{
    using Clean = std::remove_cvref_t<T>;

    if constexpr (IsLinkV<Clean>)
    {
        return true;
    }
    else if constexpr (IsRefV<Clean> || IsBlobRefV<Clean>)
    {
        return false;
    }
    else if constexpr (foundation::reflect::IsOptional<Clean>::value)
    {
        return ContainsLink<typename Clean::value_type>();
    }
    else if constexpr (foundation::reflect::Sequence<Clean>)
    {
        return ContainsLink<typename Clean::value_type>();
    }
    else if constexpr (foundation::reflect::IsVariant<Clean>::value)
    {
        return detail::VariantContainsLinkImpl(static_cast<Clean*>(nullptr));
    }
    else if constexpr (foundation::reflect::DescribedStruct<Clean>)
    {
        return detail::StructFieldsContainLink<Clean>(
            std::make_index_sequence<foundation::reflect::k_FieldCount<Clean>>{});
    }
    else
    {
        return false;
    }
}
} // namespace vy

namespace foundation::reflect
{
template<>
struct Describe<vy::AssetId>
{
    static constexpr std::string_view Name = "vy.AssetId";
    // Ref and Link contain an AssetId, so this covers them too
    static constexpr bool NotABuildInput = true;
    static constexpr std::tuple Fields
    {
        Field<vy::AssetId, uint64_t>{ "High", &vy::AssetId::High, {} },
        Field<vy::AssetId, uint64_t>{ "Low", &vy::AssetId::Low, {} },
    };
};

template<>
struct Describe<vy::ObjectId>
{
    static constexpr std::string_view Name = "vy.ObjectId";
    static constexpr std::tuple Fields
    {
        Field<vy::ObjectId, uint64_t>{ "Value", &vy::ObjectId::Value, {} },
    };
};

template<>
struct Describe<vy::Revision>
{
    static constexpr std::string_view Name = "vy.Revision";
    static constexpr std::tuple Fields
    {
        Field<vy::Revision, uint64_t>{ "Value", &vy::Revision::Value, {} },
    };
};

template<>
struct Describe<vy::BlobDigest>
{
    static constexpr std::string_view Name = "vy.BlobDigest";
    static constexpr std::tuple Fields
    {
        Field<vy::BlobDigest, std::array<uint8_t, 32>>{ "Bytes", &vy::BlobDigest::Bytes, {} },
    };
};

template<>
struct Describe<vy::BlobRef>
{
    static constexpr std::string_view Name = "vy.BlobRef";
    static constexpr std::tuple Fields
    {
        Field<vy::BlobRef, vy::BlobDigest>{ "Digest", &vy::BlobRef::Digest, {} },
        Field<vy::BlobRef, int64_t>{ "SizeBytes", &vy::BlobRef::SizeBytes, {} },
    };
};

namespace detail
{
template<typename T>
consteval std::string_view RefTargetName() noexcept
{
    if constexpr (foundation::reflect::DescribedStruct<T> || foundation::reflect::DescribedEnum<T>)
    {
        return foundation::reflect::Describe<T>::Name;
    }
    else
    {
        return "void";
    }
}

template<typename T, bool IsLinkKind>
consteval auto MakeQualifiedRefName() noexcept
{
    constexpr std::string_view k_Prefix = IsLinkKind ? "vy.Link<" : "vy.Ref<";
    constexpr std::string_view k_Target = RefTargetName<T>();
    constexpr size_t k_Length = k_Prefix.size() + k_Target.size() + 1;

    std::array<char, k_Length> buffer{};

    for (size_t index = 0; index < k_Prefix.size(); ++index)
    {
        buffer[index] = k_Prefix[index];
    }

    for (size_t index = 0; index < k_Target.size(); ++index)
    {
        buffer[k_Prefix.size() + index] = k_Target[index];
    }

    buffer[k_Length - 1] = '>';
    return buffer;
}
} // namespace detail

template<typename T>
struct Describe<vy::Ref<T>>
{
    static constexpr auto k_NameStorage = detail::MakeQualifiedRefName<T, false>();
    static constexpr std::string_view Name{ k_NameStorage.data(), k_NameStorage.size() };
    static constexpr std::tuple Fields
    {
        Field<vy::Ref<T>, vy::AssetId>{ "Id", &vy::Ref<T>::Id, {} },
        Field<vy::Ref<T>, std::string>{ "PathHint", &vy::Ref<T>::PathHint, {} },
        Field<vy::Ref<T>, vy::ObjectId>{ "Object", &vy::Ref<T>::Object, {} },
    };
};

template<typename T>
struct Describe<vy::Link<T>>
{
    static constexpr auto k_NameStorage = detail::MakeQualifiedRefName<T, true>();
    static constexpr std::string_view Name{ k_NameStorage.data(), k_NameStorage.size() };
    static constexpr std::tuple Fields
    {
        Field<vy::Link<T>, vy::AssetId>{ "Id", &vy::Link<T>::Id, {} },
        Field<vy::Link<T>, std::string>{ "PathHint", &vy::Link<T>::PathHint, {} },
    };
};
} // namespace foundation::reflect

#endif // !DIAMOND_DOGS_VERITY_TYPES_VERITY_REFS_HPP
