#pragma once
#ifndef DIAMOND_DOGS_CC_PARAMS_BOX_HPP
#define DIAMOND_DOGS_CC_PARAMS_BOX_HPP
#include "content/CanonicalSink.hpp"
#include "content/Encode.hpp"
#include "reflect/Describe.hpp"
#include "reflect/TypeInfo.hpp"
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace cc
{
    namespace detail
    {
        // Intentionally non-const so linker ICF cannot fold tokens of distinct types to one address.
        template<typename P>
        inline char ParamsToken{ 0 };
    }

    // RTTI-free per-type identity token.
    template<typename P>
    const void* ParamsTypeIdentity() noexcept
    {
        return &detail::ParamsToken<P>;
    }

    struct ParamsOps
    {
        const void* Identity{ nullptr };
        std::string_view TypeName;
        void* (*Clone)(const void* params){ nullptr };
        void (*Destroy)(void* params) noexcept { nullptr };
        void (*Encode)(const void* params, foundation::content::CanonicalSink& sink){ nullptr };
        std::optional<std::string> (*FindNaN)(const void* params){ nullptr };
        foundation::reflect::TypeInfoGetter Type{ nullptr };
    };

    namespace detail
    {
        template<typename P>
        void* CloneParams(const void* params)
        {
            return new P(*static_cast<const P*>(params));
        }

        template<typename P>
        void DestroyParams(void* params) noexcept
        {
            delete static_cast<P*>(params);
        }

        template<typename P>
        void EncodeParams(const void* params, foundation::content::CanonicalSink& sink)
        {
            foundation::content::Encode(*static_cast<const P*>(params), sink);
        }

        template<typename P>
        std::optional<std::string> FindNaNInParams(const void* params)
        {
            return foundation::content::FindNaN(*static_cast<const P*>(params));
        }

        template<typename P>
        inline constexpr ParamsOps k_ParamsOps
        {
            &ParamsToken<P>,
            foundation::reflect::Describe<P>::Name,
            &CloneParams<P>,
            &DestroyParams<P>,
            &EncodeParams<P>,
            &FindNaNInParams<P>,
            &foundation::reflect::GetTypeInfo<P>,
        };
    }

    // Type-erased, heap-allocated value container for kind parameters.
    class ParamsBox
    {
    public:
        ParamsBox() noexcept = default;
        ParamsBox(const ParamsBox& other);
        ParamsBox(ParamsBox&& other) noexcept;
        ParamsBox& operator=(const ParamsBox& other);
        ParamsBox& operator=(ParamsBox&& other) noexcept;
        ~ParamsBox();

        template<foundation::reflect::DescribedStruct P>
        [[nodiscard]] static ParamsBox Make(P value);

        [[nodiscard]] bool IsEmpty() const noexcept;

        [[nodiscard]] const void* TypeIdentity() const noexcept;
        [[nodiscard]] std::string_view TypeName() const noexcept;

        // The table of the value, for code that reads or writes it by path. The box must not be empty.
        [[nodiscard]] const foundation::reflect::TypeInfo& Type() const noexcept;

        [[nodiscard]] const void* Data() const noexcept;
        // Boxes never share a value, so a write here changes this box only. Copy a box to edit it.
        [[nodiscard]] void* MutableData() noexcept;

        template<typename P>
        [[nodiscard]] const P* As() const noexcept;

        void Encode(foundation::content::CanonicalSink& sink) const;
        [[nodiscard]] std::optional<std::string> FindNaN() const;

    private:
        ParamsBox(void* data, const ParamsOps* ops) noexcept;

        void* data{ nullptr };
        const ParamsOps* ops{ nullptr };
    };

    template<foundation::reflect::DescribedStruct P>
    ParamsBox ParamsBox::Make(P value)
    {
        return ParamsBox{ new P(std::move(value)), &detail::k_ParamsOps<P> };
    }

    template<typename P>
    const P* ParamsBox::As() const noexcept
    {
        if (TypeIdentity() != ParamsTypeIdentity<P>())
        {
            return nullptr;
        }

        return static_cast<const P*>(data);
    }
}

#endif // !DIAMOND_DOGS_CC_PARAMS_BOX_HPP
