#include "ParamsBox.hpp"
#include "content/CanonicalSink.hpp"
#include <cassert>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace cc
{
    ParamsBox::ParamsBox(const ParamsBox& other) :
      data{ other.ops != nullptr ? other.ops->Clone(other.data) : nullptr },
      ops{ other.ops }
    {}

    ParamsBox::ParamsBox(ParamsBox&& other) noexcept :
      data{ std::exchange(other.data, nullptr) },
      ops{ std::exchange(other.ops, nullptr) }
    {}

    ParamsBox& ParamsBox::operator=(const ParamsBox& other)
    {
        ParamsBox copy{ other };
        *this = std::move(copy);

        return *this;
    }

    ParamsBox& ParamsBox::operator=(ParamsBox&& other) noexcept
    {
        if (this == &other)
        {
            return *this;
        }

        if (ops != nullptr)
        {
            ops->Destroy(data);
        }

        data = std::exchange(other.data, nullptr);
        ops = std::exchange(other.ops, nullptr);

        return *this;
    }

    ParamsBox::~ParamsBox()
    {
        if (ops != nullptr)
        {
            ops->Destroy(data);
        }
    }

    bool ParamsBox::IsEmpty() const noexcept
    {
        return ops == nullptr;
    }

    const void* ParamsBox::TypeIdentity() const noexcept
    {
        if (ops == nullptr)
        {
            return nullptr;
        }

        return ops->Identity;
    }

    std::string_view ParamsBox::TypeName() const noexcept
    {
        if (ops == nullptr)
        {
            return {};
        }

        return ops->TypeName;
    }

    const foundation::reflect::TypeInfo& ParamsBox::Type() const noexcept
    {
        assert(ops != nullptr && "Type needs a box that holds a value");

        return ops->Type();
    }

    const void* ParamsBox::Data() const noexcept
    {
        return data;
    }

    void* ParamsBox::MutableData() noexcept
    {
        return data;
    }

    void ParamsBox::Encode(foundation::content::CanonicalSink& sink) const
    {
        assert(ops != nullptr && "Encode needs a box that holds a value");
        ops->Encode(data, sink);
    }

    std::optional<std::string> ParamsBox::FindNaN() const
    {
        assert(ops != nullptr && "FindNaN needs a box that holds a value");

        return ops->FindNaN(data);
    }

    ParamsBox::ParamsBox(void* data, const ParamsOps* ops) noexcept :
      data{ data },
      ops{ ops }
    {}
}
