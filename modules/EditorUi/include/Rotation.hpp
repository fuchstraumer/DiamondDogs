#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_ROTATION_HPP
#define DIAMOND_DOGS_EDITOR_UI_ROTATION_HPP
#include <array>

namespace dd::ui
{
    /** @brief Degrees about X (pitch), Y (yaw) and Z (roll), applied as yaw * pitch * roll, Y up. quaternion is
     *  (x, y, z, w) of unit length. Pitch is from -90 to 90; at the two ends roll is 0. */
    [[nodiscard]] std::array<double, 3> EulerDegreesFromQuaternion(const std::array<double, 4>& quaternion) noexcept;
    /** @brief The inverse. The result is a unit quaternion with w >= 0 */
    [[nodiscard]] std::array<double, 4> QuaternionFromEulerDegrees(const std::array<double, 3>& degrees) noexcept;
}

#endif // !DIAMOND_DOGS_EDITOR_UI_ROTATION_HPP
