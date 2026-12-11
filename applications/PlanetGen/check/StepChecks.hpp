#pragma once
#ifndef DIAMOND_DOGS_PLANET_STEP_CHECKS_HPP
#define DIAMOND_DOGS_PLANET_STEP_CHECKS_HPP
#include <span>
#include <string_view>

namespace planet
{
    struct CheckContext;

    using CheckFn = bool (*)(CheckContext&);

    struct NamedCheck
    {
        std::string_view Name;
        CheckFn Run{ nullptr };
    };

    [[nodiscard]] std::span<const std::string_view> AllCheckEntryPoints() noexcept;
    [[nodiscard]] std::span<const NamedCheck> AllChecks() noexcept;
    [[nodiscard]] std::span<const NamedCheck> DefaultChecks() noexcept;

    [[nodiscard]] bool RunHealpixCheck(CheckContext& context);
    [[nodiscard]] bool RunCollideCheck(CheckContext& context);
    [[nodiscard]] bool RunPlumesCheck(CheckContext& context);
    [[nodiscard]] bool RunFrontJfaCheck(CheckContext& context);
}

#endif // !DIAMOND_DOGS_PLANET_STEP_CHECKS_HPP
