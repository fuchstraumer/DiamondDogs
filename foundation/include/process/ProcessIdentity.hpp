#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_PROCESS_PROCESS_IDENTITY_HPP
#define DIAMOND_DOGS_FOUNDATION_PROCESS_PROCESS_IDENTITY_HPP
#include <cstdint>

namespace foundation::process
{
    /** @brief One run of a program. The system reuses process ids, so the start time is part of the identity. */
    struct ProcessIdentity
    {
        uint32_t Id{ 0u };
        // in the clock of the system: only good for a comparison with another StartTime
        uint64_t StartTime{ 0u };

        friend constexpr bool operator==(const ProcessIdentity&, const ProcessIdentity&) noexcept = default;
    };

    /** @brief Returns the identity of this process. */
    [[nodiscard]] ProcessIdentity CurrentProcess() noexcept;

    /** @brief Returns true while that run of the program has not ended. A process that this one may not query counts as
     *  running, so that a caller never takes a file away from it. */
    [[nodiscard]] bool IsRunning(const ProcessIdentity& process) noexcept;
}

#endif // !DIAMOND_DOGS_FOUNDATION_PROCESS_PROCESS_IDENTITY_HPP
