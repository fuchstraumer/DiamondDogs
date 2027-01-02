#pragma once
#ifndef DIAMOND_DOGS_WORLD_WORLD_TYPES_HPP
#define DIAMOND_DOGS_WORLD_WORLD_TYPES_HPP
#include "assets/AssetTypes.hpp"
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "reflect/Describe.hpp"
#include "reflect/MathReflect.hpp"
#include "verity/VerityRefs.hpp"
#include <array>
#include <cstdint>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

namespace world
{
/** @brief Flat local reference plane centered on its Frame origin. Up is +Y. */
struct FlatPlaneFrame
{
    double ExtentMeters{ 1000.0 };

    friend bool operator==(const FlatPlaneFrame&, const FlatPlaneFrame&) noexcept = default;
};

using FrameShape = std::variant<FlatPlaneFrame>;

/** @brief Authored reference frame for a level. OriginFromRoot stores double-precision metres from the world root.
 *  Rotation is a canonical unit quaternion (x, y, z, w with w >= 0). */
struct Frame
{
    FrameShape Shape{ FlatPlaneFrame{} };
    math::Double3 OriginFromRoot{ 0.0, 0.0, 0.0 };
    std::array<float, 4> Rotation{ 0.0f, 0.0f, 0.0f, 1.0f };

    friend bool operator==(const Frame&, const Frame&) noexcept = default;
};

/** @brief Frame-local camera pose in metres and degrees. */
struct CameraPose
{
    math::Double3 Position{ 0.0, 2.0, 6.0 };
    float YawDeg{ 0.0f };
    float PitchDeg{ -15.0f };

    friend bool operator==(const CameraPose&, const CameraPose&) noexcept = default;
};

/** @brief Authored level container referencing a Frame and holding initial camera and time-of-day state. */
struct Level
{
    vy::Ref<Frame> Frame{};
    CameraPose StartPose{};
    float TimeOfDayHours{ 10.0f };

    friend bool operator==(const Level&, const Level&) noexcept = default;
};

/** @brief Built-in placeholder geometry shapes for placed items. */
enum class PrimitiveShape : uint8_t
{
    Invalid = 0,
    Box = 1,
    Prism = 2,
    Cylinder = 3,
    Sphere = 4,
};

[[nodiscard]] std::string_view ToString(PrimitiveShape shape) noexcept;

/** @brief Placeholder geometry payload with shape, positive half-extents, linear RGB color in [0, 1], and positive scale. */
struct PlaceholderBoxPayload
{
    PrimitiveShape Shape{ PrimitiveShape::Box };
    math::Float3 HalfExtents{ 0.5f, 0.5f, 0.5f };
    math::Float3 Color{ 0.72f, 0.72f, 0.72f };
    math::Float3 Scale{ 1.0f, 1.0f, 1.0f };

    friend bool operator==(const PlaceholderBoxPayload&, const PlaceholderBoxPayload&) noexcept = default;
};

/** @brief Static mesh payload referencing an asset::StaticMesh, optional per-slot material overrides, and positive scale. */
struct StaticMeshPayload
{
    vy::Ref<asset::StaticMesh> Mesh{};
    std::vector<vy::Ref<asset::Material>> MaterialOverrides;
    math::Float3 Scale{ 1.0f, 1.0f, 1.0f };

    friend bool operator==(const StaticMeshPayload&, const StaticMeshPayload&) noexcept = default;
};

using ItemPayload = std::variant<PlaceholderBoxPayload, StaticMeshPayload>;

/** @brief Authored item placed inside a Level.
 *  Coordinate convention: right-handed world space in metres, +X right, +Y up, -Z forward. In a FlatPlane frame,
 *  up is +Y. Position is relative to the owning Level's Frame. Rotation is a canonical unit quaternion (x, y, z, w
 *  with w >= 0) stored as an array so 3-way merge treats it atomically. Owning Level lives in AssetHeader::ContainerId
 *  and ordering in AssetHeader::SortKey. */
struct PlacedItem
{
    math::Double3 Position{ 0.0, 0.0, 0.0 };
    std::array<float, 4> Rotation{ 0.0f, 0.0f, 0.0f, 1.0f };
    ItemPayload Payload{ PlaceholderBoxPayload{} };
    bool Visible{ true };
    bool Locked{ false };

    friend bool operator==(const PlacedItem&, const PlacedItem&) noexcept = default;
};

/** @brief Normalizes q and enforces w >= 0 (with deterministic tie-break when w == 0) so q and -q match.
 *  Returns identity { 0, 0, 0, 1 } for non-finite or near-zero inputs. */
[[nodiscard]] std::array<float, 4> CanonicalizeQuaternion(std::array<float, 4> q) noexcept;

/** @brief Returns true when q is finite, within 1e-3 of unit length, and has w >= -1e-6. */
[[nodiscard]] bool IsUnitCanonicalQuaternion(const std::array<float, 4>& q) noexcept;
}

template<>
struct foundation::reflect::Describe<world::FlatPlaneFrame>
{
    using T = world::FlatPlaneFrame;

    static constexpr std::string_view Name{ "world.FlatPlaneFrame" };
    static constexpr std::string_view Doc{ "Flat local reference plane with +Y up." };
    static constexpr std::tuple Fields
    {
        Field<T, double>
        {
            "ExtentMeters",
            &T::ExtentMeters,
            { .Unit = "m", .Doc = "Side extent of the local flat plane in metres." },
        },
    };
};

template<>
struct foundation::reflect::Describe<world::Frame>
{
    using T = world::Frame;

    static constexpr std::string_view Name{ "world.Frame" };
    static constexpr std::string_view Doc{ "Reference frame defining a level's origin and orientation." };
    static constexpr std::tuple Fields
    {
        Field<T, world::FrameShape>{ "Shape", &T::Shape, { .Doc = "Reference surface shape." } },
        Field<T, math::Double3>
        {
            "OriginFromRoot",
            &T::OriginFromRoot,
            { .Unit = "m", .Doc = "Double-precision offset from the world root in metres." },
        },
        Field<T, std::array<float, 4>>
        {
            "Rotation",
            &T::Rotation,
            { .Doc = "Canonical unit quaternion (x, y, z, w with w >= 0).", .Ui = { .Widget = "Quaternion" } },
        },
    };
};

template<>
struct foundation::reflect::Describe<world::CameraPose>
{
    using T = world::CameraPose;

    static constexpr std::string_view Name{ "world.CameraPose" };
    static constexpr std::string_view Doc{ "Frame-local camera pose in metres and degrees." };
    static constexpr std::tuple Fields
    {
        Field<T, math::Double3>{ "Position", &T::Position, { .Unit = "m" } },
        Field<T, float>{ "YawDeg", &T::YawDeg, { .Unit = "deg" } },
        Field<T, float>{ "PitchDeg", &T::PitchDeg, { .Unit = "deg" } },
    };
};

template<>
struct foundation::reflect::Describe<world::Level>
{
    using T = world::Level;

    static constexpr std::string_view Name{ "world.Level" };
    static constexpr std::string_view Doc{ "Container level referencing a Frame with initial camera and time of day." };
    static constexpr std::tuple Fields
    {
        Field<T, vy::Ref<world::Frame>>{ "Frame", &T::Frame, { .Doc = "Reference frame for items in this level." } },
        Field<T, world::CameraPose>{ "StartPose", &T::StartPose, { .Doc = "Initial camera pose." } },
        Field<T, float>
        {
            "TimeOfDayHours",
            &T::TimeOfDayHours,
            { .Unit = "h", .Range = FieldRange{ 0.0, 24.0 }, .Doc = "Initial time of day in hours." },
        },
    };
};

template<>
struct foundation::reflect::Describe<world::PrimitiveShape>
{
    using T = world::PrimitiveShape;

    static constexpr std::string_view Name{ "world.PrimitiveShape" };
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid, "Invalid unset shape." },
        EnumCase<T>{ "Box", T::Box, "Axis-aligned box primitive." },
        EnumCase<T>{ "Prism", T::Prism, "Triangular prism primitive." },
        EnumCase<T>{ "Cylinder", T::Cylinder, "16-segment cylinder primitive." },
        EnumCase<T>{ "Sphere", T::Sphere, "UV sphere primitive." },
    };
};

template<>
struct foundation::reflect::Describe<world::PlaceholderBoxPayload>
{
    using T = world::PlaceholderBoxPayload;

    static constexpr std::string_view Name{ "world.PlaceholderBoxPayload" };
    static constexpr std::string_view Doc{ "Placeholder geometry with shape, linear RGB color, and scale." };
    static constexpr std::tuple Fields
    {
        Field<T, world::PrimitiveShape>{ "Shape", &T::Shape, { .Doc = "Primitive geometry shape." } },
        Field<T, math::Float3>{ "HalfExtents", &T::HalfExtents, { .Unit = "m" } },
        Field<T, math::Float3>{ "Color", &T::Color, { .Doc = "Linear RGB color in [0, 1].", .Ui = { .Widget = "ColorRgb" } } },
        Field<T, math::Float3>{ "Scale", &T::Scale, { .Doc = "Positive per-axis scale." } },
    };
};

template<>
struct foundation::reflect::Describe<world::StaticMeshPayload>
{
    using T = world::StaticMeshPayload;

    static constexpr std::string_view Name{ "world.StaticMeshPayload" };
    static constexpr std::string_view Doc{ "Static mesh asset reference, optional per-slot material overrides, and positive per-axis scale." };
    static constexpr std::tuple Fields
    {
        Field<T, vy::Ref<asset::StaticMesh>>{ "Mesh", &T::Mesh, { .Doc = "Referenced static mesh asset." } },
        Field<T, std::vector<vy::Ref<asset::Material>>>
        {
            "MaterialOverrides",
            &T::MaterialOverrides,
            { .Doc = "Optional per-slot material overrides; unset entries fall back to mesh defaults." },
        },
        Field<T, math::Float3>{ "Scale", &T::Scale, { .Doc = "Positive per-axis scale." } },
    };
};

template<>
struct foundation::reflect::Describe<world::PlacedItem>
{
    using T = world::PlacedItem;

    static constexpr std::string_view Name{ "world.PlacedItem" };
    static constexpr std::string_view Doc{ "Authored item placed relative to its owning Level's Frame." };
    static constexpr std::tuple Fields
    {
        Field<T, math::Double3>{ "Position", &T::Position, { .Unit = "m" } },
        Field<T, std::array<float, 4>>
        {
            "Rotation",
            &T::Rotation,
            { .Doc = "Canonical unit quaternion (x, y, z, w with w >= 0).", .Ui = { .Widget = "Quaternion" } },
        },
        Field<T, world::ItemPayload>{ "Payload", &T::Payload },
        Field<T, bool>{ "Visible", &T::Visible },
        Field<T, bool>{ "Locked", &T::Locked },
    };
};

#endif // !DIAMOND_DOGS_WORLD_WORLD_TYPES_HPP
