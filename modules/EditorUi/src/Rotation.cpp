#include "Rotation.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace dd::ui
{
    std::array<double, 3> EulerDegreesFromQuaternion(const std::array<double, 4>& quaternion) noexcept
    {
        constexpr double k_Degrees = 180.0 / std::numbers::pi;
        // sine of the pitch past this is a pole, where yaw and roll turn about one axis
        constexpr double k_PoleSine = 0.999999;
        const auto [x, y, z, w] = quaternion;

        const double sinePitch = std::clamp(2.0 * ((w * x) - (y * z)), -1.0, 1.0);
        const double pitch = std::asin(sinePitch);
        double yaw = 0.0;
        double roll = 0.0;

        if (std::abs(sinePitch) < k_PoleSine)
        {
            yaw = std::atan2(2.0 * ((x * z) + (w * y)), 1.0 - (2.0 * ((x * x) + (y * y))));
            roll = std::atan2(2.0 * ((x * y) + (w * z)), 1.0 - (2.0 * ((x * x) + (z * z))));
        }
        else
        {
            yaw = std::atan2(-2.0 * ((x * z) - (w * y)), 1.0 - (2.0 * ((y * y) + (z * z))));
        }

        return { pitch * k_Degrees, yaw * k_Degrees, roll * k_Degrees };
    }

    std::array<double, 4> QuaternionFromEulerDegrees(const std::array<double, 3>& degrees) noexcept
    {
        constexpr double k_HalfRadians = std::numbers::pi / 360.0;
        const double sx = std::sin(degrees[0] * k_HalfRadians);
        const double cx = std::cos(degrees[0] * k_HalfRadians);
        const double sy = std::sin(degrees[1] * k_HalfRadians);
        const double cy = std::cos(degrees[1] * k_HalfRadians);
        const double sz = std::sin(degrees[2] * k_HalfRadians);
        const double cz = std::cos(degrees[2] * k_HalfRadians);

        std::array<double, 4> result
        {
            (cz * cy * sx) + (cx * sy * sz),
            (cz * cx * sy) - (cy * sx * sz),
            (cy * cx * sz) - (cz * sy * sx),
            (cy * cx * cz) + (sy * sx * sz),
        };

        if (result[3] < 0.0)
        {
            for (double& component : result)
            {
                component = -component;
            }
        }

        return result;
    }
}
