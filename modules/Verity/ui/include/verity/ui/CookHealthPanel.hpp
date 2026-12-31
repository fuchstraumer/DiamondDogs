#pragma once
#ifndef DIAMOND_DOGS_VERITY_UI_COOK_HEALTH_PANEL_HPP
#define DIAMOND_DOGS_VERITY_UI_COOK_HEALTH_PANEL_HPP
#include "ContentTypes.hpp"
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace cc
{
class Executor;
class KindRegistry;
} // namespace cc

namespace vy::ui
{
/** @brief Cached display entry for a child-process kind disabled by Executor after repeated crashes. */
struct BrokenKindEntry
{
    cc::KindId Id{};
    std::string KindName;
};

/** @brief Lightweight, zero-mutex panel surfacing Executor::BrokenKinds() with per-kind and bulk reset actions. */
class CookHealthPanel
{
public:
    /** @brief Refreshes the cached broken-kind list from executor. Allocates nothing when healthy and unchanged. */
    void Sync(const cc::Executor& executor, const cc::KindRegistry& registry);

    /** @brief Syncs with executor and renders an attention banner with reset buttons when any kind is broken. */
    void Draw(cc::Executor& executor, const cc::KindRegistry& registry);

    /** @brief Resets one broken kind on executor and removes it from the cached list. Returns true if it was broken. */
    bool ResetKind(cc::Executor& executor, cc::KindId kind_id);

    /** @brief Resets all broken kinds on executor, clears the cached list, and returns the count reset. */
    int32_t ResetAll(cc::Executor& executor);

    /** @brief Returns true when at least one kind is currently cached as broken. */
    [[nodiscard]] bool HasBrokenKinds() const noexcept;

    /** @brief Returns the number of cached broken kinds. */
    [[nodiscard]] int32_t BrokenCount() const noexcept;

    /** @brief Returns the cached broken-kind entries. */
    [[nodiscard]] std::span<const BrokenKindEntry> BrokenEntries() const noexcept;

private:
    std::vector<BrokenKindEntry> entries;
};
} // namespace vy::ui

#endif // !DIAMOND_DOGS_VERITY_UI_COOK_HEALTH_PANEL_HPP
