#include "world/WorldTypes.hpp"
#include <array>
#include <cmath>
#include <cstddef>

namespace
{
    constexpr std::array<float, 4> k_IdentityQuaternion{ 0.0f, 0.0f, 0.0f, 1.0f };
    constexpr float k_MinLengthSq{ 1.0e-12f };
    constexpr float k_UnitTolerance{ 1.0e-3f };
    constexpr float k_CanonicalWTolerance{ -1.0e-6f };

    bool NeedsSignFlip(const std::array<float, 4>& q) noexcept
    {
        if (q[3] < 0.0f)
        {
            return true;
        }

        if (q[3] > 0.0f)
        {
            return false;
        }

        // Deterministic tie-break when w == 0: first non-zero component among (x, y, z) must be positive.
        for (size_t index = 0u; index < 3u; ++index)
        {
            if (q[index] < 0.0f)
            {
                return true;
            }

            if (q[index] > 0.0f)
            {
                return false;
            }
        }

        return false;
    }
}

namespace world
{
std::string_view ToString(PrimitiveShape shape) noexcept
{
    switch (shape)
    {
    case PrimitiveShape::Invalid:
        return "Invalid";
    case PrimitiveShape::Box:
        return "Box";
    case PrimitiveShape::Prism:
        return "Prism";
    case PrimitiveShape::Cylinder:
        return "Cylinder";
    case PrimitiveShape::Sphere:
        return "Sphere";
    default:
        return "Invalid";
    }
}

std::array<float, 4> CanonicalizeQuaternion(std::array<float, 4> q) noexcept
{
    for (const float component : q)
    {
        if (!std::isfinite(component))
        {
            return k_IdentityQuaternion;
        }
    }

    const float lengthSq = (q[0] * q[0]) + (q[1] * q[1]) + (q[2] * q[2]) + (q[3] * q[3]);

    if (!std::isfinite(lengthSq) || lengthSq <= k_MinLengthSq)
    {
        return k_IdentityQuaternion;
    }

    const float invLength = 1.0f / std::sqrt(lengthSq);

    for (float& component : q)
    {
        component *= invLength;
    }

    if (NeedsSignFlip(q))
    {
        for (float& component : q)
        {
            component = -component;
        }
    }

    // Avoid storing -0.0f in canonical output.
    for (float& component : q)
    {
        if (component == 0.0f)
        {
            component = 0.0f;
        }
    }

    return q;
}

bool IsUnitCanonicalQuaternion(const std::array<float, 4>& q) noexcept
{
    for (const float component : q)
    {
        if (!std::isfinite(component))
        {
            return false;
        }
    }

    const float lengthSq = (q[0] * q[0]) + (q[1] * q[1]) + (q[2] * q[2]) + (q[3] * q[3]);

    if (!std::isfinite(lengthSq))
    {
        return false;
    }

    const float length = std::sqrt(lengthSq);
    return std::fabs(length - 1.0f) <= k_UnitTolerance && q[3] >= k_CanonicalWTolerance;
}
}
