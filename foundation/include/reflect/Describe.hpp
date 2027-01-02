#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_REFLECT_DESCRIBE_HPP
#define DIAMOND_DOGS_FOUNDATION_REFLECT_DESCRIBE_HPP
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace foundation::reflect
{
    // declared and never defined, so a type without a descriptor fails to compile where it is used
    template<typename T>
    struct Describe;

    /** @brief The inclusive limits of a numeric field. A write outside these limits is invalid. */
    struct FieldRange
    {
        double Min;
        double Max;
    };

    /** @brief The limit for a range that is open at one end, for example { 0.0, k_NoLimit }. */
    inline constexpr double k_NoLimit = std::numeric_limits<double>::infinity();

    enum class UiScale : uint8_t
    {
        Invalid = 0,
        Linear,
        Logarithmic,
    };

    /** @brief Optional editor display hints for one field. Recipe keys ignore all of this. */
    struct FieldUiMetadata
    {
        std::string_view Label;
        std::string_view Group;
        std::string_view Widget;
        std::optional<FieldRange> Slider;
        double Step{ 0.0 };
        UiScale Scale{ UiScale::Linear };
        std::string_view Format;
        // a data color name from the application's registry, for the row's fill. Empty means neutral
        std::string_view Tint;
        // a short tag on the row, for example the system that will own the field later
        std::string_view Badge;
        // the field's group starts closed, and the Inspector draws it after the open groups
        bool Folded{ false };
        // the owner system holds the value, so the Inspector draws it read-only
        bool Locked{ false };
        // the Inspector does not draw the field (a remap or another panel does). Tools still see it
        bool NotInInspector{ false };
        // for a list: the fewest and the most elements that the Inspector lets the author make
        std::optional<FieldRange> ElementCount;
    };

    /** @brief Optional facts about a field. Recipe keys ignore all of this, so that editing it never
     *  invalidates content. */
    struct FieldMetadata
    {
        std::string_view Unit;
        std::optional<FieldRange> Range;
        std::string_view Doc;
        bool ReadOnly{ false };
        bool Hidden{ false };
        // a command call must give this field
        bool Required{ false };
        // editor/layout-only field excluded from cook projections
        bool NonCook{ false };
        FieldUiMetadata Ui{};
    };

    template<typename Owner, typename Member>
    struct Field
    {
        std::string_view Name;
        Member Owner::* Pointer;
        FieldMetadata Metadata;
    };

    template<typename E>
    struct EnumCase
    {
        std::string_view Name;
        E Value;
        std::string_view Doc;
    };

    template<typename T>
    concept DescribedStruct = requires
    {
        Describe<T>::Name;
        Describe<T>::Fields;
    };

    template<typename T>
    concept DescribedEnum = std::is_enum_v<T> && requires
    {
        Describe<T>::Name;
        Describe<T>::Cases;
    };

    template<DescribedStruct T>
    inline constexpr size_t k_FieldCount =
        std::tuple_size_v<std::remove_cvref_t<decltype(Describe<T>::Fields)>>;

    /** @brief Returns the optional Doc member of a type's descriptor, or an empty view when it has none. */
    template<typename T>
    constexpr std::string_view DescribedDoc() noexcept
    {
        if constexpr (requires { Describe<T>::Doc; })
        {
            return Describe<T>::Doc;
        }
        else
        {
            return {};
        }
    }

    /** @brief Returns the optional UiWidget tag of a type's descriptor, or an empty view when it has none. */
    template<typename T>
    constexpr std::string_view DescribedUiWidget() noexcept
    {
        if constexpr (requires { Describe<T>::UiWidget; })
        {
            return Describe<T>::UiWidget;
        }
        else
        {
            return {};
        }
    }

    /** @brief Returns the optional NotABuildInput member of a type's descriptor, or false when it has none. */
    template<typename T>
    constexpr bool DescribedNotABuildInput() noexcept
    {
        if constexpr (requires { Describe<T>::NotABuildInput; })
        {
            return Describe<T>::NotABuildInput;
        }
        else
        {
            return false;
        }
    }

    namespace detail
    {
        struct AnyInit
        {
            template<typename U>
            operator U() const noexcept
            {
                // never called: only used in unevaluated requires expressions for aggregate member counting
                std::unreachable();
            }
        };

        template<typename T, size_t... Indices>
        concept InitsWith =
#if defined(__clang__)
            requires { T{ { (void(Indices), AnyInit{}) }... }; };
#else
            // MSVC rejects { AnyInit{} } for aggregates with nameless unions (math::Float2/3/4).
            requires { T{ (void(Indices), AnyInit{})... }; };
#endif

        template<typename T, size_t N>
        consteval bool Inits()
        {
            return []<size_t... Indices>(std::index_sequence<Indices...>)
            {
                return InitsWith<T, Indices...>;
            }(std::make_index_sequence<N>{});
        }

        template<typename T, size_t N = 64>
        consteval size_t MemberCountImpl()
        {
            if constexpr (N == 0 || Inits<T, N>())
            {
                return N;
            }
            else
            {
                return MemberCountImpl<T, N - 1>();
            }
        }

        template<auto V>
        consteval bool IsNamedEnumerator() noexcept
        {
#if defined(__clang__)
            constexpr std::string_view signature = __PRETTY_FUNCTION__;
            constexpr std::string_view marker = "V = ";
            const size_t start = signature.find(marker);
            const size_t end = signature.rfind(']');

            if (start == std::string_view::npos || end == std::string_view::npos)
            {
                return false;
            }

            const std::string_view valueText = signature.substr(start + marker.size(),
                                                                end - (start + marker.size()));

            return !valueText.empty() && valueText.front() != '(';
#elif defined(_MSC_VER)
            constexpr std::string_view signature = __FUNCSIG__;
            constexpr std::string_view suffix = ">(void)";
            const size_t end = signature.rfind(suffix);

            if (end == std::string_view::npos)
            {
                return false;
            }

            const size_t start = signature.rfind('<', end);

            if (start == std::string_view::npos)
            {
                return false;
            }

            const std::string_view valueText = signature.substr(start + 1, end - (start + 1));

            return !valueText.empty() && valueText.front() != '(';
#else
            return false;
#endif
        }

        template<typename E, size_t... Values>
        consteval size_t NamedCountInSequence(std::index_sequence<Values...>) noexcept
        {
            return (static_cast<size_t>(IsNamedEnumerator<static_cast<E>(Values)>()) + ...);
        }

        constexpr bool NamesAreUnique(std::span<const std::string_view> names) noexcept
        {
            for (size_t index = 0; index < names.size(); ++index)
            {
                for (size_t earlier = 0; earlier < index; ++earlier)
                {
                    if (names[earlier] == names[index])
                    {
                        return false;
                    }
                }
            }

            return true;
        }

        // MSVC 14.51 evaluates NaN <= 1.0 as true in a constant expression, and false at runtime. Clang
        // returns false for both. NaN == NaN is correct on both compilers, so we test for a NaN limit first.
        constexpr bool RangeIsOrdered(const std::optional<FieldRange>& range) noexcept
        {
            if (!range.has_value())
            {
                return true;
            }

            const bool hasNaNLimit = range->Min != range->Min || range->Max != range->Max;

            return !hasNaNLimit && range->Min <= range->Max;
        }

        constexpr bool ValueIsInsideRange(double value, const std::optional<FieldRange>& range) noexcept
        {
            if (!range.has_value())
            {
                return true;
            }

            const bool hasNaN = (value != value) || (range->Min != range->Min) || (range->Max != range->Max);

            return !hasNaN && value >= range->Min && value <= range->Max;
        }

        constexpr bool SliderRangeIsValid(const std::optional<FieldRange>& range,
                                          const std::optional<FieldRange>& slider) noexcept
        {
            if (!slider.has_value())
            {
                return true;
            }

            if (!RangeIsOrdered(slider))
            {
                return false;
            }

            if (range.has_value())
            {
                return RangeIsOrdered(range) && slider->Min >= range->Min && slider->Max <= range->Max;
            }

            return true;
        }

        template<typename T, size_t... Indices>
        consteval bool FieldNamesAreUnique(std::index_sequence<Indices...>)
        {
            const std::array<std::string_view, sizeof...(Indices)> names
            {
                std::get<Indices>(Describe<T>::Fields).Name...
            };

            return NamesAreUnique(names);
        }

        template<typename T, size_t... Indices>
        consteval bool FieldRangesAreOrdered(std::index_sequence<Indices...>)
        {
            return (RangeIsOrdered(std::get<Indices>(Describe<T>::Fields).Metadata.Range) && ...);
        }

        template<typename T, size_t... Indices>
        consteval bool FieldSliderRangesAreValid(std::index_sequence<Indices...>)
        {
            return (SliderRangeIsValid(std::get<Indices>(Describe<T>::Fields).Metadata.Range,
                                       std::get<Indices>(Describe<T>::Fields).Metadata.Ui.Slider) && ...);
        }

        template<typename T, size_t... Indices>
        constexpr std::string_view FirstDefaultOutsideRangeImpl(const T& defaults,
                                                                std::index_sequence<Indices...>) noexcept
        {
            std::string_view offending{};

            auto checkField = [&defaults, &offending](const auto& field) noexcept
            {
                if (!offending.empty())
                {
                    return;
                }

                using MemberType = std::remove_cvref_t<decltype(defaults.*(field.Pointer))>;

                if constexpr (std::is_arithmetic_v<MemberType> && !std::is_same_v<MemberType, bool>)
                {
                    const double value = static_cast<double>(defaults.*(field.Pointer));

                    if (!ValueIsInsideRange(value, field.Metadata.Range))
                    {
                        offending = field.Name;
                    }
                }
            };

            (checkField(std::get<Indices>(Describe<T>::Fields)), ...);

            return offending;
        }

        template<typename Ptr>
        struct MemberPointerTraits;

        template<typename Owner, typename Member>
        struct MemberPointerTraits<Member Owner::*>
        {
            using OwnerType = Owner;
            using MemberType = Member;
        };

        template<auto MemberPtr, typename Owner, size_t... Indices>
        consteval FieldMetadata MetaOfImpl(std::index_sequence<Indices...>) noexcept
        {
            FieldMetadata result{};
            bool found{ false };

            auto matchField = [&result, &found](const auto& field) noexcept
            {
                if (found)
                {
                    return;
                }

                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(field.Pointer)>,
                                             std::remove_cvref_t<decltype(MemberPtr)>>)
                {
                    if (field.Pointer == MemberPtr)
                    {
                        result = field.Metadata;
                        found = true;
                    }
                }
            };

            (matchField(std::get<Indices>(Describe<Owner>::Fields)), ...);

            return result;
        }

        template<typename E, size_t... Indices>
        consteval bool EnumCaseNamesAreUnique(std::index_sequence<Indices...>)
        {
            const std::array<std::string_view, sizeof...(Indices)> names
            {
                Describe<E>::Cases[Indices].Name...
            };

            return NamesAreUnique(names);
        }

        template<auto CandidatePtr, typename FieldPtr>
        consteval bool MemberPtrMatches(FieldPtr field_ptr) noexcept
        {
            if constexpr (std::is_same_v<std::remove_cv_t<decltype(CandidatePtr)>,
                                         std::remove_cv_t<FieldPtr>>)
            {
                return CandidatePtr == field_ptr;
            }
            else
            {
                return false;
            }
        }

        template<typename T, auto... HandledPtrs, size_t... Indices>
        consteval std::string_view FirstUnhandledImpl(std::index_sequence<Indices...>) noexcept
        {
            std::string_view unhandled{};

            auto checkField = [&unhandled](const auto& field) noexcept
            {
                if (!unhandled.empty())
                {
                    return;
                }

                if (!(MemberPtrMatches<HandledPtrs>(field.Pointer) || ...))
                {
                    unhandled = field.Name;
                }
            };

            (checkField(std::get<Indices>(Describe<T>::Fields)), ...);

            return unhandled;
        }
    }

    /** @brief Returns true when no two fields of the descriptor have the same name. */
    template<DescribedStruct T>
    consteval bool FieldNamesAreUnique()
    {
        return detail::FieldNamesAreUnique<T>(std::make_index_sequence<k_FieldCount<T>>{});
    }

    /** @brief Returns true when every range in the descriptor has Min <= Max. A NaN limit returns false. */
    template<DescribedStruct T>
    consteval bool FieldRangesAreOrdered()
    {
        return detail::FieldRangesAreOrdered<T>(std::make_index_sequence<k_FieldCount<T>>{});
    }

    /** @brief Returns true when every UI slider range is ordered, finite/non-NaN, and within Range. */
    template<DescribedStruct T>
    consteval bool FieldSliderRangesAreValid()
    {
        return detail::FieldSliderRangesAreValid<T>(std::make_index_sequence<k_FieldCount<T>>{});
    }

    /** @brief Returns the name of the first described arithmetic field whose value in defaults lies
     *  outside its FieldMetadata::Range, or an empty view when all ranged fields are valid. */
    template<DescribedStruct T>
    constexpr std::string_view FirstDefaultOutsideRange(const T& defaults) noexcept
    {
        return detail::FirstDefaultOutsideRangeImpl<T>(defaults, std::make_index_sequence<k_FieldCount<T>>{});
    }

    /** @brief Returns the name of the first described arithmetic field whose default-initialized value
     *  lies outside its FieldMetadata::Range, or an empty view when all ranged fields are valid. */
    template<DescribedStruct T>
    constexpr std::string_view FirstDefaultOutsideRange() noexcept
    {
        return FirstDefaultOutsideRange<T>(T{});
    }

    /** @brief Returns the FieldMetadata of the described struct member identified by MemberPtr. */
    template<auto MemberPtr>
    consteval FieldMetadata MetaOf() noexcept
    {
        using Owner = typename detail::MemberPointerTraits<std::remove_cvref_t<decltype(MemberPtr)>>::OwnerType;

        return detail::MetaOfImpl<MemberPtr, Owner>(std::make_index_sequence<k_FieldCount<Owner>>{});
    }

    /** @brief True when both fields declare ordered ranges and the asset range fits inside the kind range. */
    template<auto AssetMemberPtr, auto KindMemberPtr>
    concept RangeFits =
        MetaOf<AssetMemberPtr>().Range.has_value() &&
        MetaOf<KindMemberPtr>().Range.has_value() &&
        detail::RangeIsOrdered(MetaOf<AssetMemberPtr>().Range) &&
        detail::RangeIsOrdered(MetaOf<KindMemberPtr>().Range) &&
        MetaOf<AssetMemberPtr>().Range->Min >= MetaOf<KindMemberPtr>().Range->Min &&
        MetaOf<AssetMemberPtr>().Range->Max <= MetaOf<KindMemberPtr>().Range->Max;

    /** @brief Returns the name of the first described field of T not listed in HandledPtrs, or an
     *  empty view when every described field is accounted for. */
    template<DescribedStruct T, auto... HandledPtrs>
    consteval std::string_view FirstUnhandled() noexcept
    {
        static_assert(
            (std::is_same_v<
                 typename detail::MemberPointerTraits<std::remove_cvref_t<decltype(HandledPtrs)>>::OwnerType,
                 T> && ...),
            "FirstUnhandled<T, ...>: every member pointer must belong to T");

        return detail::FirstUnhandledImpl<T, HandledPtrs...>(
            std::make_index_sequence<k_FieldCount<T>>{});
    }

    /** @brief Returns true when no two cases of the descriptor have the same name. */
    template<DescribedEnum E>
    consteval bool EnumCaseNamesAreUnique()
    {
        return detail::EnumCaseNamesAreUnique<E>(std::make_index_sequence<std::size(Describe<E>::Cases)>{});
    }

    /** @brief Returns the number of members of an aggregate type by probing brace initialization. */
    template<typename T>
        requires std::is_aggregate_v<T>
    consteval size_t MemberCount()
    {
        return detail::MemberCountImpl<T>();
    }

    /** @brief Returns the optional UndescribedMembers count of a descriptor, or 0 when omitted. */
    template<typename T>
    consteval size_t Undescribed()
    {
        if constexpr (requires { Describe<T>::UndescribedMembers; })
        {
            return Describe<T>::UndescribedMembers;
        }
        else
        {
            return 0;
        }
    }

    /** @brief True when an aggregate descriptor accounts for every member, or when T is not an aggregate. */
    template<typename T>
    concept DescribesEveryMember = DescribedStruct<T> &&
        (!std::is_aggregate_v<T> || (MemberCount<T>() == k_FieldCount<T> + Undescribed<T>()));

    /** @brief Fails the build for a struct descriptor with a duplicate field name, an inverted range,
     *  or a member count mismatch on an aggregate type. */
    template<DescribedStruct T>
    consteval void CheckStructDescriptor()
    {
        static_assert(FieldNamesAreUnique<T>(), "Describe<T>: two fields have the same name");
        static_assert(FieldRangesAreOrdered<T>(), "Describe<T>: a field range has Min > Max or a NaN limit");
        static_assert(FieldSliderRangesAreValid<T>(),
                      "Describe<T>: a field UI slider range is inverted, NaN, or outside FieldMetadata::Range");

        if constexpr (std::is_aggregate_v<T>)
        {
#if defined(__clang__)
            static_assert(DescribesEveryMember<T>,
                          "Describe<T>: field count + UndescribedMembers does not match struct member count");
#else
            // MSVC falls back to flat init, which permits brace elision on raw C-array members, so cl.exe
            // can only catch over-described structs; it cannot catch a forgotten member (clang-cl is the gate).
            static_assert(MemberCount<T>() >= k_FieldCount<T> + Undescribed<T>(),
                          "Describe<T>: field count + UndescribedMembers exceeds struct member count");
#endif
        }
    }

    /** @brief Default exclusive upper bound probed by NamedCount<E>(). */
    inline constexpr size_t k_EnumProbeLimit = 128;

    /** @brief Returns the number of named enumerators of E in [0, k_EnumProbeLimit). */
    template<typename E>
        requires std::is_enum_v<E>
    consteval size_t NamedCount() noexcept
    {
        return detail::NamedCountInSequence<E>(std::make_index_sequence<k_EnumProbeLimit>{});
    }

    /** @brief Returns the optional UndescribedCases count of an enum descriptor, or 0 when omitted. */
    template<typename E>
    consteval size_t UndescribedCases() noexcept
    {
        if constexpr (requires { Describe<E>::UndescribedCases; })
        {
            return Describe<E>::UndescribedCases;
        }
        else
        {
            return 0;
        }
    }

    /** @brief Returns true when every named enumerator of E in [0, k_EnumProbeLimit) is accounted for
     *  by Describe<E>::Cases plus optional UndescribedCases. */
    template<DescribedEnum E>
    consteval bool EnumCasesCoverEnumerators() noexcept
    {
        return NamedCount<E>() == std::size(Describe<E>::Cases) + UndescribedCases<E>();
    }

    /** @brief Fails the build for an enum descriptor that has a duplicate case name. */
    template<DescribedEnum E>
    consteval void CheckEnumDescriptor()
    {
        static_assert(EnumCaseNamesAreUnique<E>(), "Describe<E>: two enum cases have the same name");
    }
}

#endif // !DIAMOND_DOGS_FOUNDATION_REFLECT_DESCRIBE_HPP
