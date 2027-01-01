#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_CONTROLS_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_CONTROLS_HPP

namespace planet
{
    struct PlanetControls;
}

namespace continuum::sphere
{
    struct RunOptions;

    [[nodiscard]] bool HasControls(const planet::PlanetControls& controls) noexcept;

    /** @brief Writes the earthlike recipe into the settings, then the ends that the controls ask for. World is stale after it. */
    void ApplyControls(const planet::PlanetControls& controls, RunOptions& out_options);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_CONTROLS_HPP
