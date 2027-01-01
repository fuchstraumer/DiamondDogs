#pragma once
#ifndef DIAMOND_DOGS_WORLD_WORLD_SAVE_HPP
#define DIAMOND_DOGS_WORLD_WORLD_SAVE_HPP
#include "reflect/Describe.hpp"
#include "verity/VerityIds.hpp"
#include "world/WorldTypes.hpp"
#include <cstdint>
#include <expected>
#include <filesystem>
#include <string_view>
#include <tuple>

namespace world
{
/** @brief Schema-checked runtime save state. Never references transient entity handles. */
struct WorldSaveState
{
    vy::AssetId LevelId{};
    CameraPose Pose{};
    float TimeOfDayHours{ 10.0f };

    friend bool operator==(const WorldSaveState&, const WorldSaveState&) noexcept = default;
};

enum class WorldSaveError : uint8_t
{
    Invalid = 0,
    Success = 1,
    IoFailed,
    InvalidJson,
    SchemaHashMismatch,
    InvalidData,
};

[[nodiscard]] std::string_view ToString(WorldSaveError error) noexcept;

/** @brief Writes state atomically via ReplaceTextFile, stamping SchemaHash<WorldSaveState>(). */
[[nodiscard]] WorldSaveError SaveWorldState(const std::filesystem::path& path, const WorldSaveState& state);

/** @brief Loads state and fails with SchemaHashMismatch when the file hash differs from SchemaHash<WorldSaveState>(). */
[[nodiscard]] std::expected<WorldSaveState, WorldSaveError> LoadWorldState(const std::filesystem::path& path);
}

template<>
struct foundation::reflect::Describe<world::WorldSaveState>
{
    using T = world::WorldSaveState;

    static constexpr std::string_view Name{ "world.WorldSaveState" };
    static constexpr std::string_view Doc{ "Schema-checked saved world view state." };
    static constexpr std::tuple Fields
    {
        Field<T, vy::AssetId>{ "LevelId", &T::LevelId },
        Field<T, world::CameraPose>{ "Pose", &T::Pose },
        Field<T, float>
        {
            "TimeOfDayHours",
            &T::TimeOfDayHours,
            { .Unit = "h", .Range = FieldRange{ 0.0, 24.0 } },
        },
    };
};

#endif // !DIAMOND_DOGS_WORLD_WORLD_SAVE_HPP
